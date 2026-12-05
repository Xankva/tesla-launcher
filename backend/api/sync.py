"""
Synchronization API endpoints for TeslaLauncher.
Handles sync session management, status tracking, and conflict reporting.
"""
from datetime import datetime
from typing import List, Optional
from fastapi import APIRouter, Depends, HTTPException, status, Query
from sqlalchemy import select, func
from sqlalchemy.orm import Session
from pydantic import BaseModel, field_validator

from core.config import settings
from db.database import get_db
from models.models import Account, Instance, Device, SyncSession, SyncStatus
from api.auth import require_microsoft_account

router = APIRouter()


# Pydantic models
class SyncStartRequest(BaseModel):
    instance_uuid: str
    baseline_revision: int
    target_revision: int = 0  # 0 means latest
    device_uuid: str  # Required to identify which device is syncing


class SyncStartResponse(BaseModel):
    sync_id: str
    status: SyncStatus
    message: str


class SyncStatusResponse(BaseModel):
    id: int
    uuid: str
    instance_uuid: str
    device_uuid: str
    status: SyncStatus
    baseline_revision: int
    target_revision: int
    files_uploaded: int
    files_downloaded: int
    files_deleted: int
    bytes_uploaded: int
    bytes_downloaded: int
    error_message: Optional[str]
    started_at: datetime
    completed_at: Optional[datetime]

    class Config:
        from_attributes = True


class SyncListResponse(BaseModel):
    sessions: List[SyncStatusResponse]
    total: int


# API Endpoints
@router.post("/start", response_model=SyncStartResponse)
def start_sync(
    request: SyncStartRequest,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Start a new synchronization session."""
    # Verify instance ownership
    result = db.execute(
        select(Instance).where(
            Instance.uuid == request.instance_uuid,
            Instance.account_id == current_account.id
        )
    )
    instance = result.scalar_one_or_none()

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    # Get device from request
    result = db.execute(
        select(Device).where(
            Device.uuid == request.device_uuid,
            Device.account_id == current_account.id
        )
    )
    device = result.scalar_one_or_none()

    if not device:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Device not found"
        )

    # Determine target revision
    target_revision = request.target_revision if request.target_revision > 0 else instance.latest_revision

    # Create sync session
    sync_session = SyncSession(
        instance_id=instance.id,
        device_id=device.id,
        status=SyncStatus.RUNNING,
        baseline_revision=request.baseline_revision,
        target_revision=target_revision,
        started_at=datetime.utcnow()
    )
    db.add(sync_session)
    db.commit()
    db.refresh(sync_session)

    return SyncStartResponse(
        sync_id=sync_session.uuid,
        status=sync_session.status,
        message="Sync session started"
    )


@router.get("/{sync_uuid}", response_model=SyncStatusResponse)
def get_sync_status(
    sync_uuid: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Get synchronization session status."""
    result = db.execute(
        select(SyncSession)
        .join(Instance)
        .where(
            SyncSession.uuid == sync_uuid,
            Instance.account_id == current_account.id
        )
    )
    sync_session = result.scalar_one_or_none()

    if not sync_session:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Sync session not found"
        )

    return SyncStatusResponse.model_validate(sync_session)


@router.get("/", response_model=SyncListResponse)
def list_sync_sessions(
    instance_uuid: Optional[str] = Query(None, description="Filter by instance UUID"),
    status_filter: Optional[SyncStatus] = Query(None, description="Filter by status"),
    limit: int = Query(50, ge=1, le=100),
    offset: int = Query(0, ge=0),
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """List synchronization sessions for the current account."""
    query = (
        select(SyncSession)
        .join(Instance)
        .where(Instance.account_id == current_account.id)
    )

    if instance_uuid:
        query = query.where(Instance.uuid == instance_uuid)

    if status_filter:
        query = query.where(SyncSession.status == status_filter)

    query = query.order_by(SyncSession.started_at.desc()).limit(limit).offset(offset)
    result = db.execute(query)
    sessions = result.scalars().all()

    # Get total count
    count_query = (
        select(func.count(SyncSession.id))
        .join(Instance)
        .where(Instance.account_id == current_account.id)
    )
    if instance_uuid:
        count_query = count_query.where(Instance.uuid == instance_uuid)
    if status_filter:
        count_query = count_query.where(SyncSession.status == status_filter)

    total_result = db.execute(count_query)
    total = total_result.scalar() or 0

    return SyncListResponse(
        sessions=[SyncStatusResponse.model_validate(s) for s in sessions],
        total=total
    )


@router.post("/{sync_uuid}/resume", response_model=SyncStatusResponse)
def resume_sync(
    sync_uuid: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Resume a paused or failed synchronization session."""
    result = db.execute(
        select(SyncSession)
        .join(Instance)
        .where(
            SyncSession.uuid == sync_uuid,
            Instance.account_id == current_account.id
        )
    )
    sync_session = result.scalar_one_or_none()

    if not sync_session:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Sync session not found"
        )

    if sync_session.status not in [SyncStatus.PAUSED, SyncStatus.FAILED]:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail=f"Cannot resume sync with status: {sync_session.status}"
        )

    sync_session.status = SyncStatus.RUNNING
    db.commit()
    db.refresh(sync_session)

    return SyncStatusResponse.model_validate(sync_session)


@router.post("/{sync_uuid}/pause", response_model=SyncStatusResponse)
def pause_sync(
    sync_uuid: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Pause a running synchronization session."""
    result = db.execute(
        select(SyncSession)
        .join(Instance)
        .where(
            SyncSession.uuid == sync_uuid,
            Instance.account_id == current_account.id
        )
    )
    sync_session = result.scalar_one_or_none()

    if not sync_session:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Sync session not found"
        )

    if sync_session.status != SyncStatus.RUNNING:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail=f"Cannot pause sync with status: {sync_session.status}"
        )

    sync_session.status = SyncStatus.PAUSED
    db.commit()
    db.refresh(sync_session)

    return SyncStatusResponse.model_validate(sync_session)


@router.post("/{sync_uuid}/cancel", response_model=SyncStatusResponse)
def cancel_sync(
    sync_uuid: str,
    current_account: Account = Depends(require_microsoft_account),
    db: Session = Depends(get_db)
):
    """Cancel a synchronization session."""
    result = db.execute(
        select(SyncSession)
        .join(Instance)
        .where(
            SyncSession.uuid == sync_uuid,
            Instance.account_id == current_account.id
        )
    )
    sync_session = result.scalar_one_or_none()

    if not sync_session:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Sync session not found"
        )

    if sync_session.status in [SyncStatus.COMPLETED, SyncStatus.CANCELLED]:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail=f"Cannot cancel sync with status: {sync_session.status}"
        )

    sync_session.status = SyncStatus.CANCELLED
    sync_session.completed_at = datetime.utcnow()
    db.commit()
    db.refresh(sync_session)

    return SyncStatusResponse.model_validate(sync_session)