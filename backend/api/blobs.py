"""
Blob storage API endpoints for TeslaLauncher.
Handles content-addressed file storage with presigned URLs for upload/download.
Supports both MinIO (S3-compatible) and local filesystem storage.
"""
from datetime import datetime, timedelta
from typing import List, Optional
from pathlib import Path
import hashlib
import aiofiles
import aiofiles.os
from fastapi import APIRouter, Depends, HTTPException, status, Query, Response, Request
from sqlalchemy import select
from sqlalchemy.orm import Session
from pydantic import BaseModel, field_validator
from fastapi.responses import FileResponse, JSONResponse

from core.config import settings
from core.worker_runtime import get_binding, is_worker_runtime
from db.database import get_db
from models.models import Blob, Account
from api.auth import require_microsoft_account

router = APIRouter()


# ============================================================
# Storage Backend Abstraction
# ============================================================

class StorageBackend:
    """Abstract storage backend."""

    async def initiate_upload(self, hash: str, size: int) -> dict:
        raise NotImplementedError

    async def complete_upload(self, hash: str, size: int) -> dict:
        raise NotImplementedError

    async def exists(self, hash: str) -> tuple[bool, Optional[int]]:
        raise NotImplementedError

    async def get_download_url(self, hash: str) -> str:
        raise NotImplementedError

    async def delete(self, hash: str) -> bool:
        raise NotImplementedError

    # ---- multipart session hooks -------------------------------------------

    async def presign_part_upload(self, part_object: str) -> str:
        """Presign a PUT for one part object (MinIO/S3)."""
        raise NotImplementedError

    async def assemble_parts(self, parts_prefix: str, hash: str, size: int) -> None:
        """Assemble part objects into the final blob object (MinIO/S3)."""
        raise NotImplementedError


class MinIOStorage(StorageBackend):
    """MinIO/S3-compatible storage backend."""
    
    def __init__(self):
        from minio import Minio
        from minio.error import S3Error
        self.client = Minio(
            settings.MINIO_ENDPOINT,
            access_key=settings.MINIO_ACCESS_KEY,
            secret_key=settings.MINIO_SECRET_KEY,
            secure=settings.MINIO_SECURE,
            region=settings.MINIO_REGION or None,
        )
        self.bucket = settings.MINIO_BUCKET
        self._ensure_bucket()
    
    def _ensure_bucket(self):
        try:
            if not self.client.bucket_exists(self.bucket):
                self.client.make_bucket(self.bucket)
        except Exception as e:
            print(f"MinIO bucket error: {e}")
    
    def _object_name(self, hash: str) -> str:
        return f"blobs/{hash[:2]}/{hash}"
    
    async def initiate_upload(self, hash: str, size: int) -> dict:
        object_name = self._object_name(hash)
        try:
            upload_url = self.client.presigned_put_object(
                self.bucket,
                object_name,
                expires=timedelta(hours=1)
            )
        except Exception as e:
            raise HTTPException(
                status_code=status.HTTP_500_INTERNAL_SERVER_ERROR,
                detail=f"Failed to generate upload URL: {str(e)}"
            )
        return {
            "upload_url": upload_url,
            "object_name": object_name,
            "expires_in": 3600,
            "chunk_size": settings.MAX_CHUNK_SIZE
        }
    
    async def complete_upload(self, hash: str, size: int) -> dict:
        object_name = self._object_name(hash)
        try:
            stat = self.client.stat_object(self.bucket, object_name)
        except Exception as e:
            raise HTTPException(
                status_code=status.HTTP_404_NOT_FOUND,
                detail="Blob not found in storage"
            )
        return {"size": stat.size, "object_name": object_name}
    
    async def exists(self, hash: str) -> tuple[bool, Optional[int]]:
        object_name = self._object_name(hash)
        try:
            stat = self.client.stat_object(self.bucket, object_name)
            return True, stat.size
        except Exception:
            return False, None
    
    async def get_download_url(self, hash: str) -> str:
        object_name = self._object_name(hash)
        try:
            url = self.client.presigned_get_object(
                self.bucket,
                object_name,
                expires=timedelta(hours=1)
            )
            return url
        except Exception as e:
            raise HTTPException(
                status_code=status.HTTP_500_INTERNAL_SERVER_ERROR,
                detail=f"Failed to generate download URL: {str(e)}"
            )
    
    async def delete(self, hash: str) -> bool:
        object_name = self._object_name(hash)
        try:
            self.client.remove_object(self.bucket, object_name)
            return True
        except Exception:
            return False

    async def presign_part_upload(self, part_object: str) -> str:
        """Presign a PUT for one part object (MinIO/S3)."""
        try:
            return self.client.presigned_put_object(self.bucket, part_object, expires=timedelta(hours=2))
        except Exception as e:
            raise HTTPException(status_code=status.HTTP_500_INTERNAL_SERVER_ERROR,
                                detail=f"Failed to presign part upload: {e}")

    async def assemble_parts(self, parts_prefix: str, hash: str, size: int) -> None:
        """Assemble per-part objects into the final blob via compose_object."""
        from minio.commonconfig import CopySource
        # List part objects in order.
        part_objects = []
        for obj in self.client.list_objects(self.bucket, prefix=parts_prefix + "/", recursive=True):
            part_objects.append(obj)
        if not part_objects:
            raise RuntimeError("no parts found for assembly")
        part_objects.sort(key=lambda o: o.object_name)
        sources = [CopySource(self.bucket, o.object_name) for o in part_objects]
        self.client.compose_object(self.bucket, self._object_name(hash), sources)
        # Clean the part objects.
        for o in part_objects:
            try:
                self.client.remove_object(self.bucket, o.object_name)
            except Exception:
                pass


