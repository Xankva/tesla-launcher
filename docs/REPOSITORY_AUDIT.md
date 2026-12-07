# TeslaLauncher Repository Audit

**Date:** 2026-12-05
**Auditor:** TeslaLauncher engineering
**Target repository:** `PrismLauncher-12.0.0` (this repository)
**Prior work discovered:** `/home/rum/Documents/Useless_Project/Tesla_Launcher` (a previous TeslaLauncher fork of the identical Prism Launcher 12.0.0 base, including a FastAPI backend)

---

## 1. Scope

This audit covers:

1. The pristine Prism Launcher 12.0.0 source tree (this repository) — architecture, entry points, build system, tests, CI.
2. The previously developed TeslaLauncher fork and backend found in the workspace, including every Tesla-specific component, integration point, and vanilla bug fix.
3. A gap analysis of the prior work against the TeslaLauncher v1.0.0 requirements.

## 2. Base repository audit (Prism Launcher 12.0.0)

### 2.1 Build system

| Item | Finding |
| --- | --- |
| Build system | CMake ≥ 3.25, C++23, Qt 6.8+ (6.12 installed on this machine), AUTOMOC/AUTORCC/AUTOUIC |
| Package manager | vcpkg manifest (`vcpkg.json`) — **not required on this Linux system**; system Qt/ECM/zlib are used |
| Submodules | `libraries/libnbtplusplus` (git submodule; **was missing**, cloned from upstream during audit), `cmake/vcpkg` |
| Java requirement | `libraries/launcher` builds `NewLaunch.jar` via CMake `UseJava`; needs a JDK (`javac`). A JDK 25 exists at `~/.local/share/PrismLauncher/java/java-runtime-epsilon` and can be supplied via `CMAKE_Java_COMPILER` / `JAVA_HOME` |
| Test framework | `create_test_sourcelist` driver `LauncherTests` in `tests/`, links `Launcher_logic` + Qt Test; ECM required (`/usr/share/ECM` present) |
| Baseline configure | **Failed initially**: missing libnbtplusplus checkout and missing Java compiler. Both addressed (clone + JDK env). |

### 2.2 Architecture (what already works)

- **Entry point:** `launcher/main.cpp` → `Application` (QApplication subclass, `launcher/Application.{h,cpp}`) holding settings, instance list, account list, network stack, theme manager.
- **Instance management:** `InstanceList` (QAbstractListModel over instance folders), `BaseInstance` / `MinecraftInstance` (`minecraft/MinecraftInstance.cpp`), pages per instance under `ui/pages/instance/`.
- **Microsoft / Minecraft authentication:** `minecraft/auth/` — `AuthFlow` task with steps `MSAStep` (device/browser OAuth), `XboxUserStep`, `XboxAuthorizationStep`, `LauncherLoginStep`, `MinecraftProfileStep`, `EntitlementsStep`. Accounts persisted in `accounts.json` via `AccountList`/`AccountData`.
- **Game launch lifecycle:** `Application::launch()` → `LaunchController` (login → `launchInstance()`), `minecraft/launch/*` tasks, `LoggedProcess`, per-instance console window.
- **Networking:** `launcher/net/*` — NetJob/Request pipeline with sinks and validators (`ChecksumValidator` does SHA-256 streaming), `HttpMetaCache`, proxy support. Uses a shared `QNetworkAccessManager` (`Application::network()`).
- **Filesystem utilities:** `FileSystem.{h,cpp}` — `copy`, `move`, `deletePath`, `ensureFilePathExists`, `readlink`, link handling, `FS::PathCombine`.
- **Hashing:** `QCryptographicHash` used ad hoc; `net/ChecksumValidator.h` provides streaming SHA-256 for downloads.
- **Playtime tracking:** `BaseInstance::totalTimePlayed()` (instance-scoped, stored in `instance.cfg`; not cloud-synchronized).
- **System tray:** **None.** Only an include of `<QSystemTrayIcon>` in `InstanceWindow.h` (unused for tray functionality). Close-to-tray does not exist; `Application::on_windowClose()` exits when no windows and no running instances remain.
- **Cloud synchronization:** **None** in the pristine tree.
- **Backend / database / migrations:** **None** in the pristine tree.
- **CI/CD:** `.github/workflows/build.yml` (multi-platform builds), codeql, clang-tidy, release workflows.

### 2.3 Existing automated tests

`tests/` contains 24 unit test files (FileSystem, GZip, Version, INIFile, Library, MojangVersionFormat, etc.) driven by `LauncherTests`. No cloud/sync tests in the pristine tree.

## 3. Prior TeslaLauncher fork audit

