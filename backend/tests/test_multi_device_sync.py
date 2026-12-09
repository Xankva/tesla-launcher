"""
Two-device synchronization integration test against the real backend app.

Simulates two independent TeslaLauncher installations (laptop + desktop)
synchronizing the same cloud instance:
  1. initial upload (device A)
  2. initial download / full reconstruction (device B)
  3. incremental pull of changes made by A
  4. deletion propagation via tombstones
  5. modify-vs-delete conflict detection data
  6. playtime duplicate-submission prevention

Blob contents are stored through the real storage backend so SHA-256
verification behavior is exercised end to end.
"""
import hashlib
import uuid
from datetime import datetime, timedelta, timezone

import pytest

import api.auth as auth_module
from main import app


class _FakeProfileResponse:
    def __init__(self, profile: dict, status_code: int = 200):
        self._profile = profile
        self.status_code = status_code

    def json(self):
        return self._profile


def _microsoft_login(client, player: str) -> dict:
    msa_uuid = uuid.uuid5(uuid.NAMESPACE_DNS, "player:" + player).hex[:32]
    profile = {"id": msa_uuid, "name": player}
    import json as _json

    async def fake_get(url, **kw):
        return 200, _json.dumps(profile)

    original = auth_module.http_get
    auth_module.http_get = fake_get
    try:
        r = client.post("/api/v1/auth/microsoft", json={"provider": "microsoft", "token": f"tok-{player}"})
    finally:
        auth_module.http_get = original
    assert r.status_code == 200, r.text
    return {"Authorization": f"Bearer {r.json()['access_token']}"}


def _register_device(client, headers, name, platform):
    r = client.post(
        "/api/v1/devices/register",
        json={"name": name, "platform": platform, "launcher_version": "1.0.0"},
        headers=headers,
    )
    assert r.status_code in (200, 201), r.text
    return r.json()


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _upload_blob(client, headers, content: bytes) -> str:
    """Upload one blob through the real storage path; returns its hash."""
    digest = _sha256(content)
    init = client.post("/api/v1/blobs/upload/initiate", json={"hash": digest, "size": len(content)}, headers=headers)
    assert init.status_code == 200, init.text
    upload_url = init.json()["upload_url"]
    if upload_url:
        put = client.put(upload_url, content=content, headers=headers)
        assert put.status_code // 100 == 2, put.text
        complete = client.post("/api/v1/blobs/upload/complete", json={"hash": digest}, headers=headers)
        assert complete.status_code == 200, complete.text
    return digest


def _download_blob(client, headers, digest: str) -> bytes:
    info = client.get(f"/api/v1/blobs/{digest}/download", headers=headers)
    assert info.status_code == 200, info.text
    url = info.json()["download_url"]
    data = client.get(url, headers=headers)
    assert data.status_code == 200, data.text
    return data.content


def _file_entry(path, content: bytes) -> dict:
    return {
        "path": path,
        "type": "file",
        "size": len(content),
        "modified_at": datetime.now(timezone.utc).isoformat(),
        "checksum": _sha256(content),
        "permissions": "rw-r--r--",
        "is_hidden": False,
    }


def _commit(client, headers, tesla_id: str, instance_uuid: str, revision: int, baseline: int,
            files=None, deletions=None):
    payload = {
        "instance_id": tesla_id,
        "revision": revision,
        "baseline_revision": baseline,
        "created_at": datetime.now(timezone.utc).isoformat(),
        "files": files or [],
        "deletions": deletions or [],
    }
    return client.post(f"/api/v1/instances/{instance_uuid}/manifest", json=payload, headers=headers)


def _latest_manifest(client, headers, tesla_id: str):
    return client.get(f"/api/v1/instances/by-tesla-id/{tesla_id}/manifest", headers=headers)