class LocalStorage(StorageBackend):
    """Local filesystem storage backend."""

    def __init__(self):
        self.base_path = Path(settings.STORAGE_PATH)
        self.base_path.mkdir(parents=True, exist_ok=True)

    def _file_path(self, hash: str) -> Path:
        return self.base_path / hash[:2] / hash

    async def initiate_upload(self, hash: str, size: int) -> dict:
        # For local storage, we return a special URL that our API handles
        # The client will PUT directly to our API endpoint
        return {
            "upload_url": f"/api/v1/blobs/{hash}/upload-direct",
            "expires_in": 3600,
            "chunk_size": settings.MAX_CHUNK_SIZE
        }
    
    async def complete_upload(self, hash: str, size: int) -> dict:
        file_path = self._file_path(hash)
        if not file_path.exists():
            raise HTTPException(
                status_code=status.HTTP_404_NOT_FOUND,
                detail="Blob not found in storage"
            )
        stat = await aiofiles.os.stat(file_path)
        return {"size": stat.st_size}
    
    async def exists(self, hash: str) -> tuple[bool, Optional[int]]:
        file_path = self._file_path(hash)
        if file_path.exists():
            stat = await aiofiles.os.stat(file_path)
            return True, stat.st_size
        return False, None
    
    async def get_download_url(self, hash: str) -> str:
        return f"/api/v1/blobs/{hash}/download-direct"
    
    async def delete(self, hash: str) -> bool:
        file_path = self._file_path(hash)
        try:
            await aiofiles.os.remove(file_path)
            # Clean up empty directories
            parent = file_path.parent
            if parent.exists() and not any(parent.iterdir()):
                await aiofiles.os.rmdir(parent)
            return True
        except Exception:
            return False


