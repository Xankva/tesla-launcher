"""Identity, session, and revision-consistency guarantees.

Covers:
  * one Microsoft identity -> one cloud account, independent of device
  * stable per-installation device identity (same hostname twice)
  * refresh-token rotation, reuse detection and logout revocation
  * account-scoped cloud instance IDs
  * manifest persistence failure must not publish a revision
  * idempotent commit retries
"""
import json
import uuid
from datetime import datetime, timezone

import api.auth as auth_module


# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------

def _microsoft_login(client, player: str) -> dict:
    msa_uuid = uuid.uuid5(uuid.NAMESPACE_DNS, "player:" + player).hex[:32]
    profile = {"id": msa_uuid, "name": player}

    async def fake_get(url, **kw):
        return 200, json.dumps(profile)

    original = auth_module.http_get
    auth_module.http_get = fake_get
    try:
        r = client.post("/api/v1/auth/microsoft", json={"provider": "microsoft", "token": f"tok-{player}"})
    finally:
        auth_module.http_get = original
    assert r.status_code == 200, r.text
    body = r.json()
    return {
        "headers": {"Authorization": f"Bearer {body['access_token']}"},
        "body": body,
    }


def _register_device(client, headers, name, platform, installation_id=None):
    payload = {"name": name, "platform": platform, "launcher_version": "1.0.0"}
    if installation_id is not None:
        payload["installation_id"] = installation_id
    return client.post("/api/v1/devices/register", json=payload, headers=headers)


def _commit(client, headers, tesla_id, instance_uuid, revision, baseline, files=None, created_at=None):
    payload = {
        "instance_id": tesla_id,
        "revision": revision,
        "baseline_revision": baseline,
        "created_at": (created_at or datetime.now(timezone.utc)).isoformat(),
        "files": files or [],
        "deletions": [],
    }
    return client.post(f"/api/v1/instances/{instance_uuid}/manifest", json=payload, headers=headers)


def _entry(path, content):
    import hashlib
    return {
        "path": path,
        "type": "file",
        "size": len(content),
        "modified_at": datetime.now(timezone.utc).isoformat(),
        "checksum": hashlib.sha256(content).hexdigest(),
        "permissions": "rw-r--r--",
        "is_hidden": False,
    }


# ---------------------------------------------------------------------------
# account identity
# ---------------------------------------------------------------------------

def test_same_microsoft_identity_is_one_cloud_account(client):
    first = _microsoft_login(client, "same-player")
    second = _microsoft_login(client, "same-player")
    assert first["body"]["uuid"] == second["body"]["uuid"]
    assert first["body"]["id"] == second["body"]["id"]


def test_different_microsoft_identities_are_different_accounts(client):
    a = _microsoft_login(client, "player-a")
    b = _microsoft_login(client, "player-b")
    assert a["body"]["uuid"] != b["body"]["uuid"]


# ---------------------------------------------------------------------------
# device installation identity
# ---------------------------------------------------------------------------

def test_same_installation_reuses_device_row(client):
    login = _microsoft_login(client, "dev-reuse")
    headers = login["headers"]
    install = str(uuid.uuid4())
    first = _register_device(client, headers, "Workstation", "linux", install)
    second = _register_device(client, headers, "Workstation", "linux", install)
    assert first.status_code in (200, 201), first.text
    assert second.status_code in (200, 201), second.text
    assert first.json()["uuid"] == second.json()["uuid"]


def test_two_installations_with_same_hostname_are_distinct(client):
    login = _microsoft_login(client, "dev-distinct")
    headers = login["headers"]
    a = _register_device(client, headers, "Workstation", "linux", str(uuid.uuid4()))
    b = _register_device(client, headers, "Workstation", "linux", str(uuid.uuid4()))
    assert a.status_code in (200, 201), a.text
    assert b.status_code in (200, 201), b.text
    assert a.json()["uuid"] != b.json()["uuid"]


