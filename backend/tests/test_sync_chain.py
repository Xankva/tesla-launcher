"""
Tests for the git-like synchronization protocol: snapshot chain, optimistic
concurrency (stale baselines), quota enforcement and manifest path safety.

These cover the mandatory v1.0.0 cases:
  #20 concurrent snapshot commits (stale baseline rejection)
  #28 malicious manifest paths
plus storage-quota enforcement and device-attributed snapshot lineage.
"""
import time
import uuid
from types import SimpleNamespace

import pytest
from sqlalchemy import select

from main import app
from core.config import settings
from db.database import get_db
from models.models import Account, Device, Instance, InstanceRevision


class _FakeProfileResponse:
    """Minimal stand-in for httpx.Response from Mojang's profile endpoint."""

    def __init__(self, profile: dict, status_code: int = 200):
        self._profile = profile
        self.status_code = status_code

    def json(self):
        return self._profile


def _register_account(client, unique: str, monkeypatch=None) -> dict:
    """Create a Microsoft-backed account (mocked Mojang verification) and
    return its auth headers. Sync endpoints require Microsoft accounts."""
    msa_uuid = uuid.uuid5(uuid.NAMESPACE_DNS, unique).hex[:32]
    profile = {"id": msa_uuid, "name": unique}

    import api.auth as auth_module

    async def fake_get(url, **kwargs):
        assert "minecraftservices.com" in url
        return (profile and 200), __import__("json").dumps(profile)

    original = auth_module.http_get
    auth_module.http_get = fake_get
    try:
        r = client.post(
            "/api/v1/auth/microsoft",
            json={"provider": "microsoft", "token": f"test-token-{unique}"},
        )
    finally:
        auth_module.http_get = original
    assert r.status_code == 200, r.text
    token = r.json()["access_token"]
    return {"Authorization": f"Bearer {token}"}


def _register_device(client, headers: dict, name: str) -> dict:
    r = client.post(
        "/api/v1/devices/register",
        json={"name": name, "platform": "linux", "launcher_version": "1.0.0"},
        headers=headers,
    )
    assert r.status_code in (200, 201), r.text
    return r.json()


def _create_instance(client, headers: dict, tesla_id: str) -> dict:
    r = client.post(
        "/api/v1/instances/",
        json={"tesla_instance_id": tesla_id, "name": tesla_id},
        headers=headers,
    )
    assert r.status_code in (200, 201, 409), r.text
    if r.status_code == 409:
        r = client.get(f"/api/v1/instances/by-tesla-id/{tesla_id}", headers=headers)
        assert r.status_code == 200, r.text
    return r.json()


def _manifest_payload(tesla_id: str, revision: int, baseline: int, files=None, deletions=None) -> dict:
    from datetime import datetime, timezone
    return {
        "instance_id": tesla_id,
        "revision": revision,
        "baseline_revision": baseline,
        "created_at": datetime.now(timezone.utc).isoformat(),
        "files": files or [],
        "deletions": deletions or [],
    }


def test_snapshot_chain_records_parent_and_generation(client):
    headers = _register_account(client, f"chain-{uuid.uuid4().hex[:8]}")
    _register_device(client, headers, "chain-device")
    inst = _create_instance(client, headers, f"chain-{uuid.uuid4().hex[:8]}")

    # Revision 1
    r1 = client.post(
        f"/api/v1/instances/{inst['uuid']}/manifest",
        json=_manifest_payload(inst["tesla_instance_id"], 1, 0),
        headers=headers,
    )
    assert r1.status_code == 201, r1.text
    body1 = r1.json()
    assert body1["snapshot_id"], "v2 response must include a snapshot_id"
    assert body1["generation"] == 1

    # Revision 2 derives from revision 1's snapshot chain
    r2 = client.post(
        f"/api/v1/instances/{inst['uuid']}/manifest",
        json=_manifest_payload(inst["tesla_instance_id"], 2, 1),
        headers=headers,
    )
    assert r2.status_code == 201, r2.text
    body2 = r2.json()
    assert body2["parent_revision"] == 1
    assert body2["generation"] == 2
    assert body2["snapshot_id"] != body1["snapshot_id"]

    # The revision list exposes the chain
    rlist = client.get(f"/api/v1/instances/{inst['uuid']}/revisions", headers=headers)
    assert rlist.status_code == 200
    revisions = rlist.json() if isinstance(rlist.json(), list) else rlist.json().get("revisions", [])
    revisions_sorted = sorted(revisions, key=lambda x: x["revision"])
    assert len(revisions_sorted) >= 2


def test_stale_baseline_rejected_with_409(client):
    """Concurrent commits: a device that planned against revision N must be
    rejected once another device committed N+1 (optimistic concurrency)."""
    headers = _register_account(client, f"stale-{uuid.uuid4().hex[:8]}")
    _register_device(client, headers, "device-a")
    inst = _create_instance(client, headers, f"stale-{uuid.uuid4().hex[:8]}")

    # Device A commits revision 1 (baseline 0).
    r1 = client.post(
        f"/api/v1/instances/{inst['uuid']}/manifest",
        json=_manifest_payload(inst["tesla_instance_id"], 1, 0),
        headers=headers,
    )
    assert r1.status_code == 201, r1.text

    # Device B simulated by the same account: commits revision 2 (baseline 1).
    r2 = client.post(
        f"/api/v1/instances/{inst['uuid']}/manifest",
        json=_manifest_payload(inst["tesla_instance_id"], 2, 1),
        headers=headers,
    )
    assert r2.status_code == 201, r2.text

    # Device A now retries its stale push: planned revision 2 against
    # baseline 1, but revision 2 already exists (committed by B).
    stale = client.post(
        f"/api/v1/instances/{inst['uuid']}/manifest",
        json=_manifest_payload(inst["tesla_instance_id"], 2, 1),
        headers=headers,
    )
    assert stale.status_code == 409, stale.text
    detail = stale.json()["detail"]
    assert detail == f"Revision mismatch: expected {3}, got {2}"


