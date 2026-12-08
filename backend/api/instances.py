"""
Instance management API endpoints for TeslaLauncher.
Handles instance registration, listing, and metadata.
"""
from datetime import datetime
from typing import List, Optional
from fastapi import APIRouter, Depends, HTTPException, status, Query
from sqlalchemy import select, func
from sqlalchemy.exc import IntegrityError
from sqlalchemy.orm import Session
from pydantic import BaseModel, field_validator
import json
import uuid

from core.config import settings
from core.worker_runtime import get_binding, is_worker_runtime
from db.database import get_db
from models.models import Account, Device, Instance, InstanceRevision
from api.auth import require_microsoft_account

router = APIRouter()


# Pydantic models
class InstanceCreateRequest(BaseModel):
    tesla_instance_id: str
    name: str
    icon_key: Optional[str] = None

    @field_validator("tesla_instance_id")
    @classmethod
    def validate_tesla_instance_id(cls, v):
        # Historically IDs had to start with "tsl_", but the launcher uses its
        # instance folder name as its stable ID, which can contain spaces and
        # other display-name characters. The launcher percent-encodes the value
        # when it appears in a URL path, so only reject what cannot be a single
        # path segment.
        v = (v or "").strip()
        if not v:
            raise ValueError("Tesla instance ID cannot be empty")
        if len(v) > 64:
            raise ValueError("Tesla instance ID too long")
        if v in (".", ".."):
            raise ValueError("Tesla instance ID is not a valid path segment")
        if "/" in v or "\\" in v:
            raise ValueError("Tesla instance ID cannot contain path separators")
        if any(ord(c) < 32 for c in v):
            raise ValueError("Tesla instance ID contains control characters")
        return v

    @field_validator("name")
    @classmethod
    def validate_name(cls, v):
        if not v or not v.strip():
            raise ValueError("Instance name cannot be empty")
        if len(v) > 200:
            raise ValueError("Instance name too long")
        return v.strip()


class InstanceUpdateRequest(BaseModel):
    name: Optional[str] = None
    icon_key: Optional[str] = None

    @field_validator("name")
    @classmethod
    def validate_name(cls, v):
        if v is not None:
            if not v.strip():
                raise ValueError("Instance name cannot be empty")
            if len(v) > 200:
                raise ValueError("Instance name too long")
            return v.strip()
        return v


class InstanceResponse(BaseModel):
    id: int
    uuid: str
    tesla_instance_id: str
    name: str
    icon_key: Optional[str]
    latest_revision: int
    storage_bytes: int
    synced: bool = False
    last_synced_at: Optional[datetime] = None
    created_at: datetime
    updated_at: datetime
    deleted_at: Optional[datetime]

    class Config:
        from_attributes = True


class InstanceListResponse(BaseModel):
    instances: List[InstanceResponse]
    total: int


class InstanceRevisionResponse(BaseModel):
    id: int
    revision: int
    manifest_hash: str
    file_count: int
    total_bytes: int
    created_by_device_id: Optional[int] = None
    created_at: datetime
    description: Optional[str]

    class Config:
        from_attributes = True


class InstanceRevisionCreateRequest(BaseModel):
    manifest_hash: str
    file_count: int = 0
    total_bytes: int = 0
    description: Optional[str] = None
    created_by_device_id: Optional[int] = None

    @field_validator("manifest_hash")
    @classmethod
    def validate_manifest_hash(cls, v):
        if not v or not v.strip():
            raise ValueError("Manifest hash is required")
        return v.strip()


