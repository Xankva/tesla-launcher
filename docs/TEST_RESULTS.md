# TeslaLauncher Test Results

**Run date:** 2026-12-05
**Environment:** Linux x86_64, CMake 4.5.1, Qt 6.12.1, GCC 16.2, Python 3.14

## Launcher unit tests (Qt Test, `LauncherTests`)

Command: `QT_QPA_PLATFORM=offscreen ./LauncherTests <test>`

**Latest full run (completion pass): 29/29 suites, 0 failures** — adds
`testRenameDetection` + `testRenameDetectionLocalSide` to TeslaSyncEngine_test
(remote and local renames detected; no spurious transfers).

### Startup crash fix (2026-12-05)

A reproducible `SIGSEGV` a few seconds after startup was traced with gdb to
`TeslaSync::BackgroundSyncManager::onProcessWatchQueue()`: the loop erased an
element from `m_scheduled` and then used the invalidated iterator (`++it` /
`continue`), which crashed as soon as a queued filesystem sync was rejected
(e.g. no cloud account linked). The loop now advances with the iterator
returned by `erase()` and defers re-insertion until after iteration. Verified:

- gdb run: no `SIGSEGV` for 45 s past the previously crashing point.
- Normal run: alive after 20 s (timeout kill, exit 124 — not 139).
- `LauncherTests`: 29/29 suites still pass.

| Suite | Result |
| --- | --- |
| FileSystem_test | PASS |
| GZip_test | PASS |
| GradleSpecifier_test | PASS |
| MojangVersionFormat_test | PASS |
| Library_test | PASS |
| ResourceFolderModel_test | PASS |
| ResourcePackParse_test | PASS |
| TexturePackParse_test | PASS |
| DataPackParse_test | PASS |
| ShaderPackParse_test | PASS |
| WorldSaveParse_test | PASS |
| ParseUtils_test | PASS |
| Task_test | PASS |
| INIFile_test | PASS |
| JavaVersion_test | PASS |
| Packwiz_test | PASS |
| Index_test | PASS |
| Version_test | PASS |
| ModrinthUrl_test | PASS |
| MetaComponentParse_test | PASS |
| CatPack_test | PASS |
| XmlLogs_test | PASS |
| Commandline_test | PASS |
| MinecraftClientResolver_test | PASS (7 checks) — re-enabled this run; fixture `totalSize` added, protected-member access replaced with new public `Library::mojangDownloadInfo()` |
| TeslaSyncEngine_test | PASS (manifest generation, sync plans, conflicts, validation, hashing; rename detection) |
| TeslaAuthManager_test | PASS |
| TeslaSyncIntegration_test | PASS (13 checks; includes local-deletion plan cases) |
| TeslaPlaytimeSync_test | PASS (7 checks) — re-enabled this run; playtime decoupled from `MinecraftInstance`; duplicate-persistence bug fixed |
| TeslaLocalSyncDatabase_test | PASS (12 checks) — new this run |

**Total: 29/29 suites, 0 failures.**

### Sync round-trip verification (2026-12-05, live launcher vs local backend)

Repeated offscreen runs of `./build/teslalauncher` against `uvicorn` on
`127.0.0.1:8000` with a real signed-in account and one cloud instance:

- Revision sequencing: commits now report `committing revision N+1 baseline N`
  and the backend answers 201; no `Revision mismatch` 409s after the fix
  (`revision = max(remote, baseline) + 1`).

- Concurrent syncs (auto-sync + startup-pull + fs-change) coalesce: log shows
  `incremental sync already in flight ... coalescing` and a single commit.

- No-op passes: `no changes ... revision N already up to date`; a launch no
  longer creates a revision when nothing changed.

- Local deletion propagation: a probe file uploaded as revision 10 was
  deleted locally; the next run committed revision 11 (179 files) and did
  **not** re-download the file (was revision 10/180 before the plan fix).

- Rate limiting: a 12 s run logged 6 `/api/v1/auth/me` calls and **0** HTTP 429
  responses (previously a 429 storm marked the account Offline).

- Parallel transfers: a full incremental cycle (373 manifest entries) committed
  in **~23 s** against the hosted backend, versus 10-20 min sequential.

- Token recovery: a stale token from a previous backend is detected (401),
  marked rejected, and re-issued automatically on the next Minecraft auth; a
  follow-up run showed **0** 401 responses.

Notable fixes made while getting the suite green:

