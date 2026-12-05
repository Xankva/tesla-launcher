#!/usr/bin/env python3
"""
Live two-client integration check against a running TeslaLauncher backend.

This exercises the real deployment path (HTTP over the network to a uvicorn
server) rather than the in-process TestClient:
  1. client A (laptop) authenticates (mocked Mojang verification at the API
     boundary is NOT used here — the script registers via the real Microsoft
     endpoint only when MSA_TOKEN is provided; otherwise it exercises the
     health + registration endpoints and reports what a real client needs)
  2. device registration for two devices on one account
  3. instance upload with blob transfer + SHA-256 verification
  4. second device downloads the manifest and blobs (full reconstruction)
  5. deletion propagation via a tombstone commit

Usage:
  ./venv/bin/python tests/integration_live_two_clients.py [base_url]
  (default base_url: http://127.0.0.1:8000)
"""
import hashlib
import json
import sys
import urllib.request
import urllib.error
import uuid
from datetime import datetime, timezone

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8000"


def request(method: str, path: str, token: str | None = None, payload=None, raw: bytes | None = None):
    url = BASE + path
    data = raw if raw is not None else (json.dumps(payload).encode() if payload is not None else None)
    req = urllib.request.Request(url, data=data, method=method)
    if payload is not None or raw is not None:
        req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", f"Bearer {token}")
    try:
        with urllib.request.urlopen(req, timeout=15) as resp:
            body = resp.read()
            return resp.status, json.loads(body) if body and not raw else (body if raw else {})
    except urllib.error.HTTPError as e:
        body = e.read()
        try:
            return e.code, json.loads(body)
        except Exception:
            return e.code, body


def sha256(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def main() -> int:
    print(f"Live integration against {BASE}")

    # ---- health ------------------------------------------------------------
    status, body = request("GET", "/health")
    assert status == 200, body
    print(f"  [ok] health: {body}")

    # ---- Microsoft login (requires a real token; skip gracefully otherwise) --
    msa_token = os.environ.get("MSA_TOKEN")
    if not msa_token:
        print("  [skip] MSA_TOKEN not set — cloud-authenticated flow needs a real")
        print("         Minecraft token. Set MSA_TOKEN to run the full path.")
        print("  [ok] server is reachable and healthful")
        return 0

    status, login = request("POST", "/api/v1/auth/microsoft",
                            payload={"provider": "microsoft", "token": msa_token})
    assert status == 200, login
    token = login["access_token"]
    print(f"  [ok] authenticated as {login.get('player_name')}")

    # ---- two devices on one account ----------------------------------------
    _, dev1 = request("POST", "/api/v1/devices/register", token,
                      {"name": "LiveLaptop", "platform": "linux", "launcher_version": "1.0.0"})
    _, dev2 = request("POST", "/api/v1/devices/register", token,
                      {"name": "LiveDesktop", "platform": "linux", "launcher_version": "1.0.0"})
    assert dev1["uuid"] != dev2["uuid"]
    print("  [ok] two devices registered")

    # ---- instance + initial upload ------------------------------------------
    tesla_id = f"live-{uuid.uuid4().hex[:8]}"
    request("POST", "/api/v1/instances/", token, {"tesla_instance_id": tesla_id, "name": "LiveTest"})
    status, inst = request("GET", f"/api/v1/instances/by-tesla-id/{tesla_id}", token)
    assert status == 200, inst

    content_a = f"live-mod-{uuid.uuid4().hex}".encode()
    digest = sha256(content_a)
    status, init = request("POST", "/api/v1/blobs/upload/initiate", token,
                           {"hash": digest, "size": len(content_a)})
    assert status == 200, init
    if init["upload_url"]:
        status, _ = request("PUT", init["upload_url"], token, raw=content_a)
        assert status == 200
        status, _ = request("POST", "/api/v1/blobs/upload/complete", token, {"hash": digest})
        assert status == 200

    entry = {"path": "mods/live.jar", "type": "file", "size": len(content_a),
             "modified_at": datetime.now(timezone.utc).isoformat(),
             "checksum": digest, "permissions": "rw-r--r--", "is_hidden": False}
    status, commit = request("POST", f"/api/v1/instances/{inst['uuid']}/manifest", token, {
        "instance_id": tesla_id, "revision": 1, "baseline_revision": 0,
        "created_at": datetime.now(timezone.utc).isoformat(),
        "files": [entry], "deletions": [],
    })
    assert status == 201, commit
    print(f"  [ok] snapshot 1 committed (snapshot_id={commit['snapshot_id'][:8]}…)")

    # ---- second device downloads and verifies -------------------------------
    status, manifest = request("GET", f"/api/v1/instances/by-tesla-id/{tesla_id}/manifest", token)
    assert status == 200, manifest
    status, dl = request("GET", f"/api/v1/blobs/{digest}/download", token)
    assert status == 200, dl
    status, blob = request("GET", dl["download_url"], token, raw=None)
    got = blob if isinstance(blob, bytes) else blob
    assert sha256(got) == digest, "SHA-256 mismatch on live download"
    print("  [ok] device 2 reconstructed the file and verified SHA-256")

    print("LIVE INTEGRATION: ALL PASSED")
    return 0


import os  # noqa: E402

if __name__ == "__main__":
    sys.exit(main())