class R2BindingStorage(StorageBackend):
    """Cloudflare R2 storage through the Worker ``BLOBS`` binding.

    Blob traffic goes through the Worker's own API (relative URLs), which the
    launcher already resolves against the API base URL and authenticates.
    """

    def __init__(self, binding):
        self.bucket = binding

    def _object_name(self, hash: str) -> str:
        return f"blobs/{hash[:2]}/{hash}"

    async def initiate_upload(self, hash: str, size: int) -> dict:
        return {
            "upload_url": f"/api/v1/blobs/{hash}/upload-direct",
            "expires_in": 3600,
            "chunk_size": settings.MAX_CHUNK_SIZE,
        }

    async def complete_upload(self, hash: str, size: int) -> dict:
        obj = await self.bucket.head(self._object_name(hash))
        if obj is None:
            raise HTTPException(status_code=status.HTTP_404_NOT_FOUND,
                                detail="Blob not found in storage")
        return {"size": int(obj.size), "object_name": self._object_name(hash)}

    async def exists(self, hash: str) -> tuple[bool, Optional[int]]:
        obj = await self.bucket.head(self._object_name(hash))
        if obj is None:
            return False, None
        return True, int(obj.size)

    async def get_download_url(self, hash: str) -> str:
        return f"/api/v1/blobs/{hash}/download-direct"

    async def delete(self, hash: str) -> bool:
        try:
            await self.bucket.delete(self._object_name(hash))
            return True
        except Exception:
            return False


class _LazyStorage:
    """Resolve the storage backend on use (Worker bindings are per request)."""

    def __init__(self):
        self._local_impl = None

    def _resolve(self):
        if is_worker_runtime():
            binding = get_binding("BLOBS")
            if binding is None:
                raise HTTPException(status_code=status.HTTP_500_INTERNAL_SERVER_ERROR,
                                    detail="R2 binding 'BLOBS' is not available")
            return R2BindingStorage(binding)
        if self._local_impl is None:
            self._local_impl = LocalStorage() if settings.STORAGE_TYPE == "local" else MinIOStorage()
        return self._local_impl

    def __getattr__(self, name):
        return getattr(self._resolve(), name)


# ============================================================
# Multipart / resumable upload sessions
# ============================================================
import json  # noqa: E402
import shutil  # noqa: E402
import uuid  # noqa: E402


def get_storage_backend() -> StorageBackend:
    """Factory function to get the appropriate storage backend."""
    if is_worker_runtime():
        binding = get_binding("BLOBS")
        if binding is None:
            raise HTTPException(status_code=status.HTTP_500_INTERNAL_SERVER_ERROR,
                                detail="R2 binding 'BLOBS' is not available")
        return R2BindingStorage(binding)
    if settings.STORAGE_TYPE == "local":
        return LocalStorage()
    else:
        return MinIOStorage()


# ============================================================
# Pydantic Models
# ============================================================

class UploadInitiateRequest(BaseModel):
    hash: str
    size: int

    @field_validator("hash")
    @classmethod
    def validate_hash(cls, v):
        if len(v) != 64:
            raise ValueError("Hash must be 64 characters (SHA-256 hex)")
        try:
            bytes.fromhex(v)
        except ValueError:
            raise ValueError("Hash must be valid hex")
        return v.lower()

    @field_validator("size")
    @classmethod
    def validate_size(cls, v):
        # Empty files are valid sync entries (for example, intentionally
        # empty mod configuration files). Only negative sizes are invalid.
        if v < 0:
            raise ValueError("Size must be non-negative")
        if v > settings.MAX_FILE_SIZE:
            raise ValueError(f"File size exceeds maximum allowed ({settings.MAX_FILE_SIZE} bytes)")
        return v


class UploadCompleteRequest(BaseModel):
    hash: str


class UploadInitiateResponse(BaseModel):
    upload_url: str
    blob_hash: str
    expires_in: int
    chunk_size: int


class BlobExistsResponse(BaseModel):
    exists: bool
    hash: str
    size: Optional[int] = None


class BlobInfoResponse(BaseModel):
    hash: str
    size: int
    ref_count: int
    created_at: datetime
    last_accessed: datetime

    class Config:
        from_attributes = True



# ============================================================
# Multipart / resumable upload sessions
# ============================================================

class MultipartInitiateRequest(BaseModel):
    hash: str
    size: int
    part_size: Optional[int] = None  # bytes per part; server may clamp

    @field_validator("hash")
    @classmethod
    def validate_hash(cls, v):
        if len(v) != 64:
            raise ValueError("Hash must be 64 characters (SHA-256 hex)")
        if not all(c in "0123456789abcdef" for c in v.lower()):
            raise ValueError("Hash must be SHA-256 hex")
        return v.lower()

    @field_validator("size")
    @classmethod
    def validate_size(cls, v):
        if v < 0:
            raise ValueError("Size must be non-negative")
        return v