- `TeslaPlaytimeSync::saveLocalSessions` persisted a session twice when it was present in both the active and completed maps (duplicate UUIDs on reload). Fixed with a UUID-deduplicated write.
- Playtime persistence silently failed when the data directory did not exist (first run). Directory is now created.

## Backend tests (pytest)

Command: `./venv/bin/python -m pytest tests/ -q`

**Latest full run (sync verification pass): 25/25 pass** — adds the
authenticated per-account bucket test to `test_rate_limit.py` (anonymous 100/60 s
per IP stays; signed-in traffic gets 6000/60 s keyed by JWT subject, so NATed
devices and sync bursts are not merged into one bucket).

| Suite | Result |
| --- | --- |
| test_health.py | PASS |
| test_auth_flow.py | PASS (13 checks: register/login/refresh/me/logout, Microsoft flow) |
| test_sync_chain.py | PASS (6 checks: snapshot chain parent+generation, stale-baseline 409, tombstone roundtrip, malicious path rejection, storage quota, instance storage reporting) |
| test_multi_device_sync.py | PASS (2 e2e checks: two-device full sync lifecycle incl. initial upload/download, incremental pull, deletion propagation, playtime dedup; modify-vs-delete conflict surfacing) |
| test_multipart_upload.py | PASS (multipart complete + resume, corrupt-assembly rejection, account-scoped sessions) |
| test_rate_limit.py | PASS (429 + Retry-After + health exemption + per-client isolation + authenticated per-account bucket) |

**Total: 25/25 pass.**

## Manual smoke tests

- `./teslalauncher --help` — exits 0, help output correct.
- Fresh profile start (`-d` to temp dir): logs show tray initialized with fallback (no tray in offscreen), `tesla_sync.sqlite3` (+WAL/SHM) created, instance discovery runs, no errors.
- Tray icon (real KDE Wayland session, `--minimized`): before the fix Qt logged `QSystemTrayIcon::setVisible: No Icon set` because `QApplication::windowIcon()` was null at tray construction; after the branded-logo fallback the warning is gone and the tray entry is visible.
- Full `LauncherTests` sweep after enabling the Java downloader: 29/29 suites, 0 failures.
- Microsoft identity launch (real Wayland/X11 session, 2026-12-06): `teslalauncher --launch "Fabulously Optimized"` (Fabric, Minecraft 26.3) logged `Setting user: T_RexXxXxXxXx` in the instance's `latest.log`, not `PlayerNNN`. This exercises the new `MojangVersionFormat` translation of `arguments.game` into `minecraftArguments`; `MojangVersionFormat_test` now has 6 passing cases.

### Tray Exit hang + sync status (2026-12-06)

**Symptom (reported):** exiting from the tray left the process running until Ctrl+C; the sync status under the instance name did not update.

**Root cause of the exit hang:** Qt's shutdown waits for the global `QThreadPool`. A cloud sync worker blocked in a network loop (or a nested event loop that keeps dispatching timers after `aboutToQuit`) keeps the process alive after `quit()`/`exit()`. Reproduced in isolation with a minimal Qt program that starts a 20 s pool worker and quits:

| Variant | Process lifetime |
| --- | --- |
| `quit()` only | **20017 ms** (waited for the worker) |
| `quit()` + detached watchdog | **3011 ms** |

**Fixes:**

- `Application`: a detached watchdog thread (`scheduleForcedExit`/`cancelForcedExit`) guarantees termination; tray Exit arms 3 s before `requestExit()`, every other quit path arms 5 s from `aboutToQuit`. The tray path still runs `requestExit()` first, so background sync stops, the local DB is flushed and playtime sessions are ended.
- `TeslaSync::TimeoutNetworkAccessManager` applies a 30 s inactivity timeout to every cloud request (auth manager + all sync workers), so a stalled backend can no longer block a worker forever. Requests that set their own timeout are untouched.

**Verified end-to-end on the real KDE Wayland session** by invoking the tray menu's "Exit TeslaLauncher" item over StatusNotifierItem/dbusmenu: the process exited in **~3.0 s** (watchdog), with `aboutToQuit` logged first. With only the 5 s `aboutToQuit` backstop the same test took ~5.1 s; per the user's report, before any watchdog the process stayed alive until Ctrl+C.

