# TeslaLauncher Setup Guide

## Desktop launcher (Linux)

Requirements: CMake ≥ 3.25, Qt 6.8+ (6.12 tested), ECM, a C++23 compiler, zlib, and a JDK ≥ 8 for the game-launch jars.

```bash
# 1. Submodule (libnbtplusplus) — required
git clone --depth 1 https://github.com/PrismLauncher/libnbtplusplus.git libraries/libnbtplusplus
# (or: git submodule update --init --recursive, in a git checkout)

# 2. Configure + build
cmake -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
      -DCMAKE_Java_COMPILER="$(which javac)"
cmake --build build -j$(nproc)

# 3. Run
./build/teslalauncher

# 4. Unit tests
./build/LauncherTests            # one suite per argument, e.g.:
./build/LauncherTests TeslaLocalSyncDatabase_test
```

Data directory: `~/.local/share/TeslaLauncher/` — contains `tesla_sync.sqlite3` (durable sync state), accounts, instances. It is entirely separate from any Prism Launcher installation; Prism Launcher data directories are never read or modified.

## Backend (development)

```bash
cd backend
python3 -m venv venv && ./venv/bin/pip install -r requirements.txt
cp .env.example .env    # defaults: SQLite + local disk storage
./venv/bin/python -m uvicorn main:app --host 127.0.0.1 --port 8000
# API docs: http://127.0.0.1:8000/docs
```

Run the backend test suite:

```bash
./venv/bin/python -m pytest tests/ -q
```

Two-client live check (server must be running; full flow needs a real Minecraft token in `MSA_TOKEN`):

```bash
./venv/bin/python tests/integration_live_two_clients.py http://127.0.0.1:8000
```

## Backend (production)

See `docs/BACKEND_DEPLOYMENT.md` (docker compose: PostgreSQL + MinIO + nginx) and `docs/SECURITY.md` (threat model, secret handling). Generate secrets:

```bash
python3 -c "import secrets; print(secrets.token_urlsafe(32))"   # JWT_SECRET
openssl rand -base64 32                                          # DB / MinIO passwords
```

## Connecting the launcher to a backend

1. Launch TeslaLauncher → Settings → **Tesla Cloud**.
2. Set the API URL (default `https://teslalauncher-api.onrender.com`; for development `http://127.0.0.1:8000`).
3. Sign in with your Microsoft/Minecraft account (the same one you play with). The launcher obtains cloud credentials automatically after Minecraft authentication.
4. Instances appear in the Cloud page with sync state; the tray icon exposes *Synchronize now* and *Exit (wait for uploads)*.

## Environment variables (backend, via `.env`)

| Variable | Default | Meaning |
| --- | --- | --- |
| `DATABASE_URL` | PostgreSQL URL | `sqlite+aiosqlite:///./teslalauncher.db` for dev |
| `STORAGE_TYPE` | `minio` | `local` or `minio` |
| `STORAGE_PATH` | `./storage` | local storage directory |
| `MINIO_*` | — | endpoint/keys/bucket for S3 storage |
| `JWT_SECRET` | random | **set explicitly in production** |
| `ACCESS_TOKEN_EXPIRE_MINUTES` / `REFRESH_TOKEN_EXPIRE_DAYS` | 30 / 30 | token lifetimes |
| `STORAGE_QUOTA_BYTES` | 50 GiB | per-account quota |
| `MAX_FILE_SIZE` | 10 GiB | per-file upload cap |
| `RATE_LIMIT_REQUESTS` / `RATE_LIMIT_WINDOW` | 100 / 60 | rate limiter |

Never commit real credentials. Only `.env.example` files are tracked.

## Troubleshooting

| Symptom | Fix |
| --- | --- |
| CMake error: `libnbtplusplus does not contain a CMakeLists.txt` | clone the submodule (step 1) |
| `No CMAKE_Java_COMPILER could be found` | install a JDK or pass `-DCMAKE_Java_COMPILER` / `JAVA_HOME` |
| `Source option 7 is no longer supported` | fixed in this tree (`--release 8`); rebuild after reconfiguring |
| Cloud: Disconnected in tray | check API URL in Settings → Tesla Cloud; backend reachable? `curl $API/health` |
| Sync fails with 409 | another device committed meanwhile — the launcher re-plans automatically; retry if it persists |
| 413 on upload | per-account quota or per-file size exceeded; adjust `STORAGE_QUOTA_BYTES`/`MAX_FILE_SIZE` server-side |
| Tray icon missing | no system tray in this session; launcher still syncs, window close will exit |