A previous engineering pass produced a complete fork at `../Tesla_Launcher` (based on the identical Prism 12.0.0 tree) plus a deployable backend. Its state:

### 3.1 Launcher-side components (all under `launcher/tesla/`, ~5.8 kLOC)

| Component | State | Notes |
| --- | --- | --- |
| `TeslaAuthManager` | Working | Backend session auth (login/refresh/logout), persists session in QSettings, syncs with Minecraft account via `AuthFlow` hook |
| `TeslaAccount`, `TeslaDevice` | Working | Value objects for cloud account/device |
| `TeslaSyncEngine` | Working with gaps | Manifest scan (SHA-256, permissions, hidden files, symlinks), manifest upload/download, three-way `createSyncPlan`, sync execution with progress, validation + repair, snapshot list/restore/delete, per-instance cloud states |
| `TeslaConflictResolver` | Working | Interactive resolution paths |
| `TeslaValidator` | Working | Integrity verification |
| `TeslaPlaytimeSync` | Working | Session submission to backend |
| `TeslaPlatform` | Working | Cross-platform path normalization |
| UI: `TeslaCloudPage`, `TeslaConflictDialog`, `TeslaSyncProgressDialog` | Working | Global settings page + dialogs |
| Integration: `Application`, `MainWindow`, `InstanceList`, `InstanceDelegate`, `AuthFlow`, `LaunchController`, `main.cpp`, resources | Working | See §3.3 |

### 3.2 Backend (`backend/`, ~3 kLOC Python)

- FastAPI app (`main.py`), routers: `api/auth.py`, `api/devices.py`, `api/instances.py`, `api/blobs.py`, `api/sync.py`, `api/playtime.py`
- SQLAlchemy models (`models/models.py`), Alembic migrations (001–003), JWT auth with Argon2id password hashing, content-addressed blob storage (local disk or MinIO/S3)
- Tests: `test_health.py`, `test_auth_flow.py` (run under pytest with venv present)
- Docker Compose environments (dev SQLite + local storage; prod PostgreSQL + MinIO)

### 3.3 Integration points in shared files (26 modified files)

Key integration diffs (verified by full-tree diff against the pristine base):

1. **`Application.{h,cpp}`** — constructs `TeslaAuthManager` + `TeslaSyncEngine`; registers `TeslaCloudApiUrl` setting; registers `TeslaCloudPage` in global settings; `instanceLaunched`/`instanceClosed` signals; pre-launch pull (blocking event loop), post-close push; `shouldExitNow()` extended to wait for pending syncs; branded logo.
2. **`main.cpp`** — `Q_INIT_RESOURCE(teslalauncher)`.
3. **`ui/MainWindow.{h,cpp,ui}`** — toolbar Cloud Sync action + status action, 2 s status timer, connectivity probe (`/auth/me`), auto-sync on startup, per-instance sync/validate, progress handling.
4. **`InstanceList.{h,cpp}`** — `SyncStatusRole`/`SyncStatusSyncedRole` model roles wired to `TeslaSyncEngine::isInstanceSynced`.
5. **`ui/instanceview/InstanceDelegate.cpp`** — draws cloud sync status line under instance names.
6. **`minecraft/auth/AuthFlow.cpp`** — after Minecraft auth succeeds, signs in to Tesla cloud using the Minecraft access token (failures never block launching).
7. **`CMakeLists.txt` (launcher)** — adds all Tesla sources, metadata-resolver sources, resources.

### 3.4 Vanilla bug fixes carried by the prior fork (valuable, preserve)

These fix real launch failures on current Minecraft versions and were validated by the prior pass:

1. **`minecraft/MojangVersionFormat.cpp`** — constructs the client main JAR from `downloads.client` (newer Mojang metadata omits the legacy client URL).
2. **`minecraft/OneSixVersionFormat.cpp`** + new **`minecraft/update/MinecraftClientDownloadStep.{h,cpp}`** — resolves the official Mojang client download URL before `LibrariesTask` when metadata lacks it.
3. **`minecraft/MinecraftClientResolver.{h,cpp}`** + new **`minecraft/metadata/*`** (MetadataProvider, MinecraftMetadataProvider, FabricLoaderMetadataProvider, MetadataResolver) — fallback metadata resolution when the Prism metadata server is unavailable/404; wired into `ComponentUpdateTask` and `Application::metadataResolver()`.
4. **`meta/BaseEntity.{h,cpp}`**, **`meta/Version.{h,cpp}`** — `setLoadStatus` + `setProviderData` support for the above.
5. **`minecraft/VersionFile.cpp`** — applies `mainJar` before other profile processing.
6. **`java/JavaUtils.cpp`** — scans `/usr/bin/java`, Arch `/usr/lib/jvm/default*`, JetBrains JBR bundles, common user locations, Flatpak exports.
7. **`minecraft/launch/AutoInstallJava.{h,cpp}`** — falls through to auto-download when no compatible Java is detected instead of silently using the default.
8. **`LaunchController.cpp`** — offline-name flow when launching without an account (demo-mode replacement).
9. **`ui/dialogs/NewInstanceDialog.cpp`** — always show Flame page.