def test_installation_ids_unique_within_account(client):
    headers_a = _microsoft_login(client, "dev-owner-a")["headers"]
    headers_b = _microsoft_login(client, "dev-owner-b")["headers"]
    install = str(uuid.uuid4())
    a = _register_device(client, headers_a, "PC", "linux", install)
    b = _register_device(client, headers_b, "PC", "linux", install)
    assert a.status_code in (200, 201), a.text
    assert b.status_code in (200, 201), b.text
    # Same installation id but different account -> independent rows.
    assert a.json()["uuid"] != b.json()["uuid"]


def test_revoked_device_cannot_heartbeat(client):
    headers = _microsoft_login(client, "dev-revoke")["headers"]
    device = _register_device(client, headers, "Rig", "linux", str(uuid.uuid4())).json()
    assert client.delete(f"/api/v1/devices/{device['uuid']}", headers=headers).status_code == 204
    hb = client.post(f"/api/v1/devices/{device['uuid']}/heartbeat", headers=headers)
    assert hb.status_code == 403


def test_device_online_status_requires_fresh_heartbeat(client):
    headers = _microsoft_login(client, "dev-online")["headers"]
    device = _register_device(client, headers, "Rig2", "linux", str(uuid.uuid4())).json()
    assert device["status"] == "online"
    # A heartbeat keeps it online; the backend derives the rest from freshness.
    assert client.post(f"/api/v1/devices/{device['uuid']}/heartbeat", headers=headers).status_code == 200
    listed = client.get("/api/v1/devices/", headers=headers).json()["devices"]
    assert any(d["uuid"] == device["uuid"] and d["status"] == "online" for d in listed)


# ---------------------------------------------------------------------------
# refresh token rotation / reuse / revocation
# ---------------------------------------------------------------------------

def test_refresh_rotates_and_detects_reuse(client):
    login = _microsoft_login(client, "session-rotation")
    original_refresh = login["body"]["refresh_token"]

    first = client.post("/api/v1/auth/refresh", json={"refresh_token": original_refresh})
    assert first.status_code == 200, first.text
    rotated_refresh = first.json()["refresh_token"]
    assert rotated_refresh != original_refresh

    # Replaying the consumed token is treated as theft...
    replay = client.post("/api/v1/auth/refresh", json={"refresh_token": original_refresh})
    assert replay.status_code == 401

    # ...and revokes the whole family, including the rotated successor.
    successor = client.post("/api/v1/auth/refresh", json={"refresh_token": rotated_refresh})
    assert successor.status_code == 401


def test_logout_revokes_refresh_family(client):
    login = _microsoft_login(client, "session-logout")
    headers = login["headers"]
    refresh = login["body"]["refresh_token"]

    rotated = client.post("/api/v1/auth/refresh", json={"refresh_token": refresh})
    assert rotated.status_code == 200, rotated.text
    current_refresh = rotated.json()["refresh_token"]

    out = client.post("/api/v1/auth/logout", json={"refresh_token": current_refresh}, headers=headers)
    assert out.status_code == 200, out.text

    after = client.post("/api/v1/auth/refresh", json={"refresh_token": current_refresh})
    assert after.status_code == 401


def test_refresh_rejects_unknown_token(client):
    # A structurally valid refresh token that was never issued is rejected.
    forged = auth_module.create_refresh_token({"sub": "1", "jti": str(uuid.uuid4()), "fid": str(uuid.uuid4())})
    r = client.post("/api/v1/auth/refresh", json={"refresh_token": forged})
    assert r.status_code == 401


# ---------------------------------------------------------------------------
# instance identity is account-scoped
# ---------------------------------------------------------------------------

def test_instance_ids_unique_per_account_not_globally(client):
    headers_a = _microsoft_login(client, "inst-owner-a")["headers"]
    headers_b = _microsoft_login(client, "inst-owner-b")["headers"]
    tesla_id = f"shared-name-{uuid.uuid4().hex[:6]}"

    a = client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "Mine"}, headers=headers_a)
    b = client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "Mine"}, headers=headers_b)
    assert a.status_code == 201, a.text
    assert b.status_code == 201, b.text
    assert a.json()["uuid"] != b.json()["uuid"]

    # The same account cannot create a duplicate.
    dup = client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "Mine"}, headers=headers_a)
    assert dup.status_code == 409


# ---------------------------------------------------------------------------
# revision consistency
# ---------------------------------------------------------------------------

