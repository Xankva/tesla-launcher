# TeslaLauncher Manifest Specification (protocol v2)

## Overview

A manifest describes the complete logical state of one Minecraft instance directory at one snapshot. Manifests are immutable once committed; every synchronization commit creates a new manifest that references its parent.

## Schema

```json
{
  "instance_id": "<tesla_instance_id>",
  "revision": 12,
  "baseline_revision": 11,
  "snapshot_id": "<uuid, optional in requests; assigned server-side>",
  "parent_revision": 11,
  "generation": 12,
  "created_at": "2026-12-05T00:00:00Z",
  "files": [ ... ],
  "deletions": [ ... ]
}
```

| Field | Req | Meaning |
| --- | --- | --- |
| `instance_id` | yes | Stable Tesla instance key (the client's identity for the instance) |
| `revision` | yes | Monotonic per-instance revision number; must equal `latest_revision + 1` at commit time, else HTTP 409 |
| `baseline_revision` | yes | The revision this state was planned against; must equal the current latest at commit time (optimistic concurrency) |
| `snapshot_id` | no | Client-generated UUID; server assigns one when absent |
| `parent_revision` | no | Parent in the snapshot chain; defaults to `baseline_revision` |
| `generation` | no | Chain depth; server derives from latest when absent |
| `created_at` | yes | UTC ISO-8601 creation timestamp |
| `files` | yes | Complete directory tree (see File entries) |
| `deletions` | no | Tombstones for paths removed since the parent snapshot |

## File entries

```json
{
  "path": "mods/example.jar",
  "type": "file",            // "file" | "directory" | "symlink"
  "size": 1250000,
  "modified_at": "2026-12-04T10:00:00Z",
  "checksum": "<sha256 hex>",  // files only
  "permissions": "rw-r--r--",  // files only, 9-char mode string
  "is_hidden": false
}
```

Rules:

- `path` is relative to the instance root, `/`-separated, with no empty, `.` or `..` segments and no backslashes or drive letters. Violations are rejected (client-side guard + HTTP 422).
- Entries are sorted by `path`.
- **Directories are explicit entries** — empty directories synchronize.
- **The complete instance directory is the boundary** — mods, config, resourcepacks, shaderpacks, saves, screenshots, logs, crash-reports, `options.txt`, `servers.dat`, `instance.cfg`, custom files, hidden files. No folder whitelist.
- Symlinks are recorded; links escaping the instance root are marked `EXTERNAL_SYMLINK` and never followed.

## Deletion (tombstone) entries

```json
{
  "path": "options.txt",
  "previous_checksum": "<sha256 of the deleted content>",
  "deleted_at": "2026-12-05T00:00:00Z"
}
```

A commit that removes a path includes the tombstone and omits the path from `files`. Other devices see the path disappear from the latest manifest and apply the deletion locally (when their local copy matches the parent).

## Snapshots

- Snapshots are immutable. A commit never modifies an existing revision row or blob.
- Each revision stores `snapshot_uuid`, `parent_revision`, `generation` and the SHA-256 of the canonical manifest JSON (`manifest_hash`).
- Rollback = commit a NEW revision whose content matches an older snapshot. History is never rewritten.
- The backend persists the manifest JSON itself as a content-addressed blob under the server-canonical hash **before** publishing the revision. If storage fails, the request returns HTTP 502 and no revision row / `latest_revision` update is committed, so a committed revision is always downloadable. Re-sending an identical commit is idempotent.

## Wire protocol

| Operation | Endpoint |
| --- | --- |
| Commit a snapshot | `POST /api/v1/instances/{uuid}/manifest` (v2; also `/by-tesla-id/{id}/manifest` for lookup) |
| Fetch latest manifest | `GET /api/v1/instances/{uuid}/manifest` or `/by-tesla-id/{id}/manifest` |
| Fetch a specific revision | `GET /api/v1/instances/{uuid}/manifest?revision=N` |
| Upload a content blob | `POST /api/v1/blobs/upload/initiate` → presigned PUT → `POST /api/v1/blobs/upload/complete` |
| Download a content blob | `GET /api/v1/blobs/{hash}/download` → presigned GET |
| Snapshot history | `GET /api/v1/instances/{uuid}/revisions` |

Preconditions enforced server-side: revision number matches next, baseline matches latest (else 409 `stale_baseline`), referenced blobs verified on complete, per-file size and per-account quota limits (413).
