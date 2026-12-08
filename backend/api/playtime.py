"""
Playtime tracking API endpoints for TeslaLauncher.
Handles cross-device playtime session aggregation.
"""
from datetime import datetime, timedelta
from typing import List, Optional
from fastapi import APIRouter, Depends, HTTPException, status, Query
from sqlalchemy import select, func, and_, or_, UniqueConstraint
from sqlalchemy.orm import Session
from pydantic import BaseModel, field_validator

from core.config import settings
from db.database import get_db
from models.models import Account, Instance, Device, PlaytimeSession
from api.auth import get_current_account

router = APIRouter()


# Pydantic models
class PlaytimeSessionRequest(BaseModel):
    instance_uuid: str
    device_uuid: str
    start_time: datetime
    end_time: Optional[datetime] = None
    duration_ms: Optional[int] = None

    @field_validator("duration_ms")
    @classmethod
    def validate_duration(cls, v):
        if v is not None and v < 0:
            raise ValueError("duration_ms cannot be negative")
        return v

    @field_validator("end_time")
    @classmethod
    def validate_end_time(cls, v, info):
        start = info.data.get("start_time")
        if v is not None and start is not None and v < start:
            raise ValueError("end_time cannot be before start_time")
        return v


class PlaytimeSessionResponse(BaseModel):
    id: int
    uuid: str
    instance_uuid: str
    device_uuid: str
    start_time: datetime
    end_time: Optional[datetime]
    duration_ms: Optional[int]
    synced_at: datetime
    is_active: bool

    class Config:
        from_attributes = True


def _playtime_session_response(session: PlaytimeSession) -> PlaytimeSessionResponse:
    """Build the response with UUID fields resolved from the relationships
    (the ORM row stores integer FKs, not UUIDs)."""
    return PlaytimeSessionResponse(
        id=session.id,
        uuid=session.uuid,
        instance_uuid=session.instance.uuid if session.instance else "",
        device_uuid=session.device.uuid if session.device else "",
        start_time=session.start_time,
        end_time=session.end_time,
        duration_ms=session.duration_ms,
        synced_at=session.synced_at,
        is_active=session.is_active,
    )


def _resolve_instance(db: Session, account: Account, identifier: str) -> Optional[Instance]:
    """Resolve an instance by backend UUID or by stable Tesla instance ID.

    The launcher knows instances by their Tesla ID; older clients sent the
    backend UUID. Both are accepted, always scoped to the owning account.
    """
    if not identifier:
        return None
    return db.execute(
        select(Instance).where(
            Instance.account_id == account.id,
            or_(Instance.uuid == identifier, Instance.tesla_instance_id == identifier),
        )
    ).scalar_one_or_none()


class PlaytimeAggregateResponse(BaseModel):
    instance_uuid: str
    instance_name: str
    total_duration_ms: int
    local_duration_ms: int
    cloud_duration_ms: int
    session_count: int
    last_played: Optional[datetime]
    device_breakdown: List[dict]


