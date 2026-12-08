# TeslaLauncher Technical Decisions (ADR log)

Each entry: Context → Decision → Consequences.

## TD-1 — Port prior fork instead of rewriting

**Context:** A previous, functional TeslaLauncher fork (same Prism 12.0.0 base) exists in the workspace with launcher cloud subsystem, backend, tests, and vanilla bug fixes.
**Decision:** Port all useful components into this repository and continue from them; do not rewrite. All 26 shared-file diffs were reviewed individually before porting.
**Consequences:** Faster path to a working system; some ported code needs refactoring (synchronous event loops, whole-file buffering) which is scheduled in M3; no functionality is lost.

## TD-2 — Cloud identity decoupled from local folder names

**Context:** The ported engine keys instances by local folder name; renames would break linkage and violate the identity requirements.
**Decision:** Backend issues a permanent cloud `instance_id`. The client persists a mapping in `LocalSyncDatabase` (SQLite) and sends the cloud id on every request. The resolved id is also written into the instance's `instance.cfg` (`teslaInstanceId`), because the SQLite mapping is keyed by the local folder id and therefore cannot follow a folder rename by itself. Folder names are display-only.
**Consequences:** Renames are safe; duplicate-name instances are distinct; migration needed for data created by the older client (mapping inferred on first sync).

## TD-3 — Manifest v2 with snapshot chain and tombstones

**Context:** The ported manifest has a single `baseline_revision` pointer; the v1.0.0 spec requires immutable snapshots with parent lineage, generation counters, device attribution, and deletion tombstones.
**Decision:** Extend the manifest to `schema_version: 2` with `snapshot_id`, `parent_snapshot_id`, `generation`, `device_id`, and an explicit `deletions` array. Backend stores snapshots immutably with parent references.
**Consequences:** Correct three-way merges across N devices; history/rollback become trivial; slightly larger manifests. Old v1 manifests are readable (mapped to generation 0 chains) but new commits always write v2.

## TD-4 — SQLite as the client's sync source of truth

**Context:** The ported engine keeps all sync state in memory; a crash loses pending work.
**Decision:** All durable client sync state (mappings, base snapshot refs, pending queue, interrupted transfers, conflict records, playtime events) lives in a SQLite database under the launcher data dir, written inside transactions.
**Consequences:** Startup reconciliation is possible; crash/power-loss recovery is defined; one more file to migrate carefully.

## TD-5 — Streaming I/O and off-thread transfers

**Context:** The ported engine buffers whole files (`readAll()`) and runs network round-trips in nested `QEventLoop`s on the UI thread — unacceptable for large worlds/modpacks and UI responsiveness.
**Decision:** Blob upload/download use chunked streaming (`QIODevice`/`QNetworkReply` read chunks, multipart sessions server-side); transfer execution moves to worker threads; UI receives queued progress signals.
**Consequences:** Bounded memory, responsive UI, resumable large transfers; engine refactor is the largest single item in M3.

## TD-6 — Close-to-tray + background engine independent of windows

**Context:** v1.0.0 mandates Steam-style tray behavior and continuous background sync.
**Decision:** `Application` keeps running when the main window closes (hidden to tray). `BackgroundSyncManager` owns watchers/scans/queues; it references no widgets. `TrayManager` provides menu/notifications and degrades gracefully when no tray is available (notification area absence → keep running in background, restore window shows a banner).
**Consequences:** Pending syncs survive window close; exit path must drain work (TD-7); tests for lifecycle added.

## TD-7 — Exit-and-wait drain pipeline

**Context:** Abrupt exit could cut uploads mid-flight; spec requires waiting for pending uploads.
**Decision:** Tray "Exit" triggers a drain: stop accepting new work → finish active scans/uploads → commit pending snapshots → submit playtime → flush DB → close network → quit. A progress dialog shows pending counts/bytes/current op with Cancel. If connectivity drops mid-drain, the queue is retained and the user is informed (not discarded).
**Consequences:** Predictable data safety; forced kill still recovers via TD-4 reconciliation on next start.

## TD-8 — Startup pull gate (online-only)

**Context:** v1.0.0 requires mandatory authentication + successful startup synchronization before the library is usable.
**Decision:** On start, the library is locked behind a connection-required/auth-required state until the first sync completes (per instance). Pending local changes are always preserved; retries are automatic.
**Consequences:** Stronger consistency; users without connectivity cannot launch (by design, per spec).

## TD-9 — Preserve Prism's Minecraft auth; cloud uses the Minecraft identity

**Context:** Two auth flows must not fight each other.
**Decision:** Prism's existing Microsoft/Minecraft OAuth flow remains the single source of game credentials. After a successful Minecraft auth, `AuthFlow` signs the same identity into the Tesla cloud backend (cloud failures never block launching). The backend verifies tokens server-side; the client never sends arbitrary "account ids".
**Consequences:** One login for the user; clear trust boundary; cloud account == Minecraft account.

## TD-10 — Keep vanilla bug fixes from the prior fork

