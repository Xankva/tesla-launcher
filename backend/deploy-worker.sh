#!/usr/bin/env bash
# Deploy the TeslaLauncher backend to Cloudflare Workers (D1 + R2).
set -euo pipefail
cd "$(dirname "$0")"

if ! command -v uv >/dev/null 2>&1 && [ -x "$HOME/.local/bin/uv" ]; then
  export PATH="$HOME/.local/bin:$PATH"
fi

echo "==> Checking Cloudflare bindings (D1 database, R2 bucket)"
if ! npx --yes wrangler@latest d1 list 2>/dev/null | grep -q teslalauncher; then
  echo "    D1 database 'teslalauncher' not found - create it with: npx wrangler d1 create teslalauncher"
  echo "    ... then paste the database_id into wrangler.jsonc"
  exit 1
fi
if ! npx --yes wrangler@latest r2 bucket list 2>/dev/null | grep -q teslalauncher-blobs; then
  echo "    Creating R2 bucket 'teslalauncher-blobs'"
  npx --yes wrangler@latest r2 bucket create teslalauncher-blobs
fi

echo "==> Syncing Worker dependencies"
uv run pywrangler sync

# The Workers bundler uploads every *.py file in the project, including the
# local virtualenvs, which blows past the 63.9 MiB worker limit. Move them
# aside for the duration of the upload.
STASH="$(mktemp -d)"
ENVS=()
for env_dir in venv .venv .venv-workers; do
  if [ -d "$env_dir" ]; then
    ENVS+=("$env_dir")
    mv "$env_dir" "$STASH/"
  fi
done
restore_envs() {
  for env_dir in "${ENVS[@]}"; do
    [ -d "$STASH/$env_dir" ] && mv "$STASH/$env_dir" .
  done
  rmdir "$STASH" 2>/dev/null || true
}
trap restore_envs EXIT

echo "==> Deploying Worker"
npx --yes wrangler@latest deploy

echo "==> Done. Set the launcher's API base URL to the deployed https:// URL."