# API Endpoints
@router.post("/sessions", response_model=PlaytimeSessionResponse, status_code=status.HTTP_201_CREATED)
def create_playtime_session(
    request: PlaytimeSessionRequest,
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Submit a playtime session event."""
    # Verify instance ownership
    instance = _resolve_instance(db, current_account, request.instance_uuid)

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    # Verify device ownership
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

    # Check for duplicate session (same instance, device, start_time)
    result = db.execute(
        select(PlaytimeSession).where(
            PlaytimeSession.instance_id == instance.id,
            PlaytimeSession.device_id == device.id,
            PlaytimeSession.start_time == request.start_time
        )
    )
    existing = result.scalar_one_or_none()

    if existing:
        # Update existing session if end_time provided
        if request.end_time is not None:
            existing.end_time = request.end_time
            existing.duration_ms = request.duration_ms
            existing.is_active = False
            existing.synced_at = datetime.utcnow()
            db.commit()
            db.refresh(existing)
        return _playtime_session_response(existing)

    # Create new session
    session = PlaytimeSession(
        instance_id=instance.id,
        device_id=device.id,
        start_time=request.start_time,
        end_time=request.end_time,
        duration_ms=request.duration_ms,
        is_active=request.end_time is None
    )
    db.add(session)
    db.commit()
    db.refresh(session)

    return _playtime_session_response(session)


@router.patch("/sessions/{session_uuid}", response_model=PlaytimeSessionResponse)
def update_playtime_session(
    session_uuid: str,
    end_time: datetime,
    duration_ms: int,
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Update a playtime session with end time (when session ends)."""
    result = db.execute(
        select(PlaytimeSession)
        .join(Instance)
        .where(
            PlaytimeSession.uuid == session_uuid,
            Instance.account_id == current_account.id
        )
    )
    session = result.scalar_one_or_none()

    if not session:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Playtime session not found"
        )

    session.end_time = end_time
    session.duration_ms = duration_ms
    session.is_active = False
    session.synced_at = datetime.utcnow()
    db.commit()
    db.refresh(session)

    return _playtime_session_response(session)


@router.get("/", response_model=List[PlaytimeAggregateResponse])
def get_playtime_summary(
    instance_uuid: Optional[str] = Query(None, description="Filter by instance UUID"),
    days: int = Query(30, ge=1, le=365, description="Days of history to include"),
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Get aggregated playtime across all devices."""
    cutoff_date = datetime.utcnow() - timedelta(days=days)

    # Base query for instances
    instance_query = select(Instance).where(Instance.account_id == current_account.id)
    if instance_uuid:
        instance_query = instance_query.where(
            or_(Instance.uuid == instance_uuid, Instance.tesla_instance_id == instance_uuid))

    result = db.execute(instance_query)
    instances = result.scalars().all()

    aggregates = []

    for instance in instances:
        # Get all sessions for this instance within time range
        session_query = (
            select(PlaytimeSession)
            .where(
                PlaytimeSession.instance_id == instance.id,
                PlaytimeSession.start_time >= cutoff_date
            )
        )
        result = db.execute(session_query)
        sessions = result.scalars().all()

        if not sessions:
            continue

        # Aggregate
        total_duration = sum(s.duration_ms or 0 for s in sessions if s.duration_ms)
        session_count = len(sessions)
        last_played = max((s.start_time for s in sessions))

        # Device breakdown
        device_stats = {}
        for session in sessions:
            if session.duration_ms and session.device:
                device_uuid = session.device.uuid if session.device else "unknown"
                device_name = session.device.name if session.device else "unknown"
                key = f"{device_uuid}:{device_name}"
                if key not in device_stats:
                    device_stats[key] = {"device_uuid": device_uuid, "device_name": device_name, "duration_ms": 0, "session_count": 0}
                device_stats[key]["duration_ms"] += session.duration_ms
                device_stats[key]["session_count"] += 1

        # Separate local vs cloud (this would need device context)
        # For now, all sessions are "cloud" since they're synced
        cloud_duration = total_duration

        aggregates.append(PlaytimeAggregateResponse(
            instance_uuid=instance.uuid,
            instance_name=instance.name,
            total_duration_ms=total_duration,
            local_duration_ms=0,  # Would need local device tracking
            cloud_duration_ms=cloud_duration,
            session_count=session_count,
            last_played=last_played,
            device_breakdown=list(device_stats.values())
        ))

    return aggregates


@router.get("/instances/{instance_uuid}", response_model=PlaytimeAggregateResponse)
def get_instance_playtime(
    instance_uuid: str,
    days: int = Query(30, ge=1, le=365),
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Get playtime details for a specific instance."""
    # Verify instance ownership
    instance = _resolve_instance(db, current_account, instance_uuid)

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    cutoff_date = datetime.utcnow() - timedelta(days=days)

    session_query = (
        select(PlaytimeSession)
        .where(
            PlaytimeSession.instance_id == instance.id,
            PlaytimeSession.start_time >= cutoff_date
        )
    )
    result = db.execute(session_query)
    sessions = result.scalars().all()

    total_duration = sum(s.duration_ms or 0 for s in sessions if s.duration_ms)
    session_count = len(sessions)
    last_played = max((s.start_time for s in sessions), default=None)

    device_stats = {}
    for session in sessions:
        if session.duration_ms and session.device:
            key = f"{session.device.uuid}:{session.device.name}"
            if key not in device_stats:
                device_stats[key] = {"device_uuid": session.device.uuid, "device_name": session.device.name, "duration_ms": 0, "session_count": 0}
            device_stats[key]["duration_ms"] += session.duration_ms
            device_stats[key]["session_count"] += 1

    return PlaytimeAggregateResponse(
        instance_uuid=instance.uuid,
        instance_name=instance.name,
        total_duration_ms=total_duration,
        local_duration_ms=0,
        cloud_duration_ms=total_duration,
        session_count=session_count,
        last_played=last_played,
        device_breakdown=list(device_stats.values())
    )


@router.get("/sync/{instance_uuid}", response_model=List[PlaytimeSessionResponse])
def get_cloud_playtime_sessions(
    instance_uuid: str,
    days: int = Query(365, ge=1, le=365),
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Get all playtime sessions from cloud for sync (includes all devices)."""
    # Verify instance ownership
    instance = _resolve_instance(db, current_account, instance_uuid)

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    cutoff_date = datetime.utcnow() - timedelta(days=days)

    session_query = (
        select(PlaytimeSession)
        .where(
            PlaytimeSession.instance_id == instance.id,
            PlaytimeSession.start_time >= cutoff_date,
            PlaytimeSession.is_active == False  # Only completed sessions
        )
        .order_by(PlaytimeSession.start_time.desc())
    )
    result = db.execute(session_query)
    sessions = result.scalars().all()

    return [_playtime_session_response(s) for s in sessions]


@router.post("/sync", response_model=dict)
def sync_playtime_sessions(
    instance_uuid: str,
    device_uuid: str,
    sessions: List[PlaytimeSessionRequest],
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Sync playtime sessions from a device - handles deduplication and conflict resolution."""
    # Verify instance ownership
    instance = _resolve_instance(db, current_account, instance_uuid)

    if not instance:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Instance not found"
        )

    # Verify device ownership
    result = db.execute(
        select(Device).where(
            Device.uuid == device_uuid,
            Device.account_id == current_account.id
        )
    )
    device = result.scalar_one_or_none()

    if not device:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Device not found"
        )

    synced_count = 0
    skipped_count = 0
    conflicts = []

    for session_req in sessions:
        # Check for existing session (deduplication by instance, device, start_time)
        result = db.execute(
            select(PlaytimeSession).where(
                PlaytimeSession.instance_id == instance.id,
                PlaytimeSession.device_id == device.id,
                PlaytimeSession.start_time == session_req.start_time
            )
        )
        existing = result.scalar_one_or_none()

        if existing:
            # Session exists - update if new data is more complete
            if session_req.end_time is not None and (existing.end_time is None or 
                    session_req.duration_ms and session_req.duration_ms > (existing.duration_ms or 0)):
                existing.end_time = session_req.end_time
                existing.duration_ms = session_req.duration_ms
                existing.is_active = False
                existing.synced_at = datetime.utcnow()
                db.commit()
                synced_count += 1
            else:
                skipped_count += 1
        else:
            # Create new session
            session = PlaytimeSession(
                instance_id=instance.id,
                device_id=device.id,
                start_time=session_req.start_time,
                end_time=session_req.end_time,
                duration_ms=session_req.duration_ms,
                is_active=session_req.end_time is None
            )
            db.add(session)
            synced_count += 1

    db.commit()

    return {
        "synced": synced_count,
        "skipped": skipped_count,
        "conflicts": conflicts
    }