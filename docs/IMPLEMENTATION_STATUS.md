# TeslaLauncher Implementation Status

**Updated:** 2026-12-06 (tray exit + sync status pass)
**Version target:** 1.0.0

## Milestone completion

| Milestone | Status | Notes |
| --- | --- | --- |
| M0 — Port prior TeslaLauncher work into this repo | ✅ Done | All Tesla components, backend, tests, vanilla fixes ported; clean build green |
| M1 — Foundation (identity, scanning, manifests, local DB) | ✅ Done | `LocalSyncDatabase` (SQLite/WAL) with 12 unit tests; manifest v2 end-to-end; traversal protection both ends |
| M2 — Backend parity & security | ✅ Done | Snapshot chain (migration 004), optimistic concurrency 409, quotas 413, rate limiting 429, multipart sessions |
| M3 — Synchronization engine v2 | ✅ Done | Worker-thread execution, streaming I/O both directions, resumable multipart ≥ 256 MiB, tombstones, rename detection, durable conflicts |
| M4 — Conflict handling | ✅ Done | Three-way preservation, keep-both, durable records, resolution → new snapshot, rollback |
| M5 — Background experience | ✅ Done | Tray, close-to-tray, background engine, exit-and-wait drain, startup pull gate, OS autostart |
| M6 — Minecraft integration | ✅ Done | Running-state deferral, post-exit priority sync, playtime sessions + dedup + crash recovery |
| M7 — Production readiness | ✅ Done (Linux verified) | Windows compile validated via CI workflows; human Windows smoke test listed in release checklist. Full TeslaLauncher branding: binary `teslalauncher`, v1.0.0, own data dir |

## Feature verification summary

