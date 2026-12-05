# Deploying the backend on Render (free) with Neon + Cloudflare R2

The free Render web service has an **ephemeral disk**, so the database and
blobs must live outside it:

- **Database**: PostgreSQL on [Neon](https://neon.tech) (free tier) via `DATABASE_URL`.
- **Blob storage**: Cloudflare R2 through its S3-compatible API.

Unlike the Cloudflare Worker deployment, this runs the backend on real CPython,
so there are no CPU-limit constraints and resumable multipart uploads work.

## 1. Neon PostgreSQL

1. Create a project at `console.neon.tech` (region close to your Render region).
2. Copy the connection string (it looks like
   `postgresql://user:password@ep-xxx.eu-central-1.aws.neon.tech/neondb?sslmode=require`).

The backend creates its tables on startup, so no manual schema step is needed.

## 2. Cloudflare R2

1. Cloudflare Dashboard -> R2 -> your bucket (`teslalauncher-blobs`).
2. Create an **R2 API token** (Manage R2 API Tokens -> Create API token,
   "Object Read & Write", scoped to the bucket).
3. Note the endpoint: `https://<ACCOUNT_ID>.r2.cloudflarestorage.com`.
4. The credentials are shown once: `Access Key ID` and `Secret Access Key`.

## 3. Render

1. Push the repo to GitHub.
2. Render Dashboard -> **New -> Blueprint**, select the repo, and point the
   blueprint file at `backend/render.yaml` (the service uses `rootDir: backend`).
3. Fill in the environment variables marked `sync: false`:
   - `DATABASE_URL` - the Neon connection string
   - `MINIO_ENDPOINT` - `<ACCOUNT_ID>.r2.cloudflarestorage.com`
   - `MINIO_ACCESS_KEY` / `MINIO_SECRET_KEY` - the R2 token
4. Deploy. Render builds `backend/Dockerfile` and serves on an injected `PORT`.
5. Health check: `https://<your-service>.onrender.com/health`.

Free services sleep after ~15 minutes of inactivity; the first request after
that takes ~30-60 s to wake.

## 4. Point the launcher at it

Set `TeslaCloudApiUrl=https://<your-service>.onrender.com` in the launcher
settings (`~/.local/share/TeslaLauncher/teslalauncher.cfg` or the cloud page),
then sign in and sync.

## Notes and limitations

- R2 supports the S3 API used here for single-object uploads/downloads. The
  multipart assembly uses MinIO's server-side `compose_object`, which R2 does
  not implement; files ≥ 256 MiB may fail on R2 while smaller files work.
  Use local storage on a VPS if you need resumable huge uploads.
- Rate limiting is in-memory per process (fine for one Render instance).
