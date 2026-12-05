# Changelog

All notable changes to TeslaLauncher will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.0.0] - 2026-12-05

### Changed (branding pass)

- The application is now **TeslaLauncher** end to end: binary name
  `teslalauncher`, display name "TeslaLauncher", application id
  `com.teslalauncher.TeslaLauncher`, version 1.0.0, config file
  `teslalauncher.cfg`, environment variable `TESLALAUNCHER_DATA_DIR`, user
  agent `TeslaLauncher/1.0.0`, branded desktop entry/icons/appdata, and the
  `teslalauncher://` URL scheme for imports.
- **Own data directory**: `~/.local/share/TeslaLauncher/` (previously
  `~/.local/share/PrismLauncher/`). Existing TeslaLauncher data from earlier
  development runs is picked up in place; Prism Launcher installs are not
  touched.
- Third-party API keys (CurseForge, Imgur, Sparkle) intentionally blank —
  operators set their own for distribution builds (Flame search/screenshots
  degrade gracefully until then; Modrinth unaffected).
- Version metadata, translations and legacy FML libs intentionally still
  served from the upstream live infrastructure (TD-15).
- **Microsoft sign-in keeps working out of the box**: with the bundled public
  Microsoft client ID the OAuth redirect stays `prismlauncher://oauth/microsoft`
  (the URI registered for that application); the launcher accepts both
  `teslalauncher://` and `prismlauncher://` URIs. Operators using their own
  Azure application get the branded scheme automatically.
- **Nix packaging updated** for the new identity: derivation names, wrapper
  executable path and `TESLALAUNCHER_JAVA_PATHS` environment variable, with
  `teslalauncher` aliases added to the flake outputs.

### Added (completion pass — all phases)

- **Worker-thread synchronization**: all heavy transfer work (incremental sync
  cycles and transfer plans) executes on a thread pool with a per-thread
  `QNetworkAccessManager`; the UI thread only receives queued progress
  signals. Cooperative cancellation for queued syncs.
- **Resumable multipart uploads**: files ≥ 256 MiB upload in 64 MiB parts
  (client streams each part from its file window — bounded memory). Sessions
  are durable server-side (state on disk, survives backend restarts);
  interrupted uploads resume from `parts_done` without re-sending finished
  parts. Endpoints: `POST /blobs/upload/multipart/initiate`,
  `GET /blobs/upload/multipart/{id}`, `PUT .../parts/{n}`,
  `POST .../complete` (assembles + verifies SHA-256 streaming). MinIO path
  assembles via server-side object composition.
- **Rename detection** (both directions): a path moved with unchanged content
  is recognized via its hash in the three-way plan — local renames cost no
  transfer and produce no tombstone churn; remote renames are applied as
  local file moves instead of download+delete.
- **Mandatory startup sync gate**: `RequireStartupSync` (default on) blocks
  launching until the startup cloud synchronization completes; automatic
  30 s retry while gated; user-facing gate dialog with "Retry now".
  Applies to cloud-linked accounts (see TD-13).
- **OS autostart**: `LaunchAtStartup` setting installs/removes an XDG
  autostart entry (Linux) or a registry Run key (Windows); new `--minimized`
  CLI flag starts the launcher tray-first (window hidden).
- **Lifecycle settings UI** on the Tesla Cloud page: close-to-tray, start at
  login, mandatory sync gate.
- **Durable conflict records**: detected conflicts are written to the local
  sync database (path, all three checksums, timestamps) and survive restarts.
- Tests: rename-detection unit tests; multipart e2e tests (resume, corruption
  rejection, account scoping); launcher suites 29/29, backend suites 24/24.

### Changed (this run — repository consolidation and v1.0.0 feature completion)

This pass ported the prior TeslaLauncher development (from a sibling fork of the
identical Prism Launcher 12.0.0 base) into this repository and completed the
v1.0.0 feature set on top of it.

