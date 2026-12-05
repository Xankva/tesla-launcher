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
|---|---|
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
|---|---|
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

## Baseline regression checks

- Full C++ build: 0 errors; warnings unchanged from baseline.
- Existing Prism functionality (instance list, versions metadata, auth flow objects) covered by the 23 pre-existing suites — all still pass.

## Not yet verified

- Windows build/run (no Windows toolchain in this environment).
- Two *live launcher binaries* against a *live server process*: one launcher
  against `uvicorn` is now verified end-to-end (see round-trip section); the
  second simultaneous device is covered by the backend e2e via TestClient and
  remains a scripted manual validation step in the release checklist.
