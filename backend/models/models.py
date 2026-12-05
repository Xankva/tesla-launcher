"""
Database models for TeslaLauncher backend.
Defines all tables for accounts, devices, instances, blobs, sync sessions, and playtime.
"""
from __future__ import annotations
from datetime import datetime
from enum import Enum as PyEnum
from typing import Optional, List
from sqlalchemy import (
    String, Text, DateTime, Integer, BigInteger, ForeignKey,
    UniqueConstraint, Index, Enum as SQLEnum, Boolean, JSON,
    Column, Table
)
from sqlalchemy.orm import relationship, declared_attr
from db.database import Base
import uuid


class DeviceStatus(str, PyEnum):
    """Device connection status."""
    ONLINE = "online"
    OFFLINE = "offline"
    REVOKED = "revoked"


class SyncStatus(str, PyEnum):
    """Synchronization session status."""
    PENDING = "pending"
    RUNNING = "running"
    PAUSED = "paused"
    COMPLETED = "completed"
    FAILED = "failed"
    CANCELLED = "cancelled"


class Account(Base):
    """User account model."""
    __tablename__ = "accounts"

    id = Column(Integer, primary_key=True, autoincrement=True)
    uuid = Column(String(36), unique=True, default=lambda: str(uuid.uuid4()), index=True)
    email = Column(String(255), unique=True, index=True)
    password_hash = Column(String(255))
    # Identity provider used to create this account. Tesla Cloud sync is only
    # available to accounts created through the Microsoft/Minecraft login.
    auth_provider = Column(String(32), default="email", nullable=False, index=True)
    # Mojang/Microsoft player identity (only set for MSA accounts).
    msa_uuid = Column(String(64), nullable=True, unique=True, index=True)
    player_name = Column(String(64), nullable=True)
    email_verified = Column(Boolean, default=False)
    verification_token = Column(String(255), nullable=True)
    verification_token_expires = Column(DateTime, nullable=True)
    reset_token = Column(String(255), nullable=True)
    reset_token_expires = Column(DateTime, nullable=True)
    created_at = Column(DateTime, default=datetime.utcnow)
    updated_at = Column(DateTime, default=datetime.utcnow, onupdate=datetime.utcnow)
    last_login = Column(DateTime, nullable=True)

    # Relationships
    devices = relationship("Device", back_populates="account", cascade="all, delete-orphan")
    instances = relationship("Instance", back_populates="account", cascade="all, delete-orphan")

    __table_args__ = ()


class Device(Base):
    """Registered device model."""
    __tablename__ = "devices"

    id = Column(Integer, primary_key=True, autoincrement=True)
    uuid = Column(String(36), unique=True, default=lambda: str(uuid.uuid4()), index=True)
    account_id = Column(Integer, ForeignKey("accounts.id", ondelete="CASCADE"), index=True)
    name = Column(String(100))
    platform = Column(String(50))  # linux, windows, macos
    launcher_version = Column(String(50))
    status = Column(SQLEnum(DeviceStatus), default=DeviceStatus.OFFLINE, index=True)
    last_sync = Column(DateTime, nullable=True)
    last_active = Column(DateTime, nullable=True)
    push_token = Column(String(500), nullable=True)
    created_at = Column(DateTime, default=datetime.utcnow)
    updated_at = Column(DateTime, default=datetime.utcnow, onupdate=datetime.utcnow)

    account = relationship("Account", back_populates="devices")
    sync_sessions = relationship("SyncSession", back_populates="device")
    playtime_sessions = relationship("PlaytimeSession", back_populates="device")


class Instance(Base):
    """Cloud instance model."""
    __tablename__ = "instances"

    id = Column(Integer, primary_key=True, autoincrement=True)
    uuid = Column(String(36), unique=True, default=lambda: str(uuid.uuid4()), index=True)
    tesla_instance_id = Column(String(64), unique=True, index=True)
    account_id = Column(Integer, ForeignKey("accounts.id", ondelete="CASCADE"), index=True)
    name = Column(String(200))
    icon_key = Column(String(100), nullable=True)
    latest_revision = Column(Integer, default=0)
    storage_bytes = Column(BigInteger, default=0)
    created_at = Column(DateTime, default=datetime.utcnow)
    updated_at = Column(DateTime, default=datetime.utcnow, onupdate=datetime.utcnow)
    deleted_at = Column(DateTime, nullable=True)

    account = relationship("Account", back_populates="instances")
    revisions = relationship("InstanceRevision", back_populates="instance", cascade="all, delete-orphan")
    sync_sessions = relationship("SyncSession", back_populates="instance")
    playtime_sessions = relationship("PlaytimeSession", back_populates="instance")

    @property
    def synced(self) -> bool:
        """True once at least one complete revision has been uploaded."""
        return (self.latest_revision or 0) > 0

    @property
    def last_synced_at(self):
        """Timestamp of the latest successful revision, if any."""
        return self.updated_at if self.synced else None