# Manifest models for sync protocol
class FileEntry(BaseModel):
    path: str
    type: str  # "file", "directory", "symlink"
    size: int
    modified_at: datetime
    checksum: Optional[str] = None
    permissions: Optional[str] = None
    is_hidden: bool = False

    @field_validator("path")
    @classmethod
    def validate_path(cls, v):
        """Reject path traversal and non-normalized manifest paths."""
        if not v:
            raise ValueError("Path cannot be empty")
        if v.startswith(("/", "\\")) or "\\" in v:
            raise ValueError("Path must use '/' separators and be relative")
        segments = v.split("/")
        for segment in segments:
            if segment in ("", ".", ".."):
                raise ValueError(f"Invalid path segment in manifest entry: {v!r}")
            if ":" in segment:
                raise ValueError(f"Invalid characters in manifest path: {v!r}")
        return v


class DeletionEntry(BaseModel):
    """Tombstone for a path deleted relative to the parent snapshot."""
    path: str
    previous_checksum: Optional[str] = None
    deleted_at: Optional[datetime] = None

    @field_validator("path")
    @classmethod
    def validate_path(cls, v):
        if not v:
            raise ValueError("Path cannot be empty")
        if v.startswith(("/", "\\")) or "\\" in v:
            raise ValueError("Path must use '/' separators and be relative")
        for segment in v.split("/"):
            if segment in ("", ".", ".."):
                raise ValueError(f"Invalid tombstone path: {v!r}")
        return v


class ManifestRequest(BaseModel):
    instance_id: str
    revision: int
    baseline_revision: int
    created_at: datetime
    files: List[FileEntry]
    # --- manifest protocol v2 (all optional for v1 clients) ---
    snapshot_id: Optional[str] = None
    parent_revision: Optional[int] = None
    generation: Optional[int] = None
    deletions: List[DeletionEntry] = []


class ManifestResponse(BaseModel):
    instance_id: str
    revision: int
    baseline_revision: int
    created_at: datetime
    files: List[FileEntry]
    manifest_hash: str
    # --- manifest protocol v2 ---
    snapshot_id: Optional[str] = None
    parent_revision: Optional[int] = None
    generation: Optional[int] = None
    deletions: List[DeletionEntry] = []