class MultipartPartInfo(BaseModel):
    part: int
    url: str


class MultipartInitiateResponse(BaseModel):
    upload_id: str
    part_size: int
    part_count: int
    parts_done: List[int]
    parts: List[MultipartPartInfo]


class MultipartStatusResponse(BaseModel):
    upload_id: str
    hash: str
    part_size: int
    part_count: int
    parts_done: List[int]


class MultipartCompleteRequest(BaseModel):
    hash: str

    @field_validator("hash")
    @classmethod
    def validate_hash(cls, v):
        if len(v) != 64:
            raise ValueError("Hash must be 64 characters (SHA-256 hex)")
        return v.lower()


class MultipartCompleteResponse(BaseModel):
    hash: str
    size: int


# ============================================================
# API Endpoints
# ============================================================

router = APIRouter()

# Storage backend resolved lazily (Worker bindings only exist per request)
storage = _LazyStorage()


@router.post("/upload/initiate", response_model=UploadInitiateResponse)
async def initiate_upload(
    request: UploadInitiateRequest,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Initiate a blob upload - returns presigned PUT URL."""
    # Check if blob already exists
    result = db.execute(select(Blob).where(Blob.hash == request.hash))
    existing_blob = result.scalar_one_or_none()

    if existing_blob:
        # Blob already exists, increment ref count
        existing_blob.ref_count += 1
        existing_blob.last_accessed = datetime.utcnow()
        db.commit()

        return UploadInitiateResponse(
            upload_url="",
            blob_hash=request.hash,
            expires_in=0,
            chunk_size=0
        )

    # Enforce per-file size limit and per-account storage quota.
    if request.size > settings.MAX_FILE_SIZE:
        raise HTTPException(
            status_code=status.HTTP_413_REQUEST_ENTITY_TOO_LARGE,
            detail=f"File exceeds the maximum size of {settings.MAX_FILE_SIZE} bytes"
        )

    from models.models import Instance as InstanceModel
    instance_rows = db.execute(
        select(InstanceModel.storage_bytes).where(
            InstanceModel.account_id == current_account.id,
            InstanceModel.deleted_at.is_(None),
        )
    ).all()
    used_bytes = sum((row[0] or 0) for row in instance_rows)
    # The blob is content-addressed and shared across the account's
    # instances; count it once against the quota.
    blob_already_referenced = existing_blob is not None
    projected = used_bytes + (0 if blob_already_referenced else request.size)
    if projected > settings.STORAGE_QUOTA_BYTES:
        raise HTTPException(
            status_code=status.HTTP_413_REQUEST_ENTITY_TOO_LARGE,
            detail={
                "error": "storage_quota_exceeded",
                "message": "Storage quota exceeded for this account.",
                "used_bytes": used_bytes,
                "quota_bytes": settings.STORAGE_QUOTA_BYTES,
                "requested_bytes": request.size,
            }
        )

    # Get upload info from storage backend
    upload_info = await storage.initiate_upload(request.hash, request.size)

    return UploadInitiateResponse(
        upload_url=upload_info["upload_url"],
        blob_hash=request.hash,
        expires_in=upload_info.get("expires_in", 3600),
        chunk_size=upload_info.get("chunk_size", settings.MAX_CHUNK_SIZE)
    )


@router.post("/upload/complete", response_model=BlobInfoResponse)
async def complete_upload(
    request: UploadCompleteRequest,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Complete a blob upload - verify and register the blob."""
    hash = request.hash
    # Verify blob exists in storage and verify hash integrity
    upload_info = await storage.complete_upload(hash, 0)

    # For local storage, verify the hash matches (streaming: never load the
    # whole blob into memory — blobs can be gigabyte-sized modpacks).
    if settings.STORAGE_TYPE == "local":
        file_path = Path(settings.STORAGE_PATH) / hash[:2] / hash
        if file_path.exists():
            import hashlib
            hasher = hashlib.sha256()
            size = 0
            with open(file_path, 'rb') as f:
                for chunk in iter(lambda: f.read(1024 * 1024), b""):
                    hasher.update(chunk)
                    size += len(chunk)
            actual_hash = hasher.hexdigest()
            if actual_hash != hash:
                raise HTTPException(
                    status_code=status.HTTP_400_BAD_REQUEST,
                    detail="Hash mismatch: uploaded file does not match expected SHA-256"
                )
            upload_info["size"] = size
        else:
            raise HTTPException(
                status_code=status.HTTP_404_NOT_FOUND,
                detail="Blob not found in local storage"
            )

    # Register blob in database
    result = db.execute(select(Blob).where(Blob.hash == hash))
    existing_blob = result.scalar_one_or_none()

    if existing_blob:
        existing_blob.ref_count += 1
        existing_blob.last_accessed = datetime.utcnow()
        db.commit()
        return BlobInfoResponse.model_validate(existing_blob)

    # Determine storage path
    if settings.STORAGE_TYPE == "local":
        storage_path = f"local://{hash[:2]}/{hash}"
    else:
        storage_path = f"blobs/{hash[:2]}/{hash}"

    blob = Blob(
        hash=hash,
        size=upload_info["size"],
        ref_count=1,
        storage_path=storage_path,
        created_at=datetime.utcnow(),
        last_accessed=datetime.utcnow()
    )
    db.add(blob)
    db.commit()
    db.refresh(blob)

    return BlobInfoResponse.model_validate(blob)


#
# Durable session state lives on disk (STORAGE_PATH/parts/<upload_id>/):
#   session.json  — {hash, size, part_size, account_id, created_at}
#   part_00000..  — uploaded parts
# `parts_done` is derived from the files present, so a backend restart
# never loses upload progress.

MULTIPART_MIN_PART_SIZE = 8 * 1024 * 1024          # 8 MiB (default minimum)
MULTIPART_ABSOLUTE_MIN_PART_SIZE = 64 * 1024       # 64 KiB (explicit client choice)
MULTIPART_MAX_PART_SIZE = 512 * 1024 * 1024        # 512 MiB


def _multipart_dir(upload_id: str) -> Path:
    if not upload_id or any(c not in "0123456789abcdef-" for c in upload_id):
        raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="Invalid upload id")
    return Path(settings.STORAGE_PATH) / "parts" / upload_id