**Context:** The prior fork fixed real launch blockers (client JAR construction from `downloads.client`, metadata resolver fallback, Java discovery, AutoInstallJava fallback, offline-name flow).
**Decision:** Port all of them; they are behavioral fixes, not Tesla features, and they make current Minecraft versions launchable.
**Consequences:** Slight divergence from upstream Prism 12.0.0 behavior (improvements); documented in CHANGELOG.

## TD-11 — Backend stack unchanged (FastAPI/SQLAlchemy/Alembic/MinIO)

**Context:** Backend exists and works; the spec prescribes the same stack.
**Decision:** Keep it; extend models for snapshots/tombstones/quotas/rate limiting; keep dev (SQLite/local-disk) and prod (PostgreSQL/MinIO) profiles.
**Consequences:** Minimal churn; deployment docs updated.

## TD-12 — Windows support

**Context:** This environment is Linux-only; Windows cannot be executed here.
**Decision:** Maintain portable code paths (`TeslaPlatform` abstracts paths/permissions), keep CMake options platform-neutral, and document the Windows validation checklist for CI. No Windows-only claims are made without a validated build (KNOWN_ISSUES.md tracks this).
**Consequences:** Honest reporting; CI instructions provided for cross-validation.

## TD-13 — Mandatory sync gate applies to cloud-linked accounts

**Context:** The v1.0.0 spec demands online-only operation (block launches when offline). But no production backend exists yet; the default API URL is a placeholder. Hard-gating *every* launcher on an unreachable backend would brick a working Minecraft setup — the exact outcome the spec's data-safety priorities forbid.
**Decision:** The startup sync gate (`RequireStartupSync`, default on) engages when a cloud account is **linked** (Microsoft sign-in completed). Unlinked users keep the legacy offline-name launch path. Linked users get the full gate: launches blocked until startup sync succeeds, automatic 30 s retry, explicit "Retry now" dialog. Documented as a deviation; revisit when a production backend exists (then a config flag can force sign-in for all users).
**Consequences:** Correct multi-device safety for everyone who opted into cloud sync; resilience for everyone else; the spec's mandatory-sync behavior is implemented and testable end-to-end today.

## TD-14 — Multipart sessions are filesystem-durable on the backend

**Context:** Resumable uploads must survive backend restarts and abrupt client kills.
**Decision:** Multipart session state is the filesystem itself: `STORAGE_PATH/parts/<upload_id>/session.json` plus part files. `parts_done` is derived by listing part files, so no database migration or in-memory state is needed; sessions are account-scoped via the account id recorded in `session.json`. Completion assembles parts by streaming concatenation with incremental SHA-256 and atomically registers the blob.
**Consequences:** Trivial crash recovery (delete the directory to abort); quota and per-file limits enforced at initiate; MinIO path uses presigned part PUTs plus server-side object composition.

## TD-15 — Full TeslaLauncher branding with selective upstream URLs

**Context:** The launcher must be its own application (identity, data dir, binary name) but still function without TeslaLauncher-operated infrastructure.
**Decision:** Identity is fully TeslaLauncher (`Launcher_CommonName`/`DisplayName`/`AppID`/binary name/config file/env var in `program_info/CMakeLists.txt` + root `CMakeLists.txt`; copyright attributes Prism/MultiMC upstream). Third-party API keys (CurseForge, Imgur, Sparkle) are blanked — operators configure their own. URLs serving **live data the launcher consumes** (Mojang-style version metadata at `meta.prismlauncher.org`, translations at `i18n.prismlauncher.org`, legacy FML libs) intentionally remain upstream: they are working services, and pointing them at a domain without infrastructure would break version resolution and translations. Operators can override every URL at configure time (`-DLauncher_META_URL=...` etc.).
**Consequences:** The app is unmistakably TeslaLauncher with its own data directory (`~/.local/share/TeslaLauncher`); users keep working version/translation services; re-pointing infrastructure is a pure build-time setting when TeslaLauncher-operated services exist.

**Note — Java launcher package:** the game-launch jars (`libraries/launcher`) keep the `org.prismlauncher.EntryPoint` main class and `x-prismlauncher-*` packwiz metadata keys. These are wire-format/class-name identifiers consumed by the game process and by the Packwiz ecosystem respectively; renaming them would break game launching and pack interoperability for zero user-visible benefit. They are implementation identifiers, not product branding.

**Note — OAuth client ID:** the Microsoft identity client ID remains the upstream public Prism ID. It is a public OAuth identifier (not a secret) and keeping it lets Microsoft sign-in — and therefore cloud sync — work without each fork operator registering an Azure application. Because that application's redirect URI is `prismlauncher://oauth/microsoft`, the launcher uses that callback while the bundled ID is in effect and switches to the branded `teslalauncher://oauth/microsoft` callback when an operator supplies their own client ID (`-DLauncher_MSA_CLIENT_ID=...`). Both URI schemes are registered by the desktop entry and the Windows installer, and both are accepted for imports and OAuth replies.