# API Endpoints
@router.post("/", response_model=InstanceResponse, status_code=status.HTTP_201_CREATED)
def create_instance(
    request: InstanceCreateRequest,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Register a new cloud instance."""
    # Tesla IDs are local folder names: uniqueness is per account, so check
    # only within the current account (another user may use the same name).
    result = db.execute(
        select(Instance).where(
            Instance.tesla_instance_id == request.tesla_instance_id,
            Instance.account_id == current_account.id,
        )
    )
    existing = result.scalar_one_or_none()
    if existing:
        if existing.deleted_at is not None:
            # Reuse the soft-deleted row instead of colliding with it.
            existing.deleted_at = None
            existing.name = request.name
            if request.icon_key is not None:
                existing.icon_key = request.icon_key
            existing.updated_at = datetime.utcnow()
            db.commit()
            db.refresh(existing)
            return InstanceResponse.model_validate(existing)
        raise HTTPException(
            status_code=status.HTTP_409_CONFLICT,
            detail="Instance with this Tesla Instance ID already exists"
        )

    instance = Instance(
        account_id=current_account.id,
        tesla_instance_id=request.tesla_instance_id,
        name=request.name,
        icon_key=request.icon_key,
        latest_revision=0,
        storage_bytes=0
    )
    db.add(instance)
    try:
        db.commit()
    except IntegrityError:
        # Concurrent creation for the same account/id: the other request won.
        db.rollback()
        raise HTTPException(
            status_code=status.HTTP_409_CONFLICT,
            detail="Instance with this Tesla Instance ID already exists"
        )
    db.refresh(instance)

    return InstanceResponse.model_validate(instance)


@router.get("/", response_model=InstanceListResponse)
def list_instances(
    include_deleted: bool = Query(False, description="Include soft-deleted instances"),
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """List all cloud instances for the current account."""
    query = select(Instance).where(Instance.account_id == current_account.id)

    if not include_deleted:
        query = query.where(Instance.deleted_at.is_(None))

    query = query.order_by(Instance.updated_at.desc())
    result = db.execute(query)
    instances = result.scalars().all()

    return InstanceListResponse(
        instances=[InstanceResponse.model_validate(i) for i in instances],
        total=len(instances)
    )


@router.get("/{instance_uuid}", response_model=InstanceResponse)
def get_instance(
    instance_uuid: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Get a specific instance by UUID."""
    result = db.execute(
        select(Instance).where(
            Instance.uuid == instance_uuid,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    return InstanceResponse.model_validate(instance)


@router.get("/by-tesla-id/{tesla_instance_id}", response_model=InstanceResponse)
def get_instance_by_tesla_id(
    tesla_instance_id: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Get a specific instance by Tesla Instance ID."""
    result = db.execute(
        select(Instance).where(
            Instance.tesla_instance_id == tesla_instance_id,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    return InstanceResponse.model_validate(instance)


@router.get("/by-tesla-id/{tesla_instance_id}/manifest", response_model=ManifestResponse)
async def download_manifest_by_tesla_id(
    tesla_instance_id: str,
    revision: Optional[int] = Query(None, description="Specific revision to download (default: latest)"),
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Download the manifest for an instance addressed by its Tesla ID.

    The launcher addresses instances by their stable Tesla ID in URL paths
    (percent-encoded); this convenience route resolves to download_manifest.
    """
    result = db.execute(
        select(Instance).where(
            Instance.tesla_instance_id == tesla_instance_id,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()
    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )
    return await download_manifest(instance.uuid, revision, current_account, db)


@router.patch("/{instance_uuid}", response_model=InstanceResponse)
def update_instance(
    instance_uuid: str,
    request: InstanceUpdateRequest,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Update instance metadata."""
    result = db.execute(
        select(Instance).where(
            Instance.uuid == instance_uuid,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    if request.name is not None:
        instance.name = request.name
    if request.icon_key is not None:
        instance.icon_key = request.icon_key

    instance.updated_at = datetime.utcnow()
    db.commit()
    db.refresh(instance)

    return InstanceResponse.model_validate(instance)


@router.delete("/{instance_uuid}", status_code=status.HTTP_204_NO_CONTENT)
def delete_instance(
    instance_uuid: str,
    permanent: bool = Query(False, description="Permanently delete (cannot be undone)"),
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Delete a cloud instance (soft delete by default)."""
    result = db.execute(
        select(Instance).where(
            Instance.uuid == instance_uuid,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    if permanent:
        # Hard delete - remove all associated data
        db.delete(instance)
    else:
        # Soft delete
        instance.deleted_at = datetime.utcnow()
        instance.updated_at = datetime.utcnow()

    db.commit()


@router.get("/{instance_uuid}/revisions", response_model=List[InstanceRevisionResponse])
def list_revisions(
    instance_uuid: str,
    limit: int = Query(50, ge=1, le=100),
    offset: int = Query(0, ge=0),
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """List revisions/snapshots for an instance."""
    # Verify instance ownership
    result = db.execute(
        select(Instance).where(
            Instance.uuid == instance_uuid,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    result = db.execute(
        select(InstanceRevision)
        .where(InstanceRevision.instance_id == instance.id)
        .order_by(InstanceRevision.revision.desc())
        .limit(limit)
        .offset(offset)
    )
    revisions = result.scalars().all()

    return [InstanceRevisionResponse.model_validate(r) for r in revisions]


@router.post("/{instance_uuid}/revisions", response_model=InstanceRevisionResponse, status_code=status.HTTP_201_CREATED)
def create_revision(
    instance_uuid: str,
    request: InstanceRevisionCreateRequest,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Create a new revision/snapshot for an instance."""
    # Verify instance ownership
    result = db.execute(
        select(Instance).where(
            Instance.uuid == instance_uuid,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    # Get next revision number
    result = db.execute(
        select(func.max(InstanceRevision.revision))
        .where(InstanceRevision.instance_id == instance.id)
    )
    max_revision = result.scalar() or 0
    next_revision = max_revision + 1

    # Attribute the revision to one of this account's registered devices when
    # possible. The old hard-coded "1" could violate the foreign key.
    device_id = request.created_by_device_id
    if device_id is not None:
        device = db.execute(
            select(Device).where(
                Device.id == device_id,
                Device.account_id == current_account.id,
            )
        ).scalar_one_or_none()
        if not device:
            device_id = None
    if device_id is None:
        device = db.execute(
            select(Device)
            .where(Device.account_id == current_account.id)
            .order_by(Device.id)
        ).scalars().first()
        device_id = device.id if device else None

    revision = InstanceRevision(
        instance_id=instance.id,
        revision=next_revision,
        manifest_hash=request.manifest_hash,
        created_by_device_id=device_id,
        file_count=request.file_count,
        total_bytes=request.total_bytes,
        description=request.description
    )
    db.add(revision)

    # Update instance latest revision
    instance.latest_revision = next_revision
    instance.storage_bytes = request.total_bytes or instance.storage_bytes
    instance.updated_at = datetime.utcnow()

    db.commit()
    db.refresh(revision)

    return InstanceRevisionResponse.model_validate(revision)


# ============================================================
# Manifest Endpoints (for sync protocol)
# ============================================================

async def _persist_manifest_blob(manifest_hash: str, manifest_json: str) -> None:
    """Store the canonical manifest bytes in object storage.

    Raises on failure. Callers must not publish a revision whose manifest
    object was not durably stored: the database row is metadata for the
    object, not a substitute for it.
    """
    from api.blobs import get_storage_backend

    manifest_bytes = manifest_json.encode("utf-8")
    storage_backend = get_storage_backend()
    exists, _ = await storage_backend.exists(manifest_hash)
    if exists:
        return

    info = await storage_backend.initiate_upload(manifest_hash, len(manifest_bytes))
    if is_worker_runtime():
        binding = get_binding("BLOBS")
        await binding.put(f"blobs/{manifest_hash[:2]}/{manifest_hash}", manifest_bytes)
    elif settings.STORAGE_TYPE == "local":
        target = Path(settings.STORAGE_PATH) / manifest_hash[:2] / manifest_hash
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(manifest_bytes)
    else:
        # MinIO/S3: upload the manifest server-side through the presigned URL
        # returned by the single initiate call.
        import httpx
        upload_url = (info or {}).get("upload_url", "")
        if not upload_url:
            raise RuntimeError("storage backend did not provide an upload URL")
        put = httpx.put(upload_url, content=manifest_bytes,
                        headers={"Content-Type": "application/json"}, timeout=30.0)
        if put.status_code // 100 != 2:
            raise RuntimeError(f"manifest upload failed: HTTP {put.status_code}")
    await storage_backend.complete_upload(manifest_hash, len(manifest_bytes))


@router.post("/{instance_uuid}/manifest", response_model=ManifestResponse, status_code=status.HTTP_201_CREATED)
async def upload_manifest(
    instance_uuid: str,
    request: ManifestRequest,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Upload a manifest for an instance, creating a new revision.

    A revision is only published after its manifest object is durably stored,
    so a committed revision is always downloadable. The instance row is locked
    for the read-check-commit sequence, which serializes concurrent commits.
    """
    # Verify instance ownership. The row lock (ignored by SQLite, which
    # serializes writers anyway) serializes the revision/baseline checks.
    result = db.execute(
        select(Instance)
        .where(
            Instance.uuid == instance_uuid,
            Instance.account_id == current_account.id
        )
        .with_for_update()
    )
    instance = result.scalar_one_or_none()

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    # Verify instance_id matches
    if request.instance_id != instance.tesla_instance_id:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Instance ID mismatch"
        )

    # Compute manifest hash (v2: deletions/tombstones participate so that a
    # manifest is uniquely identified by its full content).
    manifest_payload = {
        "instance_id": request.instance_id,
        "revision": request.revision,
        "baseline_revision": request.baseline_revision,
        "created_at": request.created_at.isoformat(),
        "files": [
            {
                "path": f.path,
                "type": f.type,
                "size": f.size,
                "modified_at": f.modified_at.isoformat(),
                "checksum": f.checksum,
                "permissions": f.permissions,
                "is_hidden": f.is_hidden
            }
            for f in request.files
        ],
    }
    if request.deletions:
        manifest_payload["deletions"] = [
            {
                "path": d.path,
                "previous_checksum": d.previous_checksum,
                "deleted_at": d.deleted_at.isoformat() if d.deleted_at else None,
            }
            for d in request.deletions
        ]
    manifest_json = json.dumps(manifest_payload, sort_keys=True)
    manifest_hash = hashlib.sha256(manifest_json.encode()).hexdigest()

    # Get next revision number
    result = db.execute(
        select(func.max(InstanceRevision.revision))
        .where(InstanceRevision.instance_id == instance.id)
    )
    max_revision = result.scalar() or 0
    next_revision = max_revision + 1

    if request.revision == (instance.latest_revision or 0) and instance.latest_revision:
        # Idempotent retry: the same commit may be re-sent when the previous
        # response was lost. If the latest revision has identical content,
        # report it as the result instead of failing the revision check.
        latest = db.execute(
            select(InstanceRevision).where(
                InstanceRevision.instance_id == instance.id,
                InstanceRevision.revision == instance.latest_revision,
            )
        ).scalar_one_or_none()
        if latest and latest.manifest_hash == manifest_hash:
            return ManifestResponse(
                instance_id=request.instance_id,
                revision=latest.revision,
                baseline_revision=request.baseline_revision,
                created_at=request.created_at,
                files=request.files,
                manifest_hash=manifest_hash,
                snapshot_id=latest.snapshot_uuid,
                parent_revision=latest.parent_revision,
                generation=latest.generation,
                deletions=request.deletions,
            )

    # Verify revision matches expected
    if request.revision != next_revision:
        raise HTTPException(
            status_code=status.HTTP_409_CONFLICT,
            detail=f"Revision mismatch: expected {next_revision}, got {request.revision}"
        )

    # Optimistic concurrency (git-like push): the client must have planned
    # against the current latest revision. If another device committed since,
    # reject the stale commit so the client re-plans against the new snapshot.
    if instance.latest_revision and request.baseline_revision != instance.latest_revision:
        raise HTTPException(
            status_code=status.HTTP_409_CONFLICT,
            detail={
                "error": "stale_baseline",
                "message": "The instance was updated by another device while this sync was in progress.",
                "expected_baseline": instance.latest_revision,
                "provided_baseline": request.baseline_revision,
            }
        )

    # Get device ID for created_by_device_id
    device_id = None
    device = db.execute(
        select(Device)
        .where(Device.account_id == current_account.id)
        .order_by(Device.id)
    ).scalars().first()
    if device:
        device_id = device.id

    # Snapshot chain (v2): parent is the baseline the commit was planned
    # against; generation increments monotonically. History is immutable.
    parent_revision = request.parent_revision if request.parent_revision is not None else request.baseline_revision
    generation = request.generation if request.generation is not None else (
        (instance.latest_revision or 0) + 1
    )

    # Persist the manifest object BEFORE publishing the revision. If storage
    # fails the database is left untouched (no dangling latest_revision).
    try:
        await _persist_manifest_blob(manifest_hash, manifest_json)
    except Exception as e:
        db.rollback()
        import logging
        logging.getLogger(__name__).error("Failed to persist manifest blob: %s", e)
        raise HTTPException(
            status_code=status.HTTP_502_BAD_GATEWAY,
            detail="Could not persist the manifest in storage; revision not committed",
        )

    revision = InstanceRevision(
        instance_id=instance.id,
        revision=next_revision,
        snapshot_uuid=request.snapshot_id or str(uuid.uuid4()),
        parent_revision=parent_revision if parent_revision and parent_revision > 0 else None,
        generation=generation,
        manifest_hash=manifest_hash,
        created_by_device_id=device_id,
        file_count=len([f for f in request.files if f.type == "file"]),
        total_bytes=sum(f.size for f in request.files if f.type == "file"),
        description=None
    )
    db.add(revision)

    # Update instance latest revision
    instance.latest_revision = next_revision
    instance.storage_bytes = revision.total_bytes
    instance.updated_at = datetime.utcnow()

    published_revision = next_revision
    try:
        db.commit()
    except IntegrityError:
        # Another commit won the race for this revision number.
        db.rollback()
        raise HTTPException(
            status_code=status.HTTP_409_CONFLICT,
            detail={
                "error": "stale_baseline",
                "message": "Another device committed this revision first.",
                "expected_baseline": published_revision - 1,
                "provided_baseline": request.baseline_revision,
            }
        )
    db.refresh(revision)

    return ManifestResponse(
        instance_id=request.instance_id,
        revision=next_revision,
        baseline_revision=request.baseline_revision,
        created_at=request.created_at,
        files=request.files,
        manifest_hash=manifest_hash,
        snapshot_id=revision.snapshot_uuid,
        parent_revision=revision.parent_revision,
        generation=revision.generation,
        deletions=request.deletions,
    )


@router.get("/{instance_uuid}/manifest", response_model=ManifestResponse)
async def download_manifest(
    instance_uuid: str,
    revision: Optional[int] = Query(None, description="Specific revision to download (default: latest)"),
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Download the manifest for an instance at a specific revision."""
    # Verify instance ownership
    result = db.execute(
        select(Instance).where(
            Instance.uuid == instance_uuid,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    # Get the revision
    if revision is None or revision == 0:
        revision = instance.latest_revision

    if revision == 0:
        # No revisions yet - return empty manifest
        return ManifestResponse(
            instance_id=instance.tesla_instance_id,
            revision=0,
            baseline_revision=0,
            created_at=instance.created_at,
            files=[],
            manifest_hash=""
        )

    result = db.execute(
        select(InstanceRevision).where(
            InstanceRevision.instance_id == instance.id,
            InstanceRevision.revision == revision
        )
    )
    rev = result.scalar_one_or_none()

    if not rev:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail=f"Revision {revision} not found"
        )

    # Get baseline revision (for conflict detection)
    baseline_revision = 0
    if rev.revision > 1:
        result = db.execute(
            select(func.max(InstanceRevision.revision))
            .where(
                InstanceRevision.instance_id == instance.id,
                InstanceRevision.revision < rev.revision
            )
        )
        baseline_revision = result.scalar() or 0

    # Reconstruct manifest from blob storage
    # The manifest is stored as a blob with hash = manifest_hash
    from api.blobs import get_storage_backend

    storage_backend = get_storage_backend()

    # Try to download manifest blob
    try:
        download_url = await storage_backend.get_download_url(rev.manifest_hash)
        if is_worker_runtime():
            binding = get_binding("BLOBS")
            obj = await binding.get(f"blobs/{rev.manifest_hash[:2]}/{rev.manifest_hash}")
            if obj is None:
                raise HTTPException(
                    status_code=status.HTTP_404_NOT_FOUND,
                    detail="Manifest blob not found in storage"
                )
            manifest_data = json.loads(await obj.text())
        elif settings.STORAGE_TYPE == "local":
            file_path = Path(settings.STORAGE_PATH) / rev.manifest_hash[:2] / rev.manifest_hash
            if file_path.exists():
                with open(file_path, 'r') as f:
                    manifest_data = json.load(f)
            else:
                raise HTTPException(
                    status_code=status.HTTP_404_NOT_FOUND,
                    detail="Manifest blob not found in storage"
                )
        else:
            # For MinIO, we'd need to fetch from the URL
            import httpx
            resp = httpx.get(download_url, timeout=30)
            if resp.status_code != 200:
                raise HTTPException(
                    status_code=status.HTTP_404_NOT_FOUND,
                    detail="Failed to fetch manifest from storage"
                )
            manifest_data = resp.json()
    except HTTPException:
        raise
    except Exception as e:
        raise HTTPException(
            status_code=status.HTTP_500_INTERNAL_SERVER_ERROR,
            detail=f"Failed to retrieve manifest: {str(e)}"
        )

    # Convert to response format
    files = []
    for f in manifest_data.get("files", []):
        files.append(FileEntry(
            path=f["path"],
            type=f["type"],
            size=f["size"],
            modified_at=datetime.fromisoformat(f["modified_at"].replace('Z', '+00:00')),
            checksum=f.get("checksum"),
            permissions=f.get("permissions"),
            is_hidden=f.get("is_hidden", False)
        ))

    deletions = []
    for d in manifest_data.get("deletions", []):
        deletions.append(DeletionEntry(
            path=d["path"],
            previous_checksum=d.get("previous_checksum"),
            deleted_at=datetime.fromisoformat(d["deleted_at"].replace('Z', '+00:00')) if d.get("deleted_at") else None,
        ))

    return ManifestResponse(
        instance_id=manifest_data.get("instance_id", instance.tesla_instance_id),
        revision=manifest_data.get("revision", rev.revision),
        baseline_revision=manifest_data.get("baseline_revision", baseline_revision),
        created_at=datetime.fromisoformat(manifest_data.get("created_at", rev.created_at.isoformat()).replace('Z', '+00:00')),
        files=files,
        manifest_hash=rev.manifest_hash,
        snapshot_id=rev.snapshot_uuid,
        parent_revision=rev.parent_revision,
        generation=rev.generation,
        deletions=deletions,
    )


@router.get("/{instance_uuid}/revisions/{revision}/manifest", response_model=ManifestResponse)
async def download_revision_manifest(
    instance_uuid: str,
    revision: int,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Download the manifest for a specific revision."""
    return await download_manifest(instance_uuid, revision, current_account, db)


@router.delete("/{instance_uuid}/revisions/{revision}", status_code=status.HTTP_204_NO_CONTENT)
def delete_revision(
    instance_uuid: str,
    revision: int,
    force: bool = Query(False, description="Prune a revision that has children (re-parents them)"),
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Delete one historical snapshot.

    The latest revision is never deletable. A revision that is the parent of
    another revision is protected unless ``force`` is set; forcing re-parents
    its children to the deleted revision's parent (contents are complete
    snapshots, so no data is lost by pruning metadata). Blobs are left
    untouched: content-addressed data may be shared with retained revisions.
    """
    result = db.execute(
        select(Instance).where(
            Instance.uuid == instance_uuid,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()
    if not instance:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Instance not found")

    rev = db.execute(
        select(InstanceRevision).where(
            InstanceRevision.instance_id == instance.id,
            InstanceRevision.revision == revision,
        )
    ).scalar_one_or_none()
    if not rev:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail=f"Revision {revision} not found")

    if revision == instance.latest_revision:
        raise HTTPException(
            status_code=status.HTTP_409_CONFLICT,
            detail="Cannot delete the latest revision",
        )

    children = db.execute(
        select(InstanceRevision).where(
            InstanceRevision.instance_id == instance.id,
            InstanceRevision.parent_revision == revision,
        )
    ).scalars().all()
    if children and not force:
        raise HTTPException(
            status_code=status.HTTP_409_CONFLICT,
            detail=f"Revision {revision} is the parent of revision {children[0].revision}; pass force=true to prune",
        )
    if force:
        for child in children:
            child.parent_revision = rev.parent_revision

    db.delete(rev)
    db.commit()


import hashlib
from pathlib import Path


def _maybe_await(value):
    """Await async storage calls from sync endpoint code (threadpool)."""
    import asyncio
    import inspect
    if inspect.isawaitable(value):
        return asyncio.run(value)
    return value