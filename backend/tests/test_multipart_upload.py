"""
Multipart / resumable upload end-to-end tests.

Covers the mandatory v1.0.0 case "large transfers can resume":
  * initiate a session, upload parts, complete, verify the assembled blob
    by SHA-256 and download it back
  * resume: a session interrupted after some parts continues from
    parts_done (parts are not re-uploaded)
  * hash mismatch at completion is rejected and leaves no registered blob
  * sessions are account-scoped (another account cannot touch them)
"""
import hashlib
import uuid
from types import SimpleNamespace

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


def _sha256(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def test_multipart_upload_complete_and_resume(client):
    # A payload spanning several parts (small part_size for the test).
    part_size = 64 * 1024
    payload = bytes((i * 7 + 13) % 256 for i in range(part_size * 3 + 100))
    digest = _sha256(payload)

    headers = _microsoft_login(client, f"mp-{uuid.uuid4().hex[:8]}")

    r = client.post(
        "/api/v1/blobs/upload/multipart/initiate",
        json={"hash": digest, "size": len(payload), "part_size": part_size},
        headers=headers,
    )
    assert r.status_code == 200, r.text
    session = r.json()
    upload_id = session["upload_id"]
    assert session["part_count"] == 4
    assert session["parts_done"] == []

    # Upload only the first two parts, simulating an interruption.
    for n in (0, 1):
        chunk = payload[n * part_size:(n + 1) * part_size]
        put = client.put(session["parts"][n]["url"], content=chunk, headers=headers)
        assert put.status_code == 200, put.text

    # Completing too early fails with the missing-parts list.
    early = client.post(f"/api/v1/blobs/upload/multipart/{upload_id}/complete",
                        json={"hash": digest}, headers=headers)
    assert early.status_code == 400, early.text
    assert early.json()["detail"]["error"] == "parts_missing"

    # Resume: status reports exactly the parts already uploaded.
    status = client.get(f"/api/v1/blobs/upload/multipart/{upload_id}", headers=headers)
    assert status.status_code == 200
    assert status.json()["parts_done"] == [0, 1]
    assert status.json()["part_count"] == 4

    # Upload the remaining parts and complete.
    for n in (2, 3):
        chunk = payload[n * part_size:(n + 1) * part_size]
        put = client.put(session["parts"][n]["url"], content=chunk, headers=headers)
        assert put.status_code == 200

    done = client.post(f"/api/v1/blobs/upload/multipart/{upload_id}/complete",
                       json={"hash": digest}, headers=headers)
    assert done.status_code == 200, done.text
    assert done.json()["hash"] == digest
    assert done.json()["size"] == len(payload)

    # The assembled blob downloads and hashes correctly.
    dl = client.get(f"/api/v1/blobs/{digest}/download", headers=headers)
    assert dl.status_code == 200, dl.text
    content = client.get(dl.json()["download_url"], headers=headers)
    assert content.status_code == 200
    assert _sha256(content.content) == digest

    # Corrupt payload at completion is rejected: a fresh session whose parts
    # do not match the declared hash must not register a blob.
    bad_payload = b"x" * (part_size * 2)
    bad_hash = _sha256(b"other-content")
    r2 = client.post("/api/v1/blobs/upload/multipart/initiate",
                     json={"hash": bad_hash, "size": len(bad_payload), "part_size": part_size},
                     headers=headers)
    s2 = r2.json()
    for n in range(2):
        client.put(s2["parts"][n]["url"], content=b"corrupt!", headers=headers)
    bad = client.post(f"/api/v1/blobs/upload/multipart/{s2['upload_id']}/complete",
                      json={"hash": bad_hash}, headers=headers)
    assert bad.status_code in (400, 404), bad.text
    exists = client.head(f"/api/v1/blobs/{bad_hash}", headers=headers)
    assert exists.status_code == 404  # corrupt assembly must not register


def test_multipart_sessions_are_account_scoped(client):
    part_size = 64 * 1024
    payload = b"secret" * (part_size // 6)
    digest = _sha256(payload)

    owner = _microsoft_login(client, f"mpown-{uuid.uuid4().hex[:8]}")
    other = _microsoft_login(client, f"mpother-{uuid.uuid4().hex[:8]}")

    r = client.post("/api/v1/blobs/upload/multipart/initiate",
                    json={"hash": digest, "size": len(payload), "part_size": part_size},
                    headers=owner)
    upload_id = r.json()["upload_id"]

    # Another account cannot read the session, upload parts or complete it.
    assert client.get(f"/api/v1/blobs/upload/multipart/{upload_id}", headers=other).status_code == 404
    assert client.put(f"/api/v1/blobs/upload/multipart/{upload_id}/parts/0",
                      content=payload[:100], headers=other).status_code == 404
    assert client.post(f"/api/v1/blobs/upload/multipart/{upload_id}/complete",
                       json={"hash": digest}, headers=other).status_code == 404
