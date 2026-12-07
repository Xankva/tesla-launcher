# TeslaLauncher Database Schema

## Overview

PostgreSQL database schema for TeslaLauncher cloud synchronization backend.

## Tables

### accounts

User accounts for TeslaLauncher cloud synchronization.

| Column | Type | Constraints | Description |
| -------- | ------ | ------------- | ------------- |
| id | INTEGER | PRIMARY KEY, AUTOINCREMENT | Internal account ID |
| uuid | VARCHAR(36) | UNIQUE, NOT NULL | Public account UUID |
| email | VARCHAR(255) | UNIQUE, NOT NULL | User email address |
| password_hash | VARCHAR(255) | NOT NULL | Argon2id password hash |
| email_verified | BOOLEAN | DEFAULT FALSE | Email verification status |
| verification_token | VARCHAR(255) | NULLABLE | Email verification token |
| verification_token_expires | TIMESTAMP | NULLABLE | Verification token expiry |
| reset_token | VARCHAR(255) | NULLABLE | Password reset token |
| reset_token_expires | TIMESTAMP | NULLABLE | Reset token expiry |
| created_at | TIMESTAMP | DEFAULT NOW() | Account creation time |
| updated_at | TIMESTAMP | DEFAULT NOW() | Last update time |
| last_login | TIMESTAMP | NULLABLE | Last login time |

**Indexes:**

- `ix_accounts_email` ON email
- `ix_accounts_uuid` ON uuid

### devices

Registered devices for each account.

| Column | Type | Constraints | Description |
| -------- | ------ | ------------- | ------------- |
| id | INTEGER | PRIMARY KEY, AUTOINCREMENT | Internal device ID |
| uuid | VARCHAR(36) | UNIQUE, NOT NULL | Public device UUID |
| account_id | INTEGER | FK → accounts.id, NOT NULL | Owning account |
| name | VARCHAR(100) | NOT NULL | Device display name |
| platform | VARCHAR(50) | NOT NULL | OS platform (linux/windows/macos) |
| launcher_version | VARCHAR(50) | NOT NULL | TeslaLauncher version |
| status | ENUM | DEFAULT 'offline' | Device status |
| last_sync | TIMESTAMP | NULLABLE | Last sync timestamp |
| last_active | TIMESTAMP | NULLABLE | Last heartbeat |
| push_token | VARCHAR(500) | NULLABLE | Push notification token |
| created_at | TIMESTAMP | DEFAULT NOW() | Registration time |
| updated_at | TIMESTAMP | DEFAULT NOW() | Last update |

Enum: device_status

- `online` - Device is active
- `offline` - Device is inactive
- `revoked` - Device access revoked

**Indexes:**

- `ix_devices_account_id` ON account_id
- `ix_devices_uuid` ON uuid
- `ix_devices_status` ON status

### instances

Cloud-synchronized Minecraft instances.

| Column | Type | Constraints | Description |
| -------- | ------ | ------------- | ------------- |
| id | INTEGER | PRIMARY KEY, AUTOINCREMENT | Internal instance ID |
| uuid | VARCHAR(36) | UNIQUE, NOT NULL | Public instance UUID |
| tesla_instance_id | VARCHAR(64) | UNIQUE, NOT NULL | Stable Tesla Instance ID (tsl_<uuid>) |
| account_id | INTEGER | FK → accounts.id, NOT NULL | Owning account |
| name | VARCHAR(200) | NOT NULL | Instance display name |
| icon_key | VARCHAR(100) | NULLABLE | Icon identifier |
| latest_revision | INTEGER | DEFAULT 0 | Latest revision number |
| storage_bytes | BIGINT | DEFAULT 0 | Total storage used |
| created_at | TIMESTAMP | DEFAULT NOW() | Creation time |
| updated_at | TIMESTAMP | DEFAULT NOW() | Last update |
| deleted_at | TIMESTAMP | NULLABLE | Soft delete timestamp |

**Indexes:**

- `ix_instances_account_id` ON account_id
- `ix_instances_tesla_instance_id` ON tesla_instance_id
- `ix_instances_uuid` ON uuid

### instance_revisions

Immutable snapshots of instance state.

| Column | Type | Constraints | Description |
| -------- | ------ | ------------- | ------------- |
| id | INTEGER | PRIMARY KEY, AUTOINCREMENT | Internal revision ID |
| instance_id | INTEGER | FK → instances.id, NOT NULL | Parent instance |
| revision | INTEGER | NOT NULL | Revision number |
| manifest_hash | VARCHAR(64) | NOT NULL | SHA-256 of manifest |
| created_by_device_id | INTEGER | FK → devices.id | Device that created revision |
| file_count | INTEGER | DEFAULT 0 | Number of files in revision |
| total_bytes | BIGINT | DEFAULT 0 | Total size of revision |
| created_at | TIMESTAMP | DEFAULT NOW() | Creation time |
| description | TEXT | NULLABLE | Optional description |

**Constraints:**

- UNIQUE(instance_id, revision)

**Indexes:**

- `ix_instance_revisions_instance_id` ON instance_id
- `ix_instance_revisions_revision` ON revision

### blobs

Content-addressed file storage (deduplicated).