### 3.5 What the prior attempt lacks (gap analysis vs. v1.0.0 requirements)

| # | Requirement | Prior state | Action needed |
| --- | --- | --- | --- |
| 1 | Close-to-tray + tray menu + background engine | Missing entirely | Implement `TrayManager`, `ApplicationLifecycleManager`, tray menu, close-to-tray |
| 2 | Exit-and-wait with progress + cancellation | Partial (`shouldExitNow` waits for pending sync IDs; no UI, no drain pipeline) | Implement drain pipeline + progress dialog |
| 3 | Continuous background sync (FS watcher + periodic scan) | Missing (sync only on launch/close/manual) | Implement `BackgroundSyncManager` + `InstanceFileMonitor` |
| 4 | Local SQLite sync database (durable queues, crash recovery) | Missing (in-memory only) | Implement `LocalSyncDatabase` (SQLite) |
| 5 | Immutable snapshot chain (snapshot_id, parent, generation, tombstones) | Revisions exist but no parent chain / tombstones / device attribution | Extend backend model + manifest format |
| 6 | Startup mandatory auth + pull gate before library access | Missing (cloud optional; library always available) | Implement startup sync gate |
| 7 | Streaming file I/O for transfers | `readAll()` buffers whole files | Streaming upload/download |
| 8 | Async, non-blocking engine | Synchronous `QEventLoop` calls on UI thread | Move engine to worker; async pipeline |
| 9 | File stability wait before hashing/upload | Missing | Add stabilization checks |
| 10 | Rename detection | Missing (delete+add) | Detect renames via hash match |
| 11 | Conflict versions preserved on disk (keep-both) | Resolver exists; verify all versions kept + recoverable | Verify/extend |
| 12 | Deletion push (`toDeleteRemote`) | Computed but never executed | Execute remote deletions on push |
| 13 | Playtime heartbeats/crash recovery | Basic session submit | Extend with heartbeats + dedup |
| 14 | Quotas / rate limiting / multipart uploads | Partial (size limits only) | Extend backend |
| 15 | Online-only gate / connection-required screen | Missing | Implement in lifecycle manager |
| 16 | Windows-specific validation | Not verifiable here | Document |

## 4. Decision

**Adopt and continue.** The prior fork's Tesla components and backend are functional, tested, and directly reusable; rewriting them would violate "do not replace working components" and waste effort. This repository is the required working repository, so:

1. Port `launcher/tesla/*`, Tesla UI files, `resources/tesla`, backend, docs, and tests into this repository.
2. Apply the 26 shared-file integration diffs (reviewed above, all enumerated).
3. Retain all vanilla bug fixes (§3.4).
4. Continue development from that state, closing the gaps in §3.5 in milestone order.

No code is discarded. The gap list in §3.5 becomes the implementation plan's backlog.

## 5. Environment findings

| Item | Value |
| --- | --- |
| OS | Linux x86_64 |
| Compiler | gcc/g++ (C++23 capable) |
| CMake | 4.5.1 |
| Qt | 6.12.1 (system) |
| ECM | present at `/usr/share/ECM` |
| Python | 3.14.10 (system); prior fork venv (3.14) with pytest/uvicorn available |
| JDK | 25.0.1 at `~/.local/share/PrismLauncher/java/java-runtime-epsilon` |
| Existing runtime data | `~/.local/share/TeslaLauncher/` (prior run data: accounts, instances, NewLaunch.jar) and `~/.local/share/PrismLauncher/` |
| sudo | Not available (no system package installs) |

## 6. Risks

1. **Java jar build** — requires the discovered JDK; without it the launcher builds but cannot construct the game launch jars. Mitigation: pass `CMAKE_Java_COMPILER`/`JAVA_HOME` to CMake; document.
2. **Blocking sync engine on the UI thread** — ported engine uses `QEventLoop`; acceptable short-term, replaced in the background-engine milestone.
3. **Two-instance linking** — `tesla_instance_id` currently defaults to the local folder name; renames need persistent mapping (tracked as a gap; fixed in the identity milestone).
4. **Windows build** — cannot be validated in this environment; documented as a limitation with CI instructions.