def _load_session(upload_id: str, current_account: Account) -> dict:
    session_file = _multipart_dir(upload_id) / "session.json"
    if not session_file.exists():
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Upload session not found")
    try:
        session = json.loads(session_file.read_text())
    except ValueError:
        raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="Corrupt upload session")
    # Account-scoped: only the creating account may touch the session.
    if int(session.get("account_id", -1)) != current_account.id:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Upload session not found")
    return session


def _parts_done(session_dir: Path) -> List[int]:
    done = []
    for p in session_dir.glob("part_*"):
        try:
            done.append(int(p.name.split("_", 1)[1]))
        except ValueError:
            continue
    return sorted(done)


@router.post("/upload/multipart/initiate", response_model=MultipartInitiateResponse)
async def multipart_initiate(
    request: MultipartInitiateRequest,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Start a resumable multipart upload session for one blob."""
    if is_worker_runtime():
        raise HTTPException(
            status_code=status.HTTP_501_NOT_IMPLEMENTED,
            detail="Resumable multipart uploads are not supported by the Cloudflare Worker deployment; "
                   "files of 256 MiB or more cannot be uploaded yet",
        )
    if request.size > settings.MAX_FILE_SIZE:
        raise HTTPException(status_code=status.HTTP_413_REQUEST_ENTITY_TOO_LARGE,
                            detail=f"File exceeds the maximum size of {settings.MAX_FILE_SIZE} bytes")

    # Quota: the whole blob counts once against the account quota.
    from models.models import Instance as InstanceModel
    instance_rows = db.execute(
        select(InstanceModel.storage_bytes).where(
            InstanceModel.account_id == current_account.id,
            InstanceModel.deleted_at.is_(None),
        )
    ).all()
    used_bytes = sum((row[0] or 0) for row in instance_rows)
    existing = db.execute(select(Blob).where(Blob.hash == request.hash)).scalar_one_or_none()
    projected = used_bytes + (0 if existing else request.size)
    if projected > settings.STORAGE_QUOTA_BYTES:
        raise HTTPException(status_code=status.HTTP_413_REQUEST_ENTITY_TOO_LARGE,
                            detail={"error": "storage_quota_exceeded",
                                    "used_bytes": used_bytes,
                                    "quota_bytes": settings.STORAGE_QUOTA_BYTES})

    part_size = request.part_size or MULTIPART_MAX_PART_SIZE
    # The client may choose smaller parts for resumability on flaky links;
    # only the default is clamped to the sane 8 MiB minimum.
    floor = MULTIPART_ABSOLUTE_MIN_PART_SIZE if request.part_size else MULTIPART_MIN_PART_SIZE
    part_size = max(floor, min(part_size, MULTIPART_MAX_PART_SIZE))
    part_count = max(1, (request.size + part_size - 1) // part_size)

    upload_id = f"{request.hash[:16]}-{uuid.uuid4().hex}"
    session_dir = _multipart_dir(upload_id)
    session_dir.mkdir(parents=True, exist_ok=True)
    (session_dir / "session.json").write_text(json.dumps({
        "hash": request.hash,
        "size": request.size,
        "part_size": part_size,
        "account_id": current_account.id,
        "created_at": datetime.utcnow().isoformat(),
    }))

    parts = []
    if settings.STORAGE_TYPE == "local":
        for n in range(part_count):
            parts.append(MultipartPartInfo(part=n, url=f"/api/v1/blobs/upload/multipart/{upload_id}/parts/{n}"))
    else:
        # MinIO/S3: presign PUTs to per-part objects; complete assembles them.
        for n in range(part_count):
            url = storage.presign_part_upload(f"blobs-parts/{upload_id}/{n}")
            parts.append(MultipartPartInfo(part=n, url=url))

    return MultipartInitiateResponse(
        upload_id=upload_id,
        part_size=part_size,
        part_count=part_count,
        parts_done=_parts_done(session_dir) if settings.STORAGE_TYPE == "local" else [],
        parts=parts,
    )


@router.get("/upload/multipart/{upload_id}", response_model=MultipartStatusResponse)
async def multipart_status(
    upload_id: str,
    current_account: Account = Depends(require_microsoft_account),
):
    """Resume information for an interrupted multipart upload."""
    session = _load_session(upload_id, current_account)
    part_count = max(1, (session["size"] + session["part_size"] - 1) // session["part_size"])
    return MultipartStatusResponse(
        upload_id=upload_id,
        hash=session["hash"],
        part_size=session["part_size"],
        part_count=part_count,
        parts_done=_parts_done(_multipart_dir(upload_id)),
    )


@router.put("/upload/multipart/{upload_id}/parts/{part_number}")
async def multipart_put_part(
    upload_id: str,
    part_number: int,
    request: Request,
    current_account: Account = Depends(require_microsoft_account),
):
    """Store one part of a multipart upload (local storage)."""
    if settings.STORAGE_TYPE != "local":
        raise HTTPException(status_code=status.HTTP_501_NOT_IMPLEMENTED,
                            detail="Direct part upload is only used with local storage; use presigned part URLs")
    session = _load_session(upload_id, current_account)
    if part_number < 0:
        raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="Invalid part number")
    part_file = _multipart_dir(upload_id) / f"part_{part_number:05d}"
    size = 0
    async with aiofiles.open(part_file, "wb") as out:
        async for chunk in request.stream():
            await out.write(chunk)
            size += len(chunk)
            if size > session["part_size"] * 2:
                part_file.unlink(missing_ok=True)
                raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="Part larger than declared part size")
    return {"part": part_number, "size": size}


@router.post("/upload/multipart/{upload_id}/complete", response_model=MultipartCompleteResponse)
async def multipart_complete(
    upload_id: str,
    request: MultipartCompleteRequest,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Assemble parts into the final blob, verify SHA-256, register it."""
    session = _load_session(upload_id, current_account)
    if request.hash != session["hash"]:
        raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="Hash mismatch with upload session")

    # Already registered?
    existing = db.execute(select(Blob).where(Blob.hash == request.hash)).scalar_one_or_none()
    if existing:
        existing.ref_count += 1
        existing.last_accessed = datetime.utcnow()
        db.commit()
        shutil.rmtree(_multipart_dir(upload_id), ignore_errors=True)
        return MultipartCompleteResponse(hash=existing.hash, size=existing.size)

    session_dir = _multipart_dir(upload_id)

    if settings.STORAGE_TYPE == "local":
        part_size = session["part_size"]
        total = session["size"]
        part_count = max(1, (total + part_size - 1) // part_size)
        done = _parts_done(session_dir)
        if len(done) < part_count:
            raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST,
                                detail={"error": "parts_missing",
                                        "parts_done": done,
                                        "part_count": part_count})

        final_dir = Path(settings.STORAGE_PATH) / request.hash[:2]
        final_dir.mkdir(parents=True, exist_ok=True)
        final_file = final_dir / request.hash
        hasher = hashlib.sha256()
        total_written = 0
        with open(final_file, "wb") as out:
            for n in range(part_count):
                with open(session_dir / f"part_{n:05d}", "rb") as part_in:
                    for chunk in iter(lambda: part_in.read(1024 * 1024), b""):
                        hasher.update(chunk)
                        out.write(chunk)
                        total_written += len(chunk)
        if total_written != total or hasher.hexdigest() != request.hash:
            final_file.unlink(missing_ok=True)
            raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST,
                                detail="Hash mismatch: assembled blob does not match expected SHA-256")

        blob = Blob(
            hash=request.hash,
            size=total_written,
            ref_count=1,
            storage_path=f"local://{request.hash[:2]}/{request.hash}",
        )
        db.add(blob)
        db.commit()
        db.refresh(blob)
        shutil.rmtree(session_dir, ignore_errors=True)
        return MultipartCompleteResponse(hash=blob.hash, size=blob.size)

    # MinIO/S3: assemble from per-part objects.
    try:
        storage.assemble_parts(f"blobs-parts/{upload_id}", request.hash, session["size"])
    except Exception as e:
        raise HTTPException(status_code=status.HTTP_500_INTERNAL_SERVER_ERROR,
                            detail=f"Failed to assemble multipart blob: {e}")

    blob = Blob(
        hash=request.hash,
        size=session["size"],
        ref_count=1,
        storage_path=f"blobs/{request.hash[:2]}/{request.hash}",
    )
    db.add(blob)
    db.commit()
    db.refresh(blob)
    return MultipartCompleteResponse(hash=blob.hash, size=blob.size)



