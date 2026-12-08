# TeslaLauncher Known Issues

**Updated:** 2026-12-05 (after completion pass)

## Functional limitations

1. **Startup library gate scope** — The mandatory sync gate (`RequireStartupSync`, default on) engages when a cloud account is **linked** (Microsoft sign-in completed). A user who never signed in to the cloud keeps the legacy offline-name launch path so a missing/unreachable backend cannot brick a working Minecraft setup. Enforcing the gate for unlinked accounts would require a reachable production backend first (TD-13).
2. **Client multipart resume persistence** — A multipart upload session id is stored in the local database and parts resume server-side after restarts or backend restarts (part state lives on the server disk). The client re-queries `parts_done` before uploading, so at most one extra part is re-sent after an abrupt kill mid-part.
3. **Windows build not executed here** — This environment is Linux-only. All Tesla code paths use Qt abstractions plus explicit `Q_OS_*` branches (`TeslaPlatform` long-path/native-separator handling, autostart registry Run key on Windows), and the repository's existing CI workflow builds Windows targets on every push. A human-reviewed Windows smoke test remains required before a Windows release claim.
4. ~~Upstream branding remnants~~ — **Resolved**: the app is now fully branded TeslaLauncher (binary `teslalauncher`, display name "TeslaLauncher", app id `com.teslalauncher.TeslaLauncher`, config `teslalauncher.cfg`, data dir `~/.local/share/TeslaLauncher/`, version 1.0.0). Prism infrastructure URLs for live data services (version metadata `meta.prismlauncher.org`, translations, FML libs) are intentionally kept — they host live data the launcher consumes (see docs/TECHNICAL_DECISIONS.md TD-15).
5. **Playtime heartbeats** — Sessions are submitted at start and finish with server-side dedup; periodic heartbeats during long sessions are not yet sent (the spec's heartbeat field exists in the schema; a periodic PATCH is a small follow-up).
6. ~~Conflict resolution UI wiring for durable records~~ — **Resolved**: the Cloud page shows a "Conflicts (N)…" action per instance built from the persisted `LocalSyncDatabase` records (visible after restart) and applies Keep Local / Keep Cloud / Keep Both / Manual Merge through `TeslaSyncEngine::resolveConflict`.
7. **Blob account isolation** — Blobs are content-addressed and shared globally; the download endpoint returns a blob by hash to any authenticated account that knows the hash. Hashes are unguessable and only exposed through the owner's manifests, but per-account blob references are the proper hardening step.
8. **Server-side SHA-256 verification for remote object storage** — Local storage and the multipart *local* path verify the uploaded bytes against the claimed hash. For MinIO/S3-compatible storage the server trusts the storage backend's per-part integrity (TLS + MD5/ETag) and clients re-verify SHA-256 on download; a full read-back verification would double transfer cost.
9. **Snapshot/conflict engine operations lack network-level unit tests** — `restoreSnapshot`, `deleteSnapshot`, `resolveConflict` are implemented against the real API and exercised by compilation + backend endpoint tests, but the launcher-side HTTP round trip is only covered by manual/integration runs.

## Platform / environment

1. **System tray availability** — On some Wayland sessions/minimal setups no tray exists; `TrayManager` degrades gracefully (no icon; window close then exits normally).
2. **JDK requirement for the game-launch jars** — Any JDK ≥ 8; modern JDKs fine (build uses `--release 8`).

## Resolved this run (kept for history)

- ~~Transfer engine on the UI thread~~ → all heavy transfers (incremental sync cycles, transfer plans) now execute on a thread pool with per-thread `QNetworkAccessManager`; the UI receives queued progress signals.
- ~~Whole-file buffering~~ → single-shot PUTs stream from disk; downloads stream to temp files with incremental SHA-256; large files (≥ 256 MiB) use resumable multipart sessions.
- ~~Rename detection~~ → same-hash moved paths are detected in both directions; local renames cost no transfer, remote renames apply as local moves.
- ~~Exit drain without progress~~ → `ExitWaitDialog` with pending counts, cancel, timeout guard, durable queue retention.
- ~~Missing hard library gate~~ → `RequireStartupSync` runs startup sync and retries every 30 s, but launching is deliberately never blocked by cloud availability (offline launch requirement).
- ~~No OS autostart~~ → `LaunchAtStartup` setting with XDG autostart (Linux) / registry Run key (Windows); `--minimized` CLI flag.
