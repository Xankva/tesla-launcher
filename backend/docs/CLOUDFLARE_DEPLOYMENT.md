# Deploying the backend to Cloudflare Workers (D1 + R2)

The TeslaLauncher backend runs as a Cloudflare Python Worker (FastAPI through
the built-in ASGI adapter), with:

- **D1** for the relational database (accounts, devices, instances, revisions,
  blobs, sync sessions, playtime).
- **R2** for blob storage (instance files and manifest snapshots) through the
  `BLOBS` binding.

> Python Workers reached GA on 2026-09-21; local dev needs `uv` and Node.

## One-time setup

```bash
cd backend

# 1. Dependencies (creates .venv from pyproject.toml)
uv sync

# 2. Cloudflare resources
npx wrangler login
npx wrangler d1 create teslalauncher          # copy database_id into wrangler.jsonc
npx wrangler r2 bucket create teslalauncher-blobs

# 3. Schema + secrets
npx wrangler d1 execute teslalauncher --remote --file schema.d1.sql
npx wrangler secret put JWT_SECRET             # long random value
```

Edit `wrangler.jsonc`: replace `REPLACE_WITH_D1_DATABASE_ID` and the placeholder
`JWT_SECRET` var (the secret binding from step 3 overrides the var; keep the var
out of production config).

## Local development against the Worker runtime

```bash
uv run pywrangler dev            # http://127.0.0.1:8787
```

D1 and R2 are emulated locally (state under `backend/.wrangler/`).

## Deploy

```bash
./deploy-worker.sh               # applies schema, deploys
# or:
uv run pywrangler deploy
```

## Point the launcher at the Worker

Set the API base URL to your Worker URL (e.g. `https://teslalauncher-api.<account>.workers.dev`)
in the launcher's cloud settings; `https://` is required.

## How the port works

- `worker_entry.py` exposes the FastAPI app through `workers.asgi.entrypoint`.
- `core/worker_runtime.py` carries the per-request bindings (`env`) from the
  ASGI scope to the DB/storage layers using a context variable.
- `db/database.py` uses the D1 binding (`sqlalchemy-cloudflare-d1`,
  `create_engine_from_binding`).
- `api/blobs.py` stores blobs in R2 through the `BLOBS` binding; the launcher
  keeps using the same relative upload/download URLs it already understands.
- `core/auth_crypto.py` provides pure-Python HS256 JWT and PBKDF2-SHA256
  password hashing (the runtime cannot load `cryptography`/`bcrypt`/`argon2`).
- `core/http_client.py` uses `workers.fetch` for the Microsoft profile
  verification inside Workers and `httpx` locally.

## Known limitations of the Worker deployment

- **Resumable multipart uploads** (files ≥ 256 MiB) return `501` in Worker mode;
  smaller files upload normally. The local/server deployment keeps them.
- **Rate limiting** is in-memory per isolate, so limits are approximate across
  the global fleet. Use Cloudflare's Rate Limiting product or a Durable Object
  for strict global limits.
- **Password hashing** uses PBKDF2-SHA256 with 100,000 iterations (the maximum
  Workers WebCrypto allows), derived through native `crypto.subtle` in the
  Worker. Legacy argon2/bcrypt hashes can only be verified by the local server.
- **Deploying**: the Workers bundler includes every `*.py` file in the project,
  so the local virtualenvs (`venv`, `.venv`, `.venv-workers`) must be moved
  aside during `wrangler deploy`; `deploy-worker.sh` does this automatically.
- Accounts created with email/password still work, but cloud sync requires a
  Microsoft-backed account (unchanged from the server deployment).