| Column | Type | Constraints | Description |
| -------- | ------ | ------------- | ------------- |
| hash | VARCHAR(64) | PRIMARY KEY | SHA-256 hash (hex) |
| size | BIGINT | NOT NULL | File size in bytes |
| ref_count | INTEGER | DEFAULT 1 | Reference count |
| storage_path | VARCHAR(500) | NOT NULL | MinIO object path |
| created_at | TIMESTAMP | DEFAULT NOW() | Creation time |
| last_accessed | TIMESTAMP | DEFAULT NOW() | Last access time |

**Indexes:**

- `ix_blobs_hash` ON hash
- `ix_blobs_ref_count` ON ref_count

### sync_sessions

Synchronization session tracking.

| Column | Type | Constraints | Description |
| -------- | ------ | ------------- | ------------- |
| id | INTEGER | PRIMARY KEY, AUTOINCREMENT | Internal session ID |
| uuid | VARCHAR(36) | UNIQUE, NOT NULL | Public session UUID |
| instance_id | INTEGER | FK → instances.id, NOT NULL | Instance being synced |
| device_id | INTEGER | FK → devices.id, NOT NULL | Device performing sync |
| status | ENUM | DEFAULT 'pending' | Sync status |
| baseline_revision | INTEGER | DEFAULT 0 | Baseline revision |
| target_revision | INTEGER | DEFAULT 0 | Target revision |
| files_uploaded | INTEGER | DEFAULT 0 | Files uploaded |
| files_downloaded | INTEGER | DEFAULT 0 | Files downloaded |
| files_deleted | INTEGER | DEFAULT 0 | Files deleted |
| bytes_uploaded | BIGINT | DEFAULT 0 | Bytes uploaded |
| bytes_downloaded | BIGINT | DEFAULT 0 | Bytes downloaded |
| error_message | TEXT | NULLABLE | Error if failed |
| started_at | TIMESTAMP | DEFAULT NOW() | Start time |
| completed_at | TIMESTAMP | NULLABLE | Completion time |
| created_at | TIMESTAMP | DEFAULT NOW() | Record creation |

Enum: sync_status

- `pending` - Waiting to start
- `running` - In progress
- `paused` - Paused by user
- `completed` - Successfully finished
- `failed` - Failed with error
- `cancelled` - Cancelled by user

**Indexes:**

- `ix_sync_sessions_instance_id` ON instance_id
- `ix_sync_sessions_device_id` ON device_id
- `ix_sync_sessions_status` ON status
- `ix_sync_sessions_uuid` ON uuid

### playtime_sessions

Cross-device playtime tracking.

| Column | Type | Constraints | Description |
| -------- | ------ | ------------- | ------------- |
| id | INTEGER | PRIMARY KEY, AUTOINCREMENT | Internal session ID |
| uuid | VARCHAR(36) | UNIQUE, NOT NULL | Public session UUID |
| instance_id | INTEGER | FK → instances.id, NOT NULL | Minecraft instance |
| device_id | INTEGER | FK → devices.id, NOT NULL | Device that played |
| start_time | TIMESTAMP | NOT NULL | Session start |
| end_time | TIMESTAMP | NULLABLE | Session end |
| duration_ms | BIGINT | NULLABLE | Duration in milliseconds |
| synced_at | TIMESTAMP | DEFAULT NOW() | Cloud sync time |
| is_active | BOOLEAN | DEFAULT TRUE | For crash recovery |

**Indexes:**

- `ix_playtime_sessions_instance_id` ON instance_id
- `ix_playtime_sessions_device_id` ON device_id
- `ix_playtime_sessions_start_time` ON start_time
- `ix_playtime_sessions_uuid` ON uuid

## Migrations

### 001_initial_schema

Creates all tables, indexes, and enums.

Run with: `alembic upgrade head`

## Relationships

```text
accounts (1) ──< (N) devices
accounts (1) ──< (N) instances
accounts (1) ──< (N) playtime_sessions (via instances)

instances (1) ──< (N) instance_revisions
instances (1) ──< (N) sync_sessions
instances (1) ──< (N) playtime_sessions

devices (1) ──< (N) sync_sessions
devices (1) ──< (N) playtime_sessions
devices (1) ──< (N) instance_revisions (created_by)

blobs (N) ──< (N) instance_revisions (via manifest)
```

## Retention Policies

### Snapshots (instance_revisions)

- Keep first snapshot forever
- Keep last 50 snapshots
- Keep snapshots from last 90 days
- Max total size: 10GB per instance

### Sync Sessions

- Keep completed sessions for 30 days
- Keep failed sessions for 90 days
- Keep cancelled sessions for 7 days

### Playtime Sessions

- Keep local sessions for 365 days
- Keep cloud sessions for 730 days
- Deduplicate by (instance_id, device_id, start_time)

### Blobs

- Reference counted
- Deleted when ref_count = 0
- Background garbage collection daily

## Backup Strategy

### Continuous

- Point-in-time recovery (PITR) enabled
- WAL archiving to S3/MinIO
- Base backup daily

### Logical

- Daily pg_dump of accounts, instances metadata
- Stored in separate MinIO bucket
- Retained for 90 days

## Performance Considerations

### Partitioning (Future)

- `sync_sessions` partitioned by month
- `playtime_sessions` partitioned by month
- `instance_revisions` partitioned by instance_id

### Materialized Views

- `instance_storage_summary` - aggregated storage per instance
- `account_playtime_summary` - aggregated playtime per account
- Refreshed hourly

---

*Document Version: 1.0*
*Schema Version: 1 (migration 001)*