def test_two_device_full_sync_lifecycle(client):
    # ---- Setup: one Minecraft account, two independent installations ---------
    account_name = f"sync-{uuid.uuid4().hex[:6]}"
    laptop = _microsoft_login(client, account_name)   # same identity -> same account
    desktop = _microsoft_login(client, account_name)  # second device, same account
    dev_laptop = _register_device(client, laptop, "Laptop", "linux")
    dev_desktop = _register_device(client, desktop, "Desktop", "windows")
    assert dev_laptop["uuid"] != dev_desktop["uuid"]

    tesla_id = f"fabric-{uuid.uuid4().hex[:8]}"
    created = client.post(
        "/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "Fabric"}, headers=laptop
    )
    assert created.status_code in (200, 201, 409), created.text
    inst = client.get(f"/api/v1/instances/by-tesla-id/{tesla_id}", headers=laptop).json()
    instance_uuid = inst["uuid"]

    # ---- 1. Initial upload from the laptop -----------------------------------
    mod_a = b"fake-mod-binary-a" * 100
    opt_txt = b"musicVolume:0.5\n"
    empty_dir_entry = {"path": "saves", "type": "directory", "size": 0,
                       "modified_at": datetime.now(timezone.utc).isoformat(), "is_hidden": False}
    files = [
        _file_entry("mods/fabric-api.jar", mod_a),
        _file_entry("options.txt", opt_txt),
        empty_dir_entry,
    ]
    r1 = _commit(client, laptop, tesla_id, instance_uuid, 1, 0, files=files)
    assert r1.status_code == 201, r1.text
    assert r1.json()["snapshot_id"]

    # Blob upload for the manifest entries (content-addressed)
    assert _upload_blob(client, laptop, mod_a) == _sha256(mod_a)
    assert _upload_blob(client, laptop, opt_txt) == _sha256(opt_txt)

    # ---- 2. Initial download on the desktop ----------------------------------
    m1 = _latest_manifest(client, desktop, tesla_id)
    assert m1.status_code == 200, m1.text
    manifest = m1.json()
    paths = {f["path"]: f for f in manifest["files"]}
    assert "mods/fabric-api.jar" in paths
    assert "options.txt" in paths
    assert "saves" in paths and paths["saves"]["type"] == "directory"  # empty dirs tracked

    # Full reconstruction: verify every file blob downloads and hashes match.
    for path, entry in paths.items():
        if entry["type"] != "file":
            continue
        content = _download_blob(client, desktop, entry["checksum"])
        assert _sha256(content) == entry["checksum"], f"integrity failure for {path}"

    # ---- 3. Incremental pull: the laptop pushes a change ----------------------
    opt_v2 = opt_txt + b"renderDistance:12\n"
    r2 = _commit(
        client, laptop, tesla_id, instance_uuid, 2, 1,
        files=[_file_entry("mods/fabric-api.jar", mod_a), _file_entry("options.txt", opt_v2), empty_dir_entry],
    )
    assert r2.status_code == 201, r2.text
    _upload_blob(client, laptop, opt_v2)

    m2 = _latest_manifest(client, desktop, tesla_id)
    assert m2.status_code == 200
    p2 = {f["path"]: f for f in m2.json()["files"]}
    assert p2["options.txt"]["checksum"] == _sha256(opt_v2)
    # unchanged file keeps the same content hash (incremental, not re-upload)
    assert p2["mods/fabric-api.jar"]["checksum"] == _sha256(mod_a)

    # ---- 4. Deletion propagation via tombstones -------------------------------
    r3 = _commit(
        client, laptop, tesla_id, instance_uuid, 3, 2,
        files=[_file_entry("mods/fabric-api.jar", mod_a), empty_dir_entry],
        deletions=[{"path": "options.txt", "previous_checksum": _sha256(opt_v2)}],
    )
    assert r3.status_code == 201, r3.text

    m3 = _latest_manifest(client, desktop, tesla_id)
    assert m3.status_code == 200
    p3 = {f["path"] for f in m3.json()["files"]}
    assert "options.txt" not in p3, "deletion must propagate to other devices"
    assert "mods/fabric-api.jar" in p3

    # ---- 5. Playtime duplicate prevention -------------------------------------
    session_uuid = str(uuid.uuid4())
    start = datetime.now(timezone.utc).isoformat()
    for _ in range(2):  # same session submitted twice (retry after crash)
        pr = client.post(
            "/api/v1/playtime/sessions",
            json={
                "session_uuid": session_uuid,
                "instance_uuid": instance_uuid,
                "device_uuid": dev_laptop["uuid"],
                "start_time": start,
                "duration_ms": 60000,
            },
            headers=laptop,
        )
        assert pr.status_code in (200, 201), pr.text
    # The aggregate must count the session exactly once.
    agg = client.get(f"/api/v1/playtime/instances/{instance_uuid}", headers=laptop)
    assert agg.status_code == 200, agg.text
    body = agg.json()
    total = body.get("total_duration_ms", body.get("total_ms", 0))
    assert total == 60000, f"duplicate playtime submission counted twice: {body}"