def test_tombstone_deletions_roundtrip(client):
    headers = _register_account(client, f"tomb-{uuid.uuid4().hex[:8]}")
    _register_device(client, headers, "tomb-device")
    inst = _create_instance(client, headers, f"tomb-{uuid.uuid4().hex[:8]}")

    files = [
        {
            "path": "options.txt",
            "type": "file",
            "size": 10,
            "modified_at": "2026-12-05T00:00:00Z",
            "checksum": "a" * 64,
            "is_hidden": False,
        }
    ]
    r1 = client.post(
        f"/api/v1/instances/{inst['uuid']}/manifest",
        json=_manifest_payload(inst["tesla_instance_id"], 1, 0, files=files),
        headers=headers,
    )
    assert r1.status_code == 201, r1.text

    # Commit revision 2 without options.txt but with a tombstone.
    deletions = [{"path": "options.txt", "previous_checksum": "a" * 64}]
    r2 = client.post(
        f"/api/v1/instances/{inst['uuid']}/manifest",
        json=_manifest_payload(inst["tesla_instance_id"], 2, 1, files=[], deletions=deletions),
        headers=headers,
    )
    assert r2.status_code == 201, r2.text
    assert r2.json()["deletions"][0]["path"] == "options.txt"

    # The latest manifest must no longer contain the deleted file.
    r3 = client.get(
        f"/api/v1/instances/by-tesla-id/{inst['tesla_instance_id']}/manifest",
        headers=headers,
    )
    assert r3.status_code == 200
    paths = [f["path"] for f in r3.json()["files"]]
    assert "options.txt" not in paths


def test_malicious_manifest_paths_rejected(client):
    """Path traversal, absolute paths and backslash paths must be rejected."""
    headers = _register_account(client, f"evil-{uuid.uuid4().hex[:8]}")
    _register_device(client, headers, "evil-device")
    inst = _create_instance(client, headers, f"evil-{uuid.uuid4().hex[:8]}")

    bad_paths = [
        "../../etc/passwd",
        "/etc/passwd",
        "mods/../../secrets.txt",
        "C:\\Users\\victim\\secrets.txt",
        "config/..\\windows\\system32",
        "..",
        "a/../b",
    ]
    for bad in bad_paths:
        payload = _manifest_payload(
            inst["tesla_instance_id"], 1, 0,
            files=[{
                "path": bad,
                "type": "file",
                "size": 1,
                "modified_at": "2026-12-05T00:00:00Z",
                "checksum": "b" * 64,
                "is_hidden": False,
            }],
        )
        r = client.post(f"/api/v1/instances/{inst['uuid']}/manifest", json=payload, headers=headers)
        assert r.status_code == 422, f"path {bad!r} should be rejected, got {r.status_code}: {r.text}"


def test_storage_quota_enforced(client, monkeypatch):
    """Uploads beyond the account quota are refused with 413."""
    monkeypatch.setattr(settings, "STORAGE_QUOTA_BYTES", 100)

    headers = _register_account(client, f"quota-{uuid.uuid4().hex[:8]}")
    _register_device(client, headers, "quota-device")

    # A blob larger than the tiny quota.
    big_hash = "e" * 64
    r = client.post(
        "/api/v1/blobs/upload/initiate",
        json={"hash": big_hash, "size": 1000},
        headers=headers,
    )
    assert r.status_code == 413, r.text
    assert r.json()["detail"]["error"] == "storage_quota_exceeded"

    # A blob within the quota initiates fine.
    ok_hash = "f" * 64
    r2 = client.post(
        "/api/v1/blobs/upload/initiate",
        json={"hash": ok_hash, "size": 50},
        headers=headers,
    )
    assert r2.status_code == 200, r2.text


def test_instance_list_reports_storage_bytes(client):
    headers = _register_account(client, f"storage-{uuid.uuid4().hex[:8]}")
    _register_device(client, headers, "storage-device")
    inst = _create_instance(client, headers, f"storage-{uuid.uuid4().hex[:8]}")

    files = [
        {"path": "mods/a.jar", "type": "file", "size": 100, "modified_at": "2026-12-05T00:00:00Z", "checksum": "c" * 64, "is_hidden": False},
        {"path": "config", "type": "directory", "size": 0, "modified_at": "2026-12-05T00:00:00Z", "is_hidden": False},
    ]
    r = client.post(
        f"/api/v1/instances/{inst['uuid']}/manifest",
        json=_manifest_payload(inst["tesla_instance_id"], 1, 0, files=files),
        headers=headers,
    )
    assert r.status_code == 201, r.text

    listing = client.get("/api/v1/instances/", headers=headers)
    assert listing.status_code == 200
    found = [i for i in listing.json()["instances"] if i["uuid"] == inst["uuid"]]
    assert found, listing.text
    assert found[0]["latest_revision"] == 1
    assert found[0]["storage_bytes"] == 100
    assert found[0]["synced"] is True
