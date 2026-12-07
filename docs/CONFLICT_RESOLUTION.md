# TeslaLauncher Conflict Resolution

## When conflicts occur

A conflict exists when, for the same path, **base** (the last synchronized snapshot), **local** (this device) and **remote** (the latest cloud snapshot) all differ — or when one side deleted the path while the other modified it:

| Base | Local | Remote | Outcome |
| --- | --- | --- | --- |
| X | changed | different change | conflict |
| X | deleted | modified | conflict (delete-vs-modify) |
| X | modified | deleted | conflict (modify-vs-delete) |
| X | changed | same change | no conflict (identical edits converge) |

Hashes and snapshot ancestry decide; timestamps are never used to pick a winner.

## Mandatory guarantees

1. **No silent overwrite.** A conflicting file is never replaced automatically.
2. **All versions preserved.**
   - The local version stays on disk untouched.
   - The remote version remains downloadable from the cloud snapshot that introduced it (snapshots are immutable).
   - The base version remains available from its snapshot.
3. **Conflicts stay visible.** Conflict records are durable in the local sync database (`conflict_record` table) and survive restarts; the remote version remains in snapshot history until explicitly cleaned by retention policy.
4. **Resolution is explicit.**

## Detection (client)

`TeslaSyncEngine::createSyncPlan(local, remote, baselineRevision)` performs the three-way comparison and fills `plan.conflicts`. `TeslaConflictResolver::detectConflicts()` produces `ConflictInfo` records carrying the local/remote/base `FileEntry` metadata (size, checksum, modification time).

Concurrent-commit protection adds a second layer: if another device committed while this device was transferring, the commit is rejected with HTTP 409 (`stale_baseline`) and the engine re-plans against the new snapshot — the conflicting change is re-evaluated through the three-way merge instead of landing blindly.

## Resolution options

| Option | Effect |
| --- | --- |
| Keep local | Local file stays; commit it as the new snapshot state |
| Keep remote | Download the remote version over the local file |
| Keep both | Local kept under its name; remote saved as `<name>.<device-or-cloud>.conflict` (both recorded in the conflict record paths) |
| Manual merge | For text files, `TeslaConflictResolver::threeWayMerge` produces a merged file with conflict markers; result becomes the new local state |

`TeslaConflictDialog` presents the versions (size, modified time, checksum, mergeability) and applies the chosen strategy.

After resolution, the engine commits a new snapshot; resolution therefore produces history, and all original versions remain recoverable from their snapshots and the preserved copies recorded in the conflict record (`local_copy_path`, `remote_copy_path`, `base_copy_path`).

## Deletion/renames

- Delete-vs-modify conflicts surface as HTTP 409 on the stale push (the deletion is already committed) — the modify side re-plans and detects the disagreement, preserving the modified file locally and the deletion in history.
- Renames currently appear as delete+add pairs (no content loss; the blob is already cloud-stored). True rename detection is tracked as known issue #3.

## Rollback

Snapshot restore creates a NEW commit with the content of the chosen snapshot (`parent_revision` set to the current latest); it never rewrites history. `TeslaConflictResolver::restoreSnapshot` and the revisions API (`GET /instances/{uuid}/revisions`) drive this.