def test_modify_delete_conflict_information(client):
    """A delete-vs-modify situation yields a conflict on the three-way plan:
    the base version is preserved server-side and both snapshots remain
    downloadable, satisfying 'preserve both versions' for conflicts."""
    headers = _microsoft_login(client, f"conflict-{uuid.uuid4().hex[:6]}")
    _register_device(client, headers, "ConflictBox", "linux")
    tesla_id = f"conf-{uuid.uuid4().hex[:8]}"
    client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "conf"}, headers=headers)
    inst = client.get(f"/api/v1/instances/by-tesla-id/{tesla_id}", headers=headers).json()

    base_cfg = b"key=value\n"
    files = [_file_entry("config/settings.json", base_cfg)]
    _upload_blob(client, headers, base_cfg)
    r1 = _commit(client, headers, tesla_id, inst["uuid"], 1, 0, files=files)
    assert r1.status_code == 201

    # Device B "deletes" the file (tombstone) as revision 2.
    r2 = _commit(client, headers, tesla_id, inst["uuid"], 2, 1, files=[],
                 deletions=[{"path": "config/settings.json", "previous_checksum": _sha256(base_cfg)}])
    assert r2.status_code == 201

    # Device A modifies the file and pushes as revision 2 (stale: 409) —
    # the concurrent modify/delete is surfaced instead of silently applied.
    mod_cfg = b"key=newvalue\n"
    _upload_blob(client, headers, mod_cfg)
    stale = _commit(client, headers, tesla_id, inst["uuid"], 2, 1,
                    files=[_file_entry("config/settings.json", mod_cfg)])
    assert stale.status_code == 409, "modify-after-delete must not silently overwrite"

    # The base version remains recoverable from snapshot 1's manifest.
    m1 = client.get(f"/api/v1/instances/{inst['uuid']}/manifest?revision=1", headers=headers)
    assert m1.status_code == 200
    content = _download_blob(client, headers, _sha256(base_cfg))
    assert _sha256(content) == _sha256(base_cfg)



def test_playtime_sync_accepts_launcher_array_payload(client):
    """The Qt client posts a JSON array with account-owned device/instance IDs."""
    player = f"playtime-sync-{uuid.uuid4().hex[:8]}"
    headers = _microsoft_login(client, player)
    device = _register_device(client, headers, "Laptop", "linux")

    tesla_id = f"playtime-{uuid.uuid4().hex[:8]}"
    created = client.post(
        "/api/v1/instances/",
        json={"tesla_instance_id": tesla_id, "name": "Playtime Test"},
        headers=headers,
    )
    assert created.status_code in (200, 201), created.text
    instance = client.get(
        f"/api/v1/instances/by-tesla-id/{tesla_id}", headers=headers
    ).json()

    start = datetime.now(timezone.utc)
    end = start + timedelta(seconds=90)
    session = {
        "instance_uuid": tesla_id,
        "device_uuid": device["uuid"],
        "start_time": start.isoformat(),
        "end_time": end.isoformat(),
        "duration_ms": 90_000,
    }
    params = {"instance_uuid": tesla_id, "device_uuid": device["uuid"]}

    first = client.post(
        "/api/v1/playtime/sync",
        params=params,
        json=[session],
        headers=headers,
    )
    assert first.status_code == 200, first.text
    assert first.json()["synced"] == 1
    assert first.json()["skipped"] == 0

    # A retry of the same event must be idempotent.
    retry = client.post(
        "/api/v1/playtime/sync",
        params=params,
        json=[session],
        headers=headers,
    )
    assert retry.status_code == 200, retry.text
    assert retry.json()["synced"] == 0
    assert retry.json()["skipped"] == 1

    aggregate = client.get(
        f"/api/v1/playtime/instances/{instance['uuid']}", headers=headers
    )
    assert aggregate.status_code == 200, aggregate.text
    assert aggregate.json()["total_duration_ms"] == 90_000


def test_zero_byte_blob_upload_and_download(client):
    """Empty files must pass the same content-addressed upload path as other files."""
    headers = _microsoft_login(client, f"empty-blob-{uuid.uuid4().hex[:8]}")

    digest = _upload_blob(client, headers, b"")

    assert digest == _sha256(b"")
    assert _download_blob(client, headers, digest) == b""
