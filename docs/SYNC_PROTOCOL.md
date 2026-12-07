# TeslaLauncher Synchronization Protocol

## Overview

This document describes the synchronization protocol used by TeslaLauncher to keep Minecraft instances synchronized across multiple devices.

## Core Concepts

### Instance Identity

Each synchronized instance has a stable `TeslaInstanceID` (format: `tsl_<uuid>`) that is independent of:

- Display name
- Local folder name
- Operating system
- Installation path

### Manifest Structure

```json
{
  "instance_id": "tsl_7f4b9e21_82a1_44f3",
  "revision": 42,
  "baseline_revision": 40,
  "created_at": "2026-12-02T12:00:00Z",
  "files": [
    {
      "path": ".minecraft/mods/example-mod.jar",
      "type": "file",
      "size": 5242880,
      "modified_at": 1796200000,
      "checksum": "sha256:abc123...",
      "permissions": "rw-r--r--"
    }
  ],
  "directories": [
    { "path": ".minecraft/saves/world1", "type": "directory" }
  ]
}
```

### File Entry Types

- `file` - Regular file with checksum
- `directory` - Directory (size 0, no checksum)
- `symlink` - Symbolic link (external links rejected)

## Synchronization Flow

### 1. Initial Setup

```text
Device A                          Tesla Cloud
    |                                  |
    |-- Register Instance ----------->|
    |                                  |
    |<-- Instance ID (tsl_...) --------|
    |                                  |
    |-- Upload Manifest ------------->|
    |                                  |
    |<-- Revision 1 ------------------|
    |                                  |
    |-- Upload Blobs (chunked) ------>|
    |                                  |
    |<-- Blob Confirmations ----------|
    |                                  |
    |-- Commit Revision ------------->|
    |                                  |
```

### 2. Incremental Sync

```text
Device A                          Tesla Cloud
    |                                  |
    |-- Get Remote Manifest --------->|
    |<-- Manifest (rev 42) -----------|
    |                                  |
    |-- Compare (local, remote, rev 40)|
    |                                  |
    |-- Create Sync Plan -------------|
    |                                  |
    |-- Upload New/Modified Blobs --->|
    |                                  |
    |<-- Download New/Modified Blobs -|
    |                                  |
    |-- Delete Local Only ------------|
    |                                  |
    |-- Commit Revision 43 ---------->|
    |                                  |
```

### 3. Conflict Detection

Three-way comparison using baseline:

- **Unchanged both sides** → No action
- **Changed one side** → Apply change
- **Changed both sides identically** → Apply once
- **Changed both sides differently** → **Conflict** → User resolution

## Blob Storage

### Content-Addressed Storage

- Files identified by SHA-256 hash
- Deduplication across all instances
- Reference counting for garbage collection

### Upload Process

```text
1. Client calculates file hash
2. POST /api/v1/blobs/upload {hash, size}
3. Server checks if blob exists
4. If new: returns presigned PUT URL
5. Client uploads directly to MinIO
6. POST /api/v1/blobs/upload/complete {hash}
7. Server verifies and registers blob
```

### Download Process

```text
1. Client gets download URL
2. GET /api/v1/blobs/{hash}/download
3. Server returns presigned GET URL
4. Client downloads from MinIO
```

### Chunked Upload (Large Files)

For files > 100MB:

- Split into 100MB chunks
- Upload chunks in parallel (configurable)
- Server reassembles on completion
- Resume from failed chunk

## API Endpoints

### Instance Management

```text
GET    /api/v1/instances              # List instances
POST   /api/v1/instances              # Create instance
GET    /api/v1/instances/{id}         # Get instance
DELETE /api/v1/instances/{id}         # Delete instance
GET    /api/v1/instances/{id}/manifest # Get manifest
POST   /api/v1/instances/{id}/manifest # Upload manifest
GET    /api/v1/instances/{id}/snapshots # List snapshots
POST   /api/v1/instances/{id}/snapshots # Create snapshot
```

### Synchronization

```text
POST   /api/v1/sync/start             # Start sync
GET    /api/v1/sync/{id}              # Get sync status
POST   /api/v1/sync/{id}/resume       # Resume sync
POST   /api/v1/sync/{id}/cancel       # Cancel sync
```

### Blob Endpoints

```text
POST   /api/v1/blobs/upload           # Initiate upload
POST   /api/v1/blobs/upload/complete  # Complete upload
GET    /api/v1/blobs/{hash}           # Get blob info
HEAD   /api/v1/blobs/{hash}           # Check existence
GET    /api/v1/blobs/{hash}/download  # Get download URL
```

### Playtime

```text
POST   /api/v1/playtime/sessions      # Submit session
GET    /api/v1/playtime               # Get aggregated
GET    /api/v1/playtime/instances/{id} # Instance playtime
```

## Error Handling

### Retry Logic

- Exponential backoff: 1s, 2s, 4s, 8s, 16s, 32s (max)
- Max retries: 3
- Retry on: 5xx, 429, network errors

### Rate Limiting

- 100 requests/minute general
- 10 requests/minute auth endpoints
- 429 response with Retry-After header

## Security

### Transport

- TLS 1.3 required
- Certificate pinning for production

### Authentication

- Short-lived access tokens (30 min)
- Rotating refresh tokens (30 days)
- Argon2id password hashing

### Data Integrity

- SHA-256 for all file transfers
- Manifest checksum verification
- Signed snapshots

## Versioning

### Protocol Version

Current: `v1`
Header: `X-Tesla-Sync-Version: 1`

### Manifest Version

```json
{
  "protocol_version": 1,
  "manifest_version": 1,
  ...
}
```

## Future Extensions

### End-to-End Encryption

- Per-instance encryption keys
- Device pairing for key exchange
- Recovery key for account recovery

### Real-time Sync

- WebSocket notifications
- Operational transforms for config files
- Live collaboration on instances

### Differential Sync

- Rsync-style delta compression
- Binary diff for large files
- Reduced bandwidth for small changes

---

*Document Version: 1.0*
*Protocol Version: 1*