class _FailingStorage:
    async def exists(self, hash):
        return False, None

    async def initiate_upload(self, hash, size):
        raise RuntimeError("storage unavailable")

    async def complete_upload(self, hash, size):
        raise RuntimeError("storage unavailable")


def test_manifest_storage_failure_does_not_publish_revision(client, monkeypatch):
    headers = _microsoft_login(client, "manifest-storage")["headers"]
    tesla_id = f"storage-{uuid.uuid4().hex[:6]}"
    created = client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "S"}, headers=headers)
    assert created.status_code == 201, created.text
    instance_uuid = created.json()["uuid"]

    import api.blobs as blobs_module
    monkeypatch.setattr(blobs_module, "get_storage_backend", lambda: _FailingStorage())

    response = _commit(client, headers, tesla_id, instance_uuid, 1, 0, files=[_entry("a.txt", b"a")])
    assert response.status_code == 502, response.text

    # Nothing was published: no revision, latest_revision still 0.
    inst = client.get(f"/api/v1/instances/{instance_uuid}", headers=headers).json()
    assert inst["latest_revision"] == 0
    revisions = client.get(f"/api/v1/instances/{instance_uuid}/revisions", headers=headers).json()
    assert revisions == []


def test_manifest_commit_retry_is_idempotent(client):
    headers = _microsoft_login(client, "manifest-idempotent")["headers"]
    tesla_id = f"idem-{uuid.uuid4().hex[:6]}"
    created = client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "I"}, headers=headers)
    instance_uuid = created.json()["uuid"]

    stamp = datetime.now(timezone.utc)
    files = [_entry("pack.json", b"{}")]
    first = _commit(client, headers, tesla_id, instance_uuid, 1, 0, files=files, created_at=stamp)
    assert first.status_code == 201, first.text

    # Same request re-sent (e.g. lost response) must not create revision 2.
    retry = _commit(client, headers, tesla_id, instance_uuid, 1, 0, files=files, created_at=stamp)
    assert retry.status_code == 201, retry.text
    assert retry.json()["revision"] == 1

    revisions = client.get(f"/api/v1/instances/{instance_uuid}/revisions", headers=headers).json()
    assert len(revisions) == 1
    inst = client.get(f"/api/v1/instances/{instance_uuid}", headers=headers).json()
    assert inst["latest_revision"] == 1


def test_stale_baseline_rejected(client):
    headers = _microsoft_login(client, "manifest-stale")["headers"]
    tesla_id = f"stale-{uuid.uuid4().hex[:6]}"
    created = client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "St"}, headers=headers)
    instance_uuid = created.json()["uuid"]

    assert _commit(client, headers, tesla_id, instance_uuid, 1, 0, files=[_entry("a", b"1")]).status_code == 201
    # Planning against baseline 0 while revision 1 exists -> stale.
    stale = _commit(client, headers, tesla_id, instance_uuid, 2, 0, files=[_entry("a", b"2")])
    assert stale.status_code == 409
    assert stale.json()["detail"]["error"] == "stale_baseline"


def test_manifest_download_serves_committed_revision(client):
    headers = _microsoft_login(client, "manifest-download")["headers"]
    tesla_id = f"dl-{uuid.uuid4().hex[:6]}"
    created = client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "D"}, headers=headers)
    instance_uuid = created.json()["uuid"]

    files = [_entry("mods/x.jar", b"mod")]
    assert _commit(client, headers, tesla_id, instance_uuid, 1, 0, files=files).status_code == 201

    got = client.get(f"/api/v1/instances/by-tesla-id/{tesla_id}/manifest", headers=headers)
    assert got.status_code == 200, got.text
    body = got.json()
    assert body["revision"] == 1
    assert body["files"][0]["path"] == "mods/x.jar"
    assert body["snapshot_id"]


# ---------------------------------------------------------------------------
# playtime uses the stable cloud identity
# ---------------------------------------------------------------------------

