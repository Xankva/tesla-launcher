# TeslaLauncher Architecture

## 1. Overview

TeslaLauncher = Prism Launcher 12.0.0 (Qt6/C++23 desktop launcher) + a cloud synchronization subsystem (desktop) + a standalone FastAPI backend + S3-compatible object storage. The desktop client never touches the database or object storage credentials directly; all cloud operations go through authenticated REST APIs (presigned object URLs excepted, scoped per blob).

```text
┌──────────────────────────────┐         HTTPS REST (JWT)        ┌─────────────────────────────┐
│ TeslaLauncher desktop        │ ──────────────────────────────► │ TeslaLauncher backend       │
│  Qt6 / C++23                 │                                 │  FastAPI + SQLAlchemy       │
│  ├─ Prism launcher core      │ ◄────────────────────────────── │  ├─ auth / devices          │
│  ├─ tesla/ cloud subsystem   │        presigned S3 URLs        │  ├─ instances / snapshots   │
│  │   ├─ TeslaAuthManager     │ ──────────────────────────────► │  ├─ conflicts / playtime    │
│  │   ├─ TeslaSyncEngine      │                                 │  ├─ rate limiting / quotas  │
│  │   ├─ TeslaConflictResolver│                                 │  └─ Alembic migrations      │
│  │   ├─ BackgroundSyncManager│                                 └──────────────┬──────────────┘
│  │   ├─ TrayManager          │                                                │
│  │   ├─ PlaytimeManager      │                                ┌───────────────▼──────────────┐
│  │   └─ LocalSyncDatabase    │                                │ Object storage (MinIO / S3)  │
│  └─ Instance dirs (sync set) │                                │ content-addressed blobs      │
└──────────────────────────────┘                                └──────────────────────────────┘
```

## 2. Desktop subsystems

All cloud subsystems live under `launcher/tesla/` (logic) and `launcher/ui/` (presentation). They are logically separated from Prism core and communicate through Qt signals/slots plus the `Application` service locator.

| Subsystem | Responsibility |
| --- | --- |
| `TeslaAuthManager` | Cloud session lifecycle: sign in with the Minecraft account (Microsoft), token refresh, logout, per-device session persistence. |
| `TeslaSyncEngine` | Manifest scan/generation, sync plan (three-way), transfer execution (streaming), validation/repair, snapshot commits with optimistic concurrency, per-instance cloud state. |
| `TeslaConflictResolver` | Three-way conflict materialization: preserve local/remote/base versions, interactive resolution, `keep-both` copies, snapshots, retention. |
| `TeslaValidator` | Instance integrity verification against a manifest (missing/modified/extra/corrupted). |
| `TeslaPlaytimeSync` | Playtime session tracking (start/end/crash recovery), dedup, aggregation, submission. |
| `TeslaPlatform` | Platform-specific path/permission normalization (Windows vs Linux). |
| `BackgroundSyncManager` | Continuous background engine: filesystem watchers (debounced), periodic full rescans, sync queue with deferral for running Minecraft instances, retry/backoff. Independent of any window. |
| `TrayManager` | `QSystemTrayIcon`: tray menu (status / Sync now / Open / Settings / Exit), notifications, graceful fallback when no tray exists. |
| `LocalSyncDatabase` | SQLite (WAL) persistence: instance identity mapping, base snapshot refs, pending transfer queue, conflict records, playtime events, meta. Crash-recovery source of truth. |
| `ExitWaitDialog` | Exit-and-wait progress (pending counts, bytes, cancel). |

### Threading model

- **UI thread:** all Qt widgets, tray, windows. Transfer steps use nested event loops (UI stays responsive; queued progress signals update widgets).
- **Watchers:** `QFileSystemWatcher` signals are debounced (1.5 s) and only enqueue sync work.
- **Database:** SQLite with WAL + `synchronous=FULL`; a dedicated connection guarded by a mutex; checkpointed on graceful shutdown.
- Known limitation: the transfer engine runs its network steps on the UI thread via nested loops rather than dedicated worker threads (see KNOWN_ISSUES.md).

## 3. Data model

### 3.1 Identity

| Identifier | Meaning | Persistence |
| --- | --- | --- |
| `account_id` | Cloud account UUID (backend-issued) | Backend DB; derived from the Microsoft/Minecraft identity |
| `device_id` | Per-installation UUID | `LocalSyncDatabase` + backend `devices` |
| `instance_id` | Stable cloud key (Tesla ID) + backend UUID | Backend DB; client mapping row in `LocalSyncDatabase` |
| `snapshot_id` | Immutable snapshot UUID (v2) | Backend `instance_revisions.snapshot_uuid` |
| `session_id` | One play session UUID | `LocalSyncDatabase` + backend |
| `upload_id` | Multipart/transaction upload handle | Backend (transient) |
| `conflict_id` | Conflict record UUID | `LocalSyncDatabase` conflict table |

Local instance folder names are **not** identities: the backend issues cloud identity and the client persists a mapping (rename-safe; duplicates allowed).

### 3.2 Manifest format (v2)

