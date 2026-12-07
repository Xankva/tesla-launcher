# TeslaLauncher API Specification

Base path: `/api/v1` — JWT bearer auth (`Authorization: Bearer <token>`) unless noted. Interactive docs: `/docs` (Swagger), `/redoc`, machine-readable `/openapi.json`.

Conventions:

- All responses are JSON; errors use FastAPI `{"detail": ...}` (string or structured object).
- Protected routes are account-scoped: an account only ever sees its own devices, instances, blobs references, conflicts and playtime.
- Pagination: `?limit=` (1–100, default 50) + `?offset=`.
- Rate limiting: sliding window per client IP (`RATE_LIMIT_REQUESTS` per `RATE_LIMIT_WINDOW` seconds); exceeded → `429` + `Retry-After`. `/health`, `/`, `/docs`, `/redoc`, `/openapi.json` are exempt.
- Optimistic concurrency on snapshot commits: stale `baseline_revision` → `409 {"error": "stale_baseline", "expected_baseline": N}`.

## Health

| Method | Path | Notes |
| --- | --- | --- |
| GET | `/health` (root, no prefix) | liveness; unauthenticated |

## Authentication

| Method | Path | Body | Notes |
| --- | --- | --- | --- |
| POST | `/auth/register` | `{email, password, name}` | optional email-password accounts; cannot use sync |
| POST | `/auth/login` | `{email, password}` | → `{access_token, refresh_token, ...}` |
| POST | `/auth/microsoft` | `{provider: "microsoft", token}` | token = Minecraft access token; verified server-side with Mojang; sync-capable account |
| POST | `/auth/refresh` | `{refresh_token}` | rotates tokens |
| POST | `/auth/logout` | `{refresh_token}` | revokes |
| GET | `/auth/me` | — | current account profile |

## Devices

| Method | Path | Notes |
| --- | --- | --- |
| POST | `/devices/register` | `{name, platform, launcher_version}`; idempotent per (account, name, platform) |
| GET | `/devices` | list this account's devices |
| PATCH | `/devices/{uuid}` | rename (`{name}`) |
| DELETE | `/devices/{uuid}` | revoke |

## Instances

| Method | Path | Notes |
| --- | --- | --- |
| POST | `/instances/` | `{tesla_instance_id, name, icon_key?}`; 409 if the Tesla ID already exists for the account |
| GET | `/instances/` | list; each item: `uuid, tesla_instance_id, name, latest_revision, storage_bytes, synced, last_synced_at` |
| GET | `/instances/{uuid}` | one instance |
| GET | `/instances/by-tesla-id/{tesla_id}` | resolve by stable Tesla ID |
| PATCH | `/instances/{uuid}` | rename / icon |
| DELETE | `/instances/{uuid}` | soft delete |

## Manifests & snapshots (sync protocol v2)

| Method | Path | Notes |
| --- | --- | --- |
| POST | `/instances/{uuid}/manifest` | commit a snapshot; body = manifest v2 (`files`, `deletions`, `baseline_revision`, optional `snapshot_id/parent_revision/generation`); enforces revision sequence + stale-baseline 409; persists the manifest blob; → full v2 response |
| GET | `/instances/{uuid}/manifest?revision=N` | fetch latest (or specific) manifest, reconstructed from the stored manifest blob |
| GET | `/instances/by-tesla-id/{tesla_id}/manifest` | same, addressed by Tesla ID (what the launcher uses) |
| GET | `/instances/{uuid}/revisions` | snapshot history (revision, snapshot_uuid, parent_revision, generation, file_count, total_bytes, device, created_at) |
| POST | `/instances/{uuid}/revisions` | metadata-only revision (legacy path) |
| POST | `/sync/start` | `{instance_uuid, baseline_revision, target_revision, device_uuid}` → sync session |
| GET | `/sync/{sync_uuid}` | session status |
| GET | `/sync/?instance_uuid=&status_filter=` | list sessions |
| POST | `/sync/{sync_uuid}/pause` / `resume` / `cancel` | session lifecycle |

Manifest paths are validated: absolute paths, backslashes, `..`, empty/`.` segments and drive letters → `422`.

## Blobs (content-addressed storage)

| Method | Path | Notes |
| --- | --- | --- |
| POST | `/blobs/upload/initiate` | `{hash, size}` → `{upload_url}` (presigned; empty when the blob already exists) |
| PUT | *(upload_url)* | stream raw bytes (local backend: authenticated app route; MinIO: presigned S3 URL) |
| POST | `/blobs/upload/complete` | `{hash}` — server verifies SHA-256 (streaming) and registers; 400 on mismatch |
| HEAD/GET | `/blobs/{hash}` | existence check (404 with `{exists:false}` when missing) |
| GET | `/blobs/{hash}/download` | → `{download_url}` (presigned / direct) |
| DELETE | `/blobs/{hash}` | storage maintenance |

### Multipart / resumable sessions (files ≥ 256 MiB)

| Method | Path | Notes |
| --- | --- | --- |
| POST | `/blobs/upload/multipart/initiate` | `{hash, size, part_size?}` → `{upload_id, part_size, part_count, parts_done, parts:[{part,url}]}`; quota + size limits enforced here |
| GET | `/blobs/upload/multipart/{upload_id}` | resume info: `{parts_done, part_size, part_count}` — state lives on the server filesystem, survives restarts |
| PUT | *(part url)* | one part streamed (local: authenticated app route; MinIO: presigned PUT to a part object) |
| POST | `/blobs/upload/multipart/{upload_id}/complete` | `{hash}` — assembles all parts with streaming SHA-256 verification, registers the blob, cleans parts; 400 `parts_missing` until every part arrived; 400 on hash mismatch (nothing registered) |

Sessions are account-scoped: only the creating account can query, upload parts to, or complete a session (404 otherwise).

Limits: per-file `MAX_FILE_SIZE` (413), per-account `STORAGE_QUOTA_BYTES` (413 with structured `storage_quota_exceeded` detail).

## Conflicts

| Method | Path | Notes |
| --- | --- | --- |
| GET | `/instances/{uuid}/conflicts` | conflict records for an instance |
| GET | `/conflicts/{id}` | one record |
| GET | `/conflicts/{id}/versions` | local/remote/base version metadata + preserved copy locations |
| POST | `/conflicts/{id}/resolve` | `{resolution: keep_local \| keep_remote \| keep_both \| manual_merge}`; resolution produces a new snapshot |

## Playtime

| Method | Path | Notes |
| --- | --- | --- |
| POST | `/playtime/sessions` | `{session_uuid, instance_uuid, device_uuid, start_time, end_time?, duration_ms}`; idempotent per (instance, device, start_time) — retries never double-count |
| PATCH | `/playtime/sessions/{uuid}?end_time=&duration_ms=` | finish a session |
| POST | `/playtime/sessions/{uuid}/finish` | alias |
| GET | `/playtime/instances/{uuid}` | aggregated playtime (local/cloud/total, device breakdown, session count) |
| GET | `/playtime/history?instance_uuid=` | session history |
| GET | `/playtime/sync/{instance_uuid}` | cross-device sync view |

## Status codes

| Code | Meaning |
| --- | --- |
| 401 | missing/invalid/expired token |
| 403 | authenticated but not a Microsoft account (sync requires it), or not the resource owner |
| 404 | resource not found (or not owned) |
| 409 | revision sequence mismatch / stale baseline |
| 413 | file size or storage quota exceeded |
| 422 | validation error (incl. malicious manifest paths) |
| 429 | rate limited (with `Retry-After`) |
