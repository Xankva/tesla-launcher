# TeslaLauncher Recovery & Crash Safety

## Design principle

Every durable state change lives in **SQLite** (`LocalSyncDatabase`, WAL journal, `synchronous=FULL`), written inside transactions. The engine must be able to die at any point — power loss included — and recover on the next start without data loss or corrupted copies.

## What is durable

| State | Where | Recovered by |
| --- | --- | --- |
| Instance identity mapping (local ⇄ cloud) | `instance_mapping` | looked up before every sync |
| Base snapshot reference (last confirmed commit) | `base_snapshot` | three-way merge baseline |
| Serialized base manifest | `meta` key `base_manifest_<cloudInstanceId>` | three-way merge baseline |
| Pending upload/download queue | `pending_transfer` | startup reconciliation + retry timer |
| Conflict records | `conflict_record` | Cloud page / resolver |
| Playtime sessions (active/finished/submitted) | `playtime_event` + playtime JSON file | submission dedup |
| Cloud snapshots | backend PostgreSQL/SQLite + object storage | immutable, always queryable |

## Transfer atomicity

- **Downloads:** streamed to `<target>.tsl_sync.tmp`; SHA-256 verified incrementally; only then atomically renamed into place. A crash mid-download leaves a temp file (cleaned up on next sync) and never corrupts an existing file.
- **Uploads:** streamed from disk; a blob only becomes visible after `complete` (server verifies SHA-256 streaming). An interrupted upload leaves no partial blob registered.
- **Snapshot commits:** a single HTTP call; the backend applies it in one transaction (revision row + instance pointer + manifest blob). A client crash before/after the call leaves the state either "not committed" (queue retained) or "committed" (base reference updated).

## Startup reconciliation

On launch:

1. `LocalSyncDatabase` opens; WAL auto-recovers any committed-but-uncheckpointed transactions.
2. Startup pull runs `syncInstanceIncremental` for every instance: fetch remote manifest, load the durable baseline, scan locally, three-way plan, apply safe changes, upload changes, commit a new snapshot, record the new base.
3. Interrupted transfer rows (`pending_transfer`) are re-driven by the background engine's retry timer.
4. Active playtime sessions from a previous run are marked crashed (with computed duration) and submitted once (dedup by session identity).

## Server-side guarantees

- Snapshots are immutable and parent-chained; a crash cannot corrupt history.
- Optimistic concurrency rejects stale commits (409) rather than applying them.
- Manifest blobs are persisted by the server under the canonical hash before the commit response, so a committed snapshot is always downloadable.

## Failure matrix

| Failure | Outcome | Recovery |
| --- | --- | --- |
| Crash during scan | No state change (scan is read-only) | Next scan re-runs |
| Crash during download | Temp file orphaned | Removed/overwritten next sync |
| Crash during upload | Blob not registered; queue row remains | Retry next sync |
| Crash after upload, before commit | Blob registered; no snapshot | Commit retried (idempotent by content hash) |
| Crash after commit, before base update | Snapshot committed; local base stale | Next sync sees equal content → no-op; base updated |
| Connection loss during drain | Queue retained in SQLite; user notified | Retry next start |
| Power loss | WAL journal replay | Automatic on next open |
| Backend unavailable | Sync marked failed; library still usable | Retry/backoff; conflicts resolved when reachable |