| Feature | State | Evidence |
| --- | --- | --- |
| Full-instance upload/download | ✅ | `test_two_device_full_sync_lifecycle` (backend e2e) |
| Incremental sync | ✅ | same test (unchanged file keeps hash); unchanged blobs cost one request (no redundant complete) |
| Deletion propagation (tombstones) | ✅ | e2e + `test_tombstone_deletions_roundtrip` |
| SHA-256 verification both directions | ✅ | server complete endpoint (streaming), client incremental hasher |
| Immutable snapshots + chain + generation | ✅ | `test_snapshot_chain_records_parent_and_generation`, migration 004 |
| Optimistic concurrency (git-like push) | ✅ | `test_stale_baseline_rejected_with_409` |
| Multi-device sync, one account | ✅ | backend e2e, device-scoped |
| Conflict preservation + resolution | ✅ | plan-level tests + snapshot recoverability + durable records |
| Playtime dedup + aggregation | ✅ | e2e duplicate submission counted once |
| Crash recovery (client) | ✅ | DB reopen test; multipart resume; playtime crash recovery |
| Large transfers resume | ✅ | `test_multipart_upload_complete_and_resume` (parts survive interruption + backend restart) |
| Multipart SHA-256 mismatch rejection | ✅ | same test (corrupt assembly registers nothing) |
| Account-scoped multipart sessions | ✅ | `test_multipart_sessions_are_account_scoped` |
| Rename detection (both directions) | ✅ | `testRenameDetection`, `testRenameDetectionLocalSide` |
| Off-thread transfers | ✅ | engine executes on `QThreadPool`; per-thread NAM; queued signals |
| Parallel transfers | ✅ | up to 16 concurrent file transfers, each worker with its own `QNetworkAccessManager`; multipart uploads stay sequential (local DB). Live first-cycle time dropped from ~20 min to ~23 s (8-way); the cap is now 16 |
| Incremental scan cost | ✅ | files unchanged since the last sync (same size and mtime) reuse their baseline checksum instead of being re-hashed; the post-transfer rescan reuses the first scan. `modified_at` is persisted in the local base manifest. `testHashCache` covers hit/stale-size/stale-mtime |
| Auto sync on instance add/remove | ✅ | `instancesChanged` reconciler watches + syncs new instances and, on removal, unwatches and soft-deletes the cloud copy (30 s grace period) |
| Instance sync status | ✅ | state keyed by both local and cloud ids; the list shows `Syncing…` while an incremental sync is in flight and the final state when it finishes; a debounced (1.5 s) backend refresh follows every incremental sync so the list reflects server truth. In-flight entries are token-owned and stop being displayed after 30 min, so a leaked entry cannot pin the list on "Syncing…" forever |
| Microsoft account for gameplay | ✅ | account list loads the recorded active MSA (safety-net fallback to the first Microsoft account); no silent `Player233`/`Player311` offline fallback; a playable account (non-Offline + ownsMinecraft, any auth state) is forced to Normal launch mode at the point the session is built; the only `MakeOffline` left applies to offline-only accounts / no-account selection. **Fixed the real identity bug:** `MojangVersionFormat` now translates modern Mojang `arguments.game` into `minecraftArguments`, so `--username`/`--uuid`/`--accessToken` reach the game. Verified live: the installed Fabric 26.3 instance logged `Setting user: T_RexXxXxXxXx` instead of `PlayerNNN`. Online server login still to be spot-checked manually |
| Cloud Sync button (two-way) | ✅ | `onTeslaSyncClicked` runs `syncInstanceIncremental`; a no-change cycle produces no revision; the legacy one-way `uploadManifest`-only `syncSelectedInstance` is no longer used for Cloud Sync |
| Exit-and-wait | ✅ | drain + dialog + cancel + timeout + durable queue |
| Startup crash (connectivity re-entrancy) | ✅ | `MainWindow::checkCloudConnectivity` no longer runs a nested event loop; async, cached (10 s), in-flight guarded, `QPointer`-safe. The crash re-entered window construction / `AccountList::defaultAccount()`. Verified offscreen startup + sync; **29/29 suites** |
| Tray Exit terminates | ✅ | tray "Exit TeslaLauncher" hides the window, calls `requestExit()` (stops background sync, flushes the local DB, ends playtime sessions) and arms a detached 3 s watchdog that guarantees process termination even if Qt's shutdown is waiting on a blocked sync worker. Verified end-to-end on a real KDE Wayland tray (StatusNotifierItem/dbusmenu): process gone in ~3.0 s. Without the watchdog the process stayed alive until killed |
| Close-to-tray + tray menu | ✅ | TrayManager + closeEvent; `CloseToTray` defaults on; tray icon falls back to the branded logo when no application window icon is set; the tray "Open TeslaLauncher" action calls `show()` so a hidden window is restored |
| Java download page | ✅ | `Launcher_ENABLE_JAVA_DOWNLOADER=ON` by default; Settings → Java → Managed Java (download/remove/refresh) plus the per-instance Java download button, as upstream |
| CurseForge integration | ⚠️ Needs API key | The CurseForge page is only shown when a key is configured (`Settings → APIs` or `-DLauncher_CURSEFORGE_API_KEY=...`); without one the API returns 403 |
| OS autostart | ✅ | XDG autostart / registry Run key + `--minimized` flag |
| Startup pull gate | ✅ (non-blocking) | background startup sync + retry, but `libraryBlocked()` no longer blocks launching; cloud sync is independent of Minecraft launching. See `docs/OFFLINE_LAUNCH_AUDIT.md`, `docs/OFFLINE_LAUNCH_IMPLEMENTATION.md` |
| Path traversal protection | ✅ | client guard + server 422 validators |
| Quota + size limits + rate limiting | ✅ | dedicated tests; authenticated traffic is limited per account (6000/60 s) so sync bursts and NATed devices are not throttled by the anonymous per-IP bucket (100/60 s) |
| 429 retry with backoff | ✅ | sync paths honor `Retry-After`/`retry_after` (capped 1–60 s, max 5 attempts) |
| Monotonic revision sequencing | ✅ | manifest commits derive `revision = max(remote, baseline) + 1`; stale-baseline 409s re-plan |
| Concurrent-sync coalescing | ✅ | per-instance in-flight guard prevents duplicate commits from startup/fs-change/auto-sync overlap |
| No-op sync detection | ✅ | unchanged scans do not manufacture a revision per launch/watcher event; `manifestsEquivalent` compares regular-file content only (directory-set noise no longer counts); transient `.tmp`/`.lock` files are excluded from the scan; verified live: repeated `already up to date`, 0 revisions in 60 s |
| Local deletion propagation | ✅ | deleted locally + unchanged remotely commits the deletion instead of re-downloading (`testSyncPlanCreation_ThreeWayDiff`) |
| Post-exit sync | ✅ | priority incremental pass in `BackgroundSyncManager` (three-way merge, coalesced). The duplicate blind upload+validate in `MainWindow::onInstanceClosed` was removed: it raced the background pass on the manifest revision and popped a false "integrity issues" warning after every game session |
| Windows build | ⚠️ CI only | compile-validated in CI; human smoke test pending (documented) |
| Cloudflare Worker deployment | ✅ deployed, ⚠️ CPU-limited on free plan | FastAPI runs on the Workers runtime via `workers.asgi`; SQLAlchemy on D1 (`sqlalchemy-cloudflare-d1`), blobs in R2 through the `BLOBS` binding. Live at `https://teslalauncher-api.sinpearom.workers.dev`. Verified live: health, register, login, device register, blob upload→R2→download. Sync/manifest endpoints exceed the free plan's 10 ms CPU limit; a Workers Paid plan raises it to 30 s. Guides: `backend/docs/CLOUDFLARE_DEPLOYMENT.md`, `backend/docs/RENDER_DEPLOYMENT.md` |

## Test suites (current)

- Launcher unit tests: **29/29 suites pass** (six Tesla suites: SyncEngine 10, SyncIntegration 13, LocalSyncDatabase 12, AuthManager 10, PlaytimeSync 7; rename detection + local-deletion plan coverage).
- Backend tests: **25/25 pass** (added multipart e2e + account scoping + authenticated rate-limit bucket).

## Build (verified)

- Clean configure + build: 0 errors. Binary is `teslalauncher` (was `prismlauncher`).
- `teslalauncher --version` → `TeslaLauncher 1.0.0`.
- Default data directory: `~/.local/share/TeslaLauncher/` (config `teslalauncher.cfg`, sync DB `tesla_sync.sqlite3`). Prism Launcher data directories are never read or modified.
- URL schemes: `teslalauncher://` (branded) and `prismlauncher://` (accepted for legacy import links and the bundled Microsoft OAuth redirect); both are registered by the desktop entry and Windows installer.
- App smoke test: starts, tray fallback, sync state created, instances discovered, background engine running.
- `--minimized` flag: window starts hidden (tray-first lifecycle) with sync state created.
- Live server checks: `/health` OK; all four multipart endpoints exposed in OpenAPI; unauthenticated multipart initiate rejected with 401.