def test_playtime_sync_accepts_tesla_id_and_deduplicates(client):
    from datetime import timedelta

    headers = _microsoft_login(client, "playtime-user")["headers"]
    device = _register_device(client, headers, "PT", "linux", str(uuid.uuid4())).json()
    tesla_id = f"pt-{uuid.uuid4().hex[:6]}"
    created = client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "PT"}, headers=headers)
    assert created.status_code == 201, created.text

    start = datetime.now(timezone.utc)
    session = {
        "instance_uuid": tesla_id,  # stable cloud ID, not the backend UUID
        "device_uuid": device["uuid"],
        "start_time": start.isoformat(),
        "end_time": (start + timedelta(minutes=5)).isoformat(),
        "duration_ms": 300000,
    }
    query = f"instance_uuid={tesla_id}&device_uuid={device['uuid']}"
    for _ in range(2):  # retry after an interrupted response
        r = client.post(f"/api/v1/playtime/sync?{query}", json=[session], headers=headers)
        assert r.status_code == 200, r.text

    agg = client.get(f"/api/v1/playtime/instances/{tesla_id}", headers=headers)
    assert agg.status_code == 200, agg.text
    assert agg.json()["total_duration_ms"] == 300000


def test_playtime_rejects_negative_duration(client):
    headers = _microsoft_login(client, "playtime-neg")["headers"]
    device = _register_device(client, headers, "PTN", "linux", str(uuid.uuid4())).json()
    tesla_id = f"ptn-{uuid.uuid4().hex[:6]}"
    client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": "PTN"}, headers=headers)
    start = datetime.now(timezone.utc)
    r = client.post(
        f"/api/v1/playtime/sync?instance_uuid={tesla_id}&device_uuid={device['uuid']}",
        json=[{
            "instance_uuid": tesla_id,
            "device_uuid": device["uuid"],
            "start_time": start.isoformat(),
            "duration_ms": -5,
        }],
        headers=headers,
    )
    assert r.status_code == 422


def _new_instance(client, headers, prefix):
    tesla_id = f"{prefix}-{uuid.uuid4().hex[:6]}"
    created = client.post("/api/v1/instances/", json={"tesla_instance_id": tesla_id, "name": prefix}, headers=headers)
    assert created.status_code == 201, created.text
    return tesla_id, created.json()["uuid"]


def test_delete_revision_rules(client):
    headers = _microsoft_login(client, "revision-delete")["headers"]
    tesla_id, instance_uuid = _new_instance(client, headers, "revdel")

    created_at = datetime.now(timezone.utc)
    for revision in (1, 2, 3):
        r = _commit(client, headers, tesla_id, instance_uuid, revision, revision - 1,
                    files=[_entry("file.txt", f"v{revision}".encode())], created_at=created_at)
        assert r.status_code == 201, r.text

    base = f"/api/v1/instances/{instance_uuid}/revisions"
    # The latest revision is never deletable.
    assert client.delete(f"{base}/3", headers=headers).status_code == 409
    # A revision that has children needs explicit force.
    assert client.delete(f"{base}/2", headers=headers).status_code == 409
    assert client.delete(f"{base}/2?force=true", headers=headers).status_code == 204

    revisions = client.get(base, headers=headers).json()
    assert [r["revision"] for r in revisions] == [3, 1]
    # The surviving latest snapshot is still complete and downloadable.
    manifest = client.get(f"/api/v1/instances/{instance_uuid}/manifest?revision=3", headers=headers)
    assert manifest.status_code == 200, manifest.text
    assert manifest.json()["files"][0]["path"] == "file.txt"


def test_manifest_blob_missing_returns_404(client):
    from pathlib import Path
    from core.config import settings

    headers = _microsoft_login(client, "missing-manifest")["headers"]
    tesla_id, instance_uuid = _new_instance(client, headers, "missman")
    assert _commit(client, headers, tesla_id, instance_uuid, 1, 0, files=[_entry("a.txt", b"a")]).status_code == 201

    revisions = client.get(f"/api/v1/instances/{instance_uuid}/revisions", headers=headers).json()
    manifest_hash = revisions[0]["manifest_hash"]
    stored = Path(settings.STORAGE_PATH) / manifest_hash[:2] / manifest_hash
    assert stored.exists()
    stored.unlink()

    response = client.get(f"/api/v1/instances/{instance_uuid}/manifest?revision=1", headers=headers)
    assert response.status_code == 404