- TeslaLauncher branding and cloud subsystem now live in this repository
  (launcher/tesla/*, Tesla Cloud page, dialogs, resources).
- Tesla Cloud backend moved into `backend/` (FastAPI + SQLAlchemy + Alembic +
  JWT + content-addressed storage), with docker compose environments.

### Added

- **Local sync database** (`LocalSyncDatabase`): durable SQLite (WAL) state for
  the desktop client — instance identity mapping (rename-safe), base snapshot
  references, pending upload/download queue, conflict records, playtime
  events. 12 unit tests.
- **Manifest protocol v2**: `snapshot_id`, `parent_revision`, `generation`,
  tombstone `deletions`; backend migration 004; launcher emits v2 fields.
- **Git-like optimistic concurrency**: snapshot commits require the baseline
  revision the client planned against; stale pushes are rejected with HTTP 409
  so the client re-plans (no silent last-write-wins).
- **Streaming transfers**: uploads stream from disk via `QIODevice`; downloads
  stream to temp files with incremental SHA-256 verification and atomic rename
  (no whole-file buffering in RAM).
- **Tombstone deletions**: file deletions propagate to other devices through
  manifest tombstones; empty directories are synchronized explicitly.
- **BackgroundSyncManager**: continuous background sync — filesystem watchers
  (debounced), periodic full rescans, sync queue with retry/backoff, and
  deferral of modified `saves/` while Minecraft is running.
- **TrayManager**: Steam-style system tray with status menu (Cloud status,
  Synchronization state, Synchronize now, Open, Settings, Exit), desktop
  notifications, and graceful behavior when no tray is available.
- **Close-to-tray** (default on, setting `CloseToTray`): closing the launcher
  window hides it; background synchronization continues.
- **Exit-and-wait**: tray Exit drains pending uploads, commits snapshots, ends
  playtime sessions and flushes the local database before quitting, with a
  progress dialog (pending counts, bytes, current operation, cancel).
  Interrupted drains retain the durable queue for the next startup.
- **Startup pull**: cloud-to-local reconciliation for every instance at launch.
- **Storage quota enforcement** (per-account, HTTP 413) and per-file size
  limits; **rate limiting** middleware (429 + Retry-After, health exempt).
- **Manifest path hardening** on both ends: traversal/absolute/backslash
  paths are rejected (client-side guard + server-side 422 validators).
- **Server-canonical manifest blobs**: the backend persists the manifest under
  its own hash at commit time, guaranteeing every committed snapshot is
  downloadable (fixes a client/server hash-mismatch in the prior protocol).
- **`/by-tesla-id/{id}/manifest`** endpoint (the route the launcher actually
  uses was missing — manifest pulls now work).
- Backend integration tests: two-device full sync lifecycle (initial upload,
  initial download + reconstruction, incremental pull, deletion propagation,
  playtime duplicate prevention), snapshot chain, stale-baseline conflicts,
  quota, rate limiting, malicious manifest paths.
- Launcher tests re-enabled and fixed: `TeslaPlaytimeSync_test`,
  `MinecraftClientResolver_test` (+ fixture and API fixes); new
  `TeslaLocalSyncDatabase_test`.
- Playtime: sessions decoupled from `MinecraftInstance` (data-oriented API),
  active-session end on instance close and on graceful shutdown, storage-path
  isolation for tests, duplicate-write fix.

### Fixed

- Playtime sessions could be persisted twice (active + completed maps) and
  reloaded as duplicates; writes are now UUID-deduplicated.
- Playtime persistence failed silently when the data directory was missing.
- Backend `POST /playtime/sessions` crashed (500) on valid requests because
  the response model required UUID fields the ORM row does not carry.
- `libraries/launcher` and `libraries/javacheck` jar builds failed on modern
  JDKs (source/target 7); now `--release 8`.
- Mojang metadata without a legacy client URL no longer produces an unlaunchable
  instance (client JAR constructed from `downloads.client`; the new
  `MinecraftClientDownloadStep` resolves the official URL otherwise).
- Java discovery covers `/usr/bin/java`, Arch `default` symlinks, JetBrains
  JBR bundles, common user locations and Flatpak exports.
- `AutoInstallJava` falls through to auto-download when no compatible Java is
  detected instead of silently using the default.

### Security

- Sync endpoints require a Microsoft/Minecraft-verified account
  (`require_microsoft_account` on every route); identity comes from Mojang
  server-side verification, never from client-supplied IDs.
- Manifest paths validated server-side (path traversal rejected with 422).
- Argon2id password hashing, short-lived JWTs + rotating refresh tokens,
  presigned scoped object URLs (unchanged from the prior pass).

---

## [1.0.0] - 2026-12-04 (prior development pass, ported into this repo)

- TeslaLauncher branding on top of PrismLauncher 12.0.0 (release-12.x)
- Tesla Cloud backend: FastAPI + SQLAlchemy API with JWT authentication (Argon2id password hashing), Alembic migrations, and pluggable storage (local disk or MinIO/S3)
- Microsoft/Minecraft account sign-in for cloud sync — no separate launcher password
- Device registration and management (register, rename, revoke), idempotent per account/name/platform
- Full-instance synchronization engine: SHA-256 file manifests, incremental upload/download, three-way merge, conflict detection and interactive resolution
- Snapshot/version history with retention policies
- `TeslaValidator` integrity verification of synchronized instances
- Cross-device playtime synchronization
- **Tesla Cloud** settings page: account status, instance sync states, storage usage, device table with rename/revoke actions
- Cross-platform abstraction layer (`TeslaPlatform`) for paths and platform normalization
- Docker Compose environments (development: SQLite + local storage; production: PostgreSQL + MinIO + nginx)
- Security documentation and threat model
- Backend test suite (health and authentication flows) and launcher unit tests (TeslaAuthManager, TeslaSyncEngine, TeslaSyncIntegration)

### Upstream Attribution

TeslaLauncher is based on [Prism Launcher](https://github.com/PrismLauncher/PrismLauncher) 12.0.0,
which is a fork of [MultiMC](https://github.com/MultiMC/Launcher).

### Licenses

- **TeslaLauncher**: GPL-3.0-only
- **Prism Launcher**: GPL-3.0-only
- **MultiMC**: Apache-2.0
- **Combined work**: GPL-3.0-only (incorporating the above)
