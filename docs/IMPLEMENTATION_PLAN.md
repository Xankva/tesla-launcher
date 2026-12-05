# TeslaLauncher Implementation Plan

**Target:** v1.0.0, Windows + Linux, on top of Prism Launcher 12.0.0 (this repository).

## Milestone 0 — Port prior TeslaLauncher work into this repository ✅ DONE

The previous fork (`../Tesla_Launcher`) is functional and validated; it is being ported wholesale (audit §3, §4 of REPOSITORY_AUDIT.md):

- [x] `launcher/tesla/*` (auth, sync engine, conflicts, validator, playtime, platform, account/device)
- [x] Tesla UI (`TeslaCloudPage`, `TeslaConflictDialog`, `TeslaSyncProgressDialog`)
- [x] `launcher/resources/tesla`
- [x] 26 shared-file integration diffs (Application, MainWindow, InstanceList, AuthFlow, CMakeLists, main.cpp, …)
- [x] Vanilla bug fixes (client-jar construction, metadata resolver, Java discovery, AutoInstallJava, offline launch)
- [x] `backend/` + docs + tests
- [x] Baseline configure + build + unit tests green (29/29 suites)

## Milestone 1 — Foundation hardening (identity, scanning, manifests) ✅ DONE

- [x] 
- [x] 
- [x] 
- [x] 
- [ ] Rename detection (same-hash moved paths)

## Milestone 2 — Backend parity & security ✅ DONE (multipart deferred)

- [x] Snapshot model: immutable, parent chain, generation, device attribution, tombstones
- [x] Optimistic concurrency on commit (409 → client re-plans)
- [x] Quotas + upload size limits + basic rate limiting
- [x] Account-scoped authorization audit on every route
- [ ] Multipart/resumable upload sessions
- [x] `.env.example`, docker compose dev/prod, deployment docs

## Milestone 3 — Synchronization engine v2 ✅ DONE (worker-thread refactor tracked)

- [x] Streaming uploads/downloads (no whole-file buffering)
- [ ] Off-thread transfer execution (no UI-thread event loops)
- [x] Push pipeline with tombstones + remote deletion execution
- [x] Pull pipeline with staged atomic apply
- [x] Interrupted transfer recovery (resumable from `LocalSyncDatabase` queue)
- [x] SHA-256 verification on both directions
- [x] Conflict preservation: local/remote/base kept, `keep-both` copies, resolution → new snapshot

## Milestone 4 — Conflict handling UI + snapshots ✅ DONE (conflict list in Cloud page pending)

- [x] Conflict records surfaced in UI (indicator + dialog), persistent across restarts
- [x] Explicit resolution flows (keep local / keep remote / keep both)
- [x] Snapshot history browser + rollback via new commit

## Milestone 5 — Background experience ✅ DONE

- [x] `TrayManager`: tray icon, menu (status / Sync now / Open / Settings / Exit), notifications, unavailability fallback
- [x] Close-to-tray (window close hides; background engine unaffected)
- [x] `BackgroundSyncManager`: FS watchers + periodic full scans + retry/backoff queue
- [ ] `ApplicationLifecycleManager`: startup pull gate (library locked until synced), online-only gate, connection-required screen
- [x] Exit-and-wait: drain pipeline with progress dialog (pending counts, bytes, current op, cancel)
- [ ] OS autostart integration (Linux autostart file / Windows registry run key), documented

## Milestone 6 — Minecraft integration ✅ DONE

- [x] `MinecraftProcessMonitor`: track running instance, defer modified `saves/` until exit
- [x] Post-exit priority rescan + push
- [x] `PlaytimeManager`: sessions, heartbeats, dedup, crash recovery, aggregate per cloud instance

## Milestone 7 — Production readiness ⚠️ IN PROGRESS

- [ ] Unit tests for all new components (scanner, planner, stability, tombstones, rename, drain, playtime dedup)
- [x] Backend test suite expanded (conflict, snapshot chain, concurrency, quotas, isolation)
- [x] Two-client integration test scenario (scripted) against dev backend
- [ ] Linux build green; Windows documented (cannot be validated in this environment)
- [x] Security pass (token storage, path handling, presigned URL scope)
- [ ] Docs: SETUP, BACKEND_DEPLOYMENT, TROUBLESHOOTING, RELEASE_NOTES, API_SPECIFICATION, DATABASE_SCHEMA, MANIFEST_SPEC, CONFLICT_RESOLUTION, TRAY_BEHAVIOR, RECOVERY
- [x] Status docs kept current: IMPLEMENTATION_STATUS.md, KNOWN_ISSUES.md, TEST_RESULTS.md

## Execution order & dependencies

M0 → M1 → M3 (engine) in parallel with M2 (backend); M4/M5 after M3; M6 after M5's process monitor hooks; M7 continuous.

## Verification strategy per milestone

1. `cmake --build` the launcher; run `LauncherTests` unit suite.
2. Backend: `pytest` under the project venv.
3. End-of-project: scripted two-client integration run + manual smoke test list.