**Sync status:** the instance list now renders `Syncing…` while an incremental sync is in flight (new `SyncStatusSyncingRole`), the engine emits a state change when a sync starts and when it finishes (success or failure), and `Application` schedules a debounced (1.5 s) `refreshInstanceSyncStates()` after each incremental sync so the list converges to the backend's authoritative state. Full `LauncherTests` sweep after these changes: **29/29 suites, 0 failures**. Live visual verification was not possible here without the user's cloud credentials; the model/engine paths are covered by the suite.

**Status glitches follow-up (2026-12-06):**

- Navbar flicker: the 2 s connectivity timer overwrote the progress text set by `onTeslaSyncProgress` (alternating "Syncing x/y files" ↔ "Connected"). `updateTeslaSyncStatus()` now leaves the label alone while `TeslaSyncEngine::isSyncing()` reports an active transfer.
- Stuck "Syncing…": in-flight entries are now token-owned (a finishing sync only clears its own entry; nested event loops can no longer remove someone else's), and an entry older than 30 min stops being displayed as in flight (it stays for coalescing). Together with the 30 s request timeout this bounds the worst case.
- Full `LauncherTests` sweep after the change: **29/29 suites, 0 failures**.

### Sync speed (2026-12-06)

The long instance sync is dominated by network round trips, not local work:
each downloaded file costs 2 requests (presigned URL + storage GET) and each
uploaded file 3 (initiate + PUT + complete). Changes made:

- Transfer concurrency raised from 8 to 16 workers (separate phases for
  downloads and small uploads; multipart stays sequential because it uses the
  local DB).

- Local scans no longer re-hash unchanged files: `modified_at` is persisted in
  the base manifest and a file whose size and mtime match reuses its previous
  SHA-256 (`calculateFileHashCached`). The post-transfer rescan reuses the first
  scan as its cache, so a no-op sync hashes (almost) nothing twice.

- New `testHashCache` covers cache hit, stale size and stale mtime → 29/29
  suites pass.

Not measured end-to-end here (needs the live backend + account): expected gain
is up to 2× on transfer-bound syncs and near-zero re-hash cost for large packs.

## Baseline regression checks

- Full C++ build: 0 errors; warnings unchanged from baseline.
- Existing Prism functionality (instance list, versions metadata, auth flow objects) covered by the 23 pre-existing suites — all still pass.

## Not yet verified

- Windows build/run (no Windows toolchain in this environment).
- Two *live launcher binaries* against a *live server process*: one launcher
  against `uvicorn` is now verified end-to-end (see round-trip section); the
  second simultaneous device is covered by the backend e2e via TestClient and
  remains a scripted manual validation step in the release checklist.

## Identity, session and revision-integrity pass (2026-12-07)

Verified commands and results:

- `cmake --build build --parallel 12` → success (`teslalauncher`, `LauncherTests`).
- `ctest --test-dir build` → **29/29 suites pass** (`TeslaLocalSyncDatabase` now
  includes `testCloudIdentityResolution`).
- `backend/venv/bin/python -m pytest tests/ -q` → **44/44 pass** (25 existing +
  19 new in `test_identity_and_sessions.py`).
- `alembic upgrade head` on a fresh SQLite DB → success.
- `alembic upgrade head` on a 004 SQLite DB seeded with accounts/devices/instances
  → success; existing rows preserved, second account can reuse a Tesla ID,
  same-account duplicates still rejected.
- `nix build .#checks.x86_64-linux.formatting` → passes.

New coverage (`backend/tests/test_identity_and_sessions.py`):

- one Microsoft identity → one cloud account; different identities isolated.
- installation-id reuse returns the same device; two installations with the
  same hostname are distinct; the same installation id under two accounts is
  independent; revoked devices cannot heartbeat; online status follows
  heartbeats.
- refresh-token rotation, replay detection (family revoked), logout revocation,
  unknown-token rejection.
- account-scoped instance IDs (two accounts may both own "26.3", one account
  may not own it twice).
- manifest storage failure returns 502 and publishes no revision.
- idempotent commit retries create no second revision; stale baselines 409;
  committed manifests download with snapshot metadata.
- revision deletion rules (latest refused, child refused without force,
  forced prune keeps the surviving snapshot downloadable); a missing manifest
  object returns 404 instead of 500.
- playtime sync accepts the stable Tesla ID and deduplicates retries; negative
  durations are rejected.
- launcher: `TeslaSync::resolveCloudInstanceId` covers legacy adoption,
  explicit override, rename survival and no-database fallback.