```json
{
  "instance_id": "fabric",
  "revision": 12,
  "baseline_revision": 11,
  "parent_revision": 11,
  "generation": 12,
  "created_at": "2026-12-05T00:00:00Z",
  "files": [
    {"path": "mods/example.jar", "type": "file", "size": 1250000,
     "sha256": "…", "permissions": "rw-r--r--", "modified_at": "…"},
    {"path": "config", "type": "directory"}
  ],
  "deletions": [
    {"path": "options.txt", "previous_checksum": "…"}
  ]
}
```

- Paths are normalized (`/` separators, no `..`, relative to the instance root); the backend **rejects** traversal, absolute and backslash paths (HTTP 422).
- Entries are sorted by path; empty directories are explicit entries.
- Snapshots are immutable; a commit records `parent_revision` and a monotonic `generation`. Rollback creates a NEW revision; history is never rewritten.
- Tombstones (`deletions`) record deletions so other devices can apply them.

### 3.3 Sync algorithm (three-way)

For every path, compare **base** (last synchronized snapshot), **local** (current scan), **remote** (latest cloud snapshot):

| Base | Local | Remote | Result |
| --- | --- | --- | --- |
| X | = X | = X | nothing |
| X | changed | = X | push |
| X | = X | changed | pull |
| X | changed | same change | nothing |
| X | changed | different change | conflict (all versions preserved) |
| X | deleted | = X | push tombstone (commit without the path) |
| X | = X | deleted | pull deletion |
| X | deleted | modified | conflict (delete-vs-modify) |
| X | modified | deleted | conflict (modify-vs-delete) |
| absent | new | absent | push |
| absent | absent | new | pull |
| absent | new | different new | conflict |

Conflicts never overwrite silently: the local file stays untouched, the remote version remains in snapshot history, and a conflict record is durable in `LocalSyncDatabase`.

### 3.4 Transfer pipeline

1. **Scan** (full, recursive, stability-aware) → local manifest.
2. **Plan** against base + remote.
3. **Upload missing blobs**: initiate (backend returns presigned URL or "already present") → **streaming PUT from disk** (`QIODevice`) → complete (backend verifies SHA-256 server-side, streaming).
4. **Commit snapshot**: `POST /instances/{uuid}/manifest` (v2) — backend verifies every precondition, enforces **optimistic concurrency** (409 on stale baseline), persists the manifest blob under the server-canonical hash, stores the immutable snapshot.
5. **Update local base** only after a confirmed commit (manifest cached in `LocalSyncDatabase`).
6. **Pull**: fetch remote manifest → plan → stream-download missing blobs to temp files with incremental SHA-256 → apply atomically (rename) → record new base.

## 4. Backend

- **FastAPI** app, `/api/v1/*` routers: `auth`, `devices`, `instances`, `blobs`, `sync`, `playtime`, `health`.
- **SQLAlchemy 2.x** models; **Alembic** migrations 001–004 (SQLite dev / PostgreSQL prod).
- **Storage adapter**: `LocalStorage` (dev) and `S3Storage` (MinIO prod) behind one interface; object keys are content hashes (`blobs/<h2>/<hash>`).
- **Security**: JWT access tokens (30 min) + rotating refresh tokens; Argon2id password hashing for the optional email path; Microsoft/Minecraft-token login (verified server-side against Mojang) as the only sync-capable account type; per-account authorization on every route; presigned upload/download URLs; upload size and per-account storage quota limits (413).
- **Optimistic concurrency**: snapshot commit requires the baseline revision the client planned against; stale → HTTP 409 → client re-plans.
- **Rate limiting**: sliding-window middleware per client IP (`RATE_LIMIT_REQUESTS`/`RATE_LIMIT_WINDOW`), 429 + Retry-After, health/docs exempt.
- **Idempotency**: playtime sessions deduped per (instance, device, start_time); duplicate submissions update instead of double-counting.

## 5. Application lifecycle

```text
start → init local state → connect check
      → (offline?) library still visible, sync marked waiting; retries automatic
      → authenticate (Microsoft) → register device → startup pull per instance
      → tray up, background engine running

window close → hide to tray (when CloseToTray enabled and tray available)
Minecraft running → monitor running state; defer modified saves; sync unrelated changes
Minecraft exit → priority rescan → push stable files → commit snapshot → playtime finish
Exit (tray) → stop accepting new work → drain: finish active uploads/commits,
              end playtime sessions → flush DB → close → quit
              (connection lost mid-drain → queue retained in SQLite, retry next start)
```

## 6. Directory map (this repository)

```text
launcher/tesla/          cloud subsystem (logic)
launcher/ui/pages/global/TeslaCloudPage.*    Cloud settings page
launcher/ui/dialogs/Tesla*Dialog.*           conflict + sync progress dialogs
launcher/ui/dialogs/ExitWaitDialog.*         exit-and-wait dialog
backend/                 FastAPI backend (app code, alembic 001-004, tests)
docs/                    architecture, protocols, deployment, status docs
tests/                   launcher unit tests (Qt Test) incl. Tesla* + LocalSyncDatabase tests
backend/tests/           backend API tests incl. multi-device sync lifecycle
```