@router.head("/{hash}", response_model=BlobExistsResponse)
async def check_blob_exists(
    hash: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Check if a blob exists (HEAD request)."""
    result = db.execute(select(Blob).where(Blob.hash == hash))
    blob = result.scalar_one_or_none()

    if not blob:
        # Also check storage directly
        exists, size = await storage.exists(hash)
        if exists:
            return BlobExistsResponse(exists=True, hash=hash, size=size)
        # 404 so clients can distinguish missing blobs; body still carries
        # exists=false for convenience.
        response = JSONResponse(status_code=404, content={"exists": False, "hash": hash})
        return response

    return BlobExistsResponse(exists=True, hash=blob.hash, size=blob.size)


@router.get("/{hash}", response_model=BlobInfoResponse)
def get_blob_info(
    hash: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Get blob metadata."""
    result = db.execute(select(Blob).where(Blob.hash == hash))
    blob = result.scalar_one_or_none()

    if not blob:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Blob not found"
        )

    return BlobInfoResponse.model_validate(blob)


@router.get("/{hash}/download")
async def get_download_url(
    hash: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Get presigned download URL for a blob."""
    result = db.execute(select(Blob).where(Blob.hash == hash))
    blob = result.scalar_one_or_none()

    if not blob:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Blob not found"
        )

    # Update last accessed
    blob.last_accessed = datetime.utcnow()
    db.commit()

    download_url = await storage.get_download_url(hash)

    return {"download_url": download_url, "expires_in": 3600}


# Direct upload/download endpoints for local storage
@router.put("/{hash}/upload-direct")
async def upload_direct(
    hash: str,
    request: Request,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Direct upload endpoint (local storage or R2 binding)."""
    if is_worker_runtime():
        binding = get_binding("BLOBS")
        if binding is None:
            raise HTTPException(status_code=status.HTTP_500_INTERNAL_SERVER_ERROR,
                                detail="R2 binding 'BLOBS' is not available")
        content = await request.body()
        import hashlib
        if hashlib.sha256(content).hexdigest() != hash:
            raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="Hash mismatch")
        object_name = f"blobs/{hash[:2]}/{hash}"
        await binding.put(object_name, content)
        result = db.execute(select(Blob).where(Blob.hash == hash))
        existing_blob = result.scalar_one_or_none()
        if existing_blob:
            existing_blob.ref_count += 1
            existing_blob.last_accessed = datetime.utcnow()
            db.commit()
        else:
            db.add(Blob(hash=hash, size=len(content), ref_count=1, storage_path=object_name,
                        created_at=datetime.utcnow(), last_accessed=datetime.utcnow()))
            db.commit()
        return {"status": "ok"}

    if settings.STORAGE_TYPE != "local":
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Direct upload only available with local storage"
        )
    
    file_path = Path(settings.STORAGE_PATH) / hash[:2] / hash
    file_path.parent.mkdir(parents=True, exist_ok=True)
    
    async with aiofiles.open(file_path, "wb") as f:
        content = await request.body()
        await f.write(content)
    
    # Verify hash
    import hashlib
    async with aiofiles.open(file_path, "rb") as f:
        content = await f.read()
        actual_hash = hashlib.sha256(content).hexdigest()
    
    if actual_hash != hash:
        await aiofiles.os.remove(file_path)
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Hash mismatch"
        )
    
    # Register in database
    result = db.execute(select(Blob).where(Blob.hash == hash))
    existing_blob = result.scalar_one_or_none()
    
    if existing_blob:
        existing_blob.ref_count += 1
        existing_blob.last_accessed = datetime.utcnow()
        db.commit()
    else:
        blob = Blob(
            hash=hash,
            size=len(content),
            ref_count=1,
            storage_path=f"local://{hash[:2]}/{hash}",
            created_at=datetime.utcnow(),
            last_accessed=datetime.utcnow()
        )
        db.add(blob)
        db.commit()
    
    return {"status": "ok"}


@router.get("/{hash}/download-direct")
async def download_direct(
    hash: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Direct download endpoint (local storage or R2 binding)."""
    if is_worker_runtime():
        binding = get_binding("BLOBS")
        if binding is None:
            raise HTTPException(status_code=status.HTTP_500_INTERNAL_SERVER_ERROR,
                                detail="R2 binding 'BLOBS' is not available")
        obj = await binding.get(f"blobs/{hash[:2]}/{hash}")
        if obj is None:
            raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="File not found")
        data = await obj.arrayBuffer()
        try:
            content = bytes(data)
        except TypeError:  # JS ArrayBuffer proxy on runtimes without auto-conversion
            content = bytes(data.to_py())
        from fastapi import Response as FastAPIResponse
        return FastAPIResponse(content=content, media_type="application/octet-stream")

    if settings.STORAGE_TYPE != "local":
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Direct download only available with local storage"
        )
    
    file_path = Path(settings.STORAGE_PATH) / hash[:2] / hash
    
    if not file_path.exists():
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="File not found"
        )
    
    from fastapi.responses import FileResponse, JSONResponse
    return FileResponse(
        path=file_path,
        filename=hash,
        media_type="application/octet-stream"
    )