class InstanceRevision(Base):
    """Instance revision/snapshot model.

    Snapshots are immutable and form a parent chain: every new revision
    records the revision it was derived from (parent_revision) and a
    monotonically increasing generation counter. Rollback creates a NEW
    revision whose content matches an older one; history is never rewritten.
    """
    __tablename__ = "instance_revisions"

    id = Column(Integer, primary_key=True, autoincrement=True)
    instance_id = Column(Integer, ForeignKey("instances.id", ondelete="CASCADE"), index=True)
    revision = Column(Integer, index=True)
    # Immutable snapshot identity (v2 protocol).
    snapshot_uuid = Column(String(36), unique=True, default=lambda: str(uuid.uuid4()), index=True)
    parent_revision = Column(Integer, nullable=True)
    generation = Column(Integer, default=1)
    manifest_hash = Column(String(64))
    created_by_device_id = Column(Integer, ForeignKey("devices.id"))
    file_count = Column(Integer, default=0)
    total_bytes = Column(BigInteger, default=0)
    created_at = Column(DateTime, default=datetime.utcnow)
    description = Column(Text, nullable=True)

    instance = relationship("Instance", back_populates="revisions")
    created_by_device = relationship("Device")

    __table_args__ = (
        UniqueConstraint("instance_id", "revision", name="uq_instance_revision"),
    )


class Blob(Base):
    """Content-addressed blob storage model."""
    __tablename__ = "blobs"

    hash = Column(String(64), primary_key=True)
    size = Column(BigInteger)
    ref_count = Column(Integer, default=1)
    storage_path = Column(String(500))
    created_at = Column(DateTime, default=datetime.utcnow)
    last_accessed = Column(DateTime, default=datetime.utcnow, onupdate=datetime.utcnow)

    __table_args__ = (
        Index("ix_blobs_ref_count", "ref_count"),
    )


class SyncSession(Base):
    """Synchronization session model."""
    __tablename__ = "sync_sessions"

    id = Column(Integer, primary_key=True, autoincrement=True)
    uuid = Column(String(36), unique=True, default=lambda: str(uuid.uuid4()), index=True)
    instance_id = Column(Integer, ForeignKey("instances.id", ondelete="CASCADE"), index=True)
    device_id = Column(Integer, ForeignKey("devices.id", ondelete="CASCADE"), index=True)
    status = Column(SQLEnum(SyncStatus), default=SyncStatus.PENDING, index=True)
    baseline_revision = Column(Integer, default=0)
    target_revision = Column(Integer, default=0)
    files_uploaded = Column(Integer, default=0)
    files_downloaded = Column(Integer, default=0)
    files_deleted = Column(Integer, default=0)
    bytes_uploaded = Column(BigInteger, default=0)
    bytes_downloaded = Column(BigInteger, default=0)
    error_message = Column(Text, nullable=True)
    started_at = Column(DateTime, default=datetime.utcnow)
    completed_at = Column(DateTime, nullable=True)
    created_at = Column(DateTime, default=datetime.utcnow)

    instance = relationship("Instance", back_populates="sync_sessions")
    device = relationship("Device", back_populates="sync_sessions")

    __table_args__ = ()


class PlaytimeSession(Base):
    """Playtime session model for cross-device tracking."""
    __tablename__ = "playtime_sessions"

    id = Column(Integer, primary_key=True, autoincrement=True)
    uuid = Column(String(36), unique=True, default=lambda: str(uuid.uuid4()), index=True)
    instance_id = Column(Integer, ForeignKey("instances.id", ondelete="CASCADE"), index=True)
    device_id = Column(Integer, ForeignKey("devices.id", ondelete="CASCADE"), index=True)
    start_time = Column(DateTime, index=True)
    end_time = Column(DateTime, nullable=True)
    duration_ms = Column(BigInteger, nullable=True)
    synced_at = Column(DateTime, default=datetime.utcnow)
    is_active = Column(Boolean, default=True)

    instance = relationship("Instance", back_populates="playtime_sessions")
    device = relationship("Device", back_populates="playtime_sessions")

    __table_args__ = (
        UniqueConstraint("instance_id", "device_id", "start_time", name="uq_playtime_session"),
    )