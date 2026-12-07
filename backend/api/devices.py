"""
Device management API endpoints for TeslaLauncher.
Handles device registration, listing, and revocation.
"""
from datetime import datetime, timedelta
from typing import List, Optional
from fastapi import APIRouter, Depends, HTTPException, status
from sqlalchemy import select, func
from sqlalchemy.orm import Session
from pydantic import BaseModel, field_validator

from core.config import settings
from db.database import get_db
from models.models import Account, Device, DeviceStatus
from api.auth import get_current_account

router = APIRouter()


def _effective_device_status(device: Device) -> DeviceStatus:
    """Derive online/offline from heartbeat freshness.

    The launcher currently has no guaranteed "offline on exit" signal (dual-boot,
    crashes, forced close), so stored ONLINE can become stale. Treat a device as
    online only when it has a recent heartbeat.
    """
    if device.status == DeviceStatus.REVOKED:
        return DeviceStatus.REVOKED
    last_active = device.last_active
    if not last_active:
        return DeviceStatus.OFFLINE
    # Naive UTC timestamps are used throughout the backend.
    now = datetime.utcnow()
    if last_active.tzinfo is not None:
        # Be defensive if timezone-aware datetimes appear.
        try:
            from datetime import timezone
            now = datetime.now(timezone.utc)
        except Exception:
            pass
    return DeviceStatus.ONLINE if (now - last_active) <= timedelta(minutes=2) else DeviceStatus.OFFLINE


def _device_response(device: Device) -> DeviceResponse:
    resp = DeviceResponse.model_validate(device)
    resp.status = _effective_device_status(device)
    return resp


# Pydantic models
class DeviceRegisterRequest(BaseModel):
    name: str
    platform: str
    launcher_version: str
    push_token: Optional[str] = None

    @field_validator("name")
    @classmethod
    def validate_name(cls, v):
        if not v or not v.strip():
            raise ValueError("Device name cannot be empty")
        if len(v) > 100:
            raise ValueError("Device name too long")
        return v.strip()

    @field_validator("platform")
    @classmethod
    def validate_platform(cls, v):
        allowed = ["linux", "windows", "macos", "freebsd", "openbsd"]
        if v.lower() not in allowed:
            raise ValueError(f"Platform must be one of: {', '.join(allowed)}")
        return v.lower()


class DeviceUpdateRequest(BaseModel):
    name: Optional[str] = None
    push_token: Optional[str] = None

    @field_validator("name")
    @classmethod
    def validate_name(cls, v):
        if v is not None:
            if not v.strip():
                raise ValueError("Device name cannot be empty")
            if len(v) > 100:
                raise ValueError("Device name too long")
            return v.strip()
        return v


class DeviceResponse(BaseModel):
    id: int
    uuid: str
    name: str
    platform: str
    launcher_version: str
    status: DeviceStatus
    last_sync: Optional[datetime]
    last_active: Optional[datetime]
    created_at: datetime
    updated_at: datetime

    class Config:
        from_attributes = True


class DeviceListResponse(BaseModel):
    devices: List[DeviceResponse]
    total: int


# API Endpoints
@router.post("/register", response_model=DeviceResponse, status_code=status.HTTP_201_CREATED)
def register_device(
    request: DeviceRegisterRequest,
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Register this launcher installation for the current account.

    The launcher calls this on every sign-in, so reuse an existing device with
    the same name/platform instead of creating a duplicate row each time.
    """
    existing = db.execute(
        select(Device).where(
            Device.account_id == current_account.id,
            Device.name == request.name,
            Device.platform == request.platform,
            Device.status != DeviceStatus.REVOKED,
        )
    ).scalars().first()

    if existing is not None:
        existing.launcher_version = request.launcher_version
        if request.push_token is not None:
            existing.push_token = request.push_token
        existing.status = DeviceStatus.ONLINE
        existing.last_active = datetime.utcnow()
        db.commit()
        db.refresh(existing)
        return _device_response(existing)

    device = Device(
        account_id=current_account.id,
        name=request.name,
        platform=request.platform,
        launcher_version=request.launcher_version,
        push_token=request.push_token,
        status=DeviceStatus.ONLINE,
        last_active=datetime.utcnow()
    )
    db.add(device)
    db.commit()
    db.refresh(device)

    return _device_response(device)


@router.get("/", response_model=DeviceListResponse)
def list_devices(
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """List all devices for the current account."""
    result = db.execute(
        select(Device)
        .where(Device.account_id == current_account.id)
        .order_by(Device.last_active.desc().nullslast())
    )
    devices = result.scalars().all()

    return DeviceListResponse(
        devices=[_device_response(d) for d in devices],
        total=len(devices)
    )


@router.get("/{device_uuid}", response_model=DeviceResponse)
def get_device(
    device_uuid: str,
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Get a specific device by UUID."""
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

    return _device_response(device)


@router.patch("/{device_uuid}", response_model=DeviceResponse)
def update_device(
    device_uuid: str,
    request: DeviceUpdateRequest,
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Update device information (e.g., rename)."""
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

    if request.name is not None:
        device.name = request.name
    if request.push_token is not None:
        device.push_token = request.push_token

    device.updated_at = datetime.utcnow()
    db.commit()
    db.refresh(device)

    return _device_response(device)


@router.delete("/{device_uuid}", status_code=status.HTTP_204_NO_CONTENT)
def revoke_device(
    device_uuid: str,
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Revoke a device (removes authorization and prevents future access)."""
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

    # Mark as revoked instead of deleting to preserve history
    device.status = DeviceStatus.REVOKED
    device.updated_at = datetime.utcnow()
    db.commit()


@router.post("/{device_uuid}/heartbeat")
def device_heartbeat(
    device_uuid: str,
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Update device last_active timestamp (heartbeat)."""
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

    if device.status == DeviceStatus.REVOKED:
        raise HTTPException(
            status_code=status.HTTP_403_FORBIDDEN,
            detail="Device has been revoked"
        )

    device.last_active = datetime.utcnow()
    device.status = DeviceStatus.ONLINE
    db.commit()

    return {"status": "ok"}


@router.post("/{device_uuid}/offline")
def device_offline(
    device_uuid: str,
    current_account: Account = Depends(get_current_account),
    db: Session = Depends(get_db)
):
    """Mark device offline (best-effort on explicit logout/exit)."""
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

    if device.status != DeviceStatus.REVOKED:
        device.status = DeviceStatus.OFFLINE
        device.last_active = datetime.utcnow()
        device.updated_at = datetime.utcnow()
        db.commit()

    return {"status": "ok"}