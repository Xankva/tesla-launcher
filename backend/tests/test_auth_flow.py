"""End-to-end authentication flow: register, login, refresh, /me."""
import uuid

TEST_PASSWORD = "correct-horse-battery"


def _unique_email() -> str:
    return f"ci-{uuid.uuid4().hex[:10]}@example.com"


def _register(client, email):
    return client.post(
        "/api/v1/auth/register",
        json={"email": email, "password": TEST_PASSWORD},
    )


def _login(client, email, password=TEST_PASSWORD):
    return client.post(
        "/api/v1/auth/login",
        json={"email": email, "password": password},
    )


def test_register_new_account(client):
    response = _register(client, _unique_email())
    assert response.status_code == 201
    body = response.json()
    assert body["email"].endswith("@example.com")
    assert body["email_verified"] is False
    assert "uuid" in body


def test_register_rejects_duplicate_email(client):
    email = _unique_email()
    assert _register(client, email).status_code == 201
    assert _register(client, email).status_code == 400


def test_register_rejects_short_password(client):
    response = client.post(
        "/api/v1/auth/register",
        json={"email": _unique_email(), "password": "short"},
    )
    assert response.status_code == 422


def test_login_returns_tokens(client):
    email = _unique_email()
    _register(client, email)
    response = _login(client, email)
    assert response.status_code == 200
    body = response.json()
    assert body["access_token"]
    assert body["refresh_token"]
    assert body["token_type"] == "bearer"
    assert body["expires_in"] > 0


def test_login_rejects_wrong_password(client):
    email = _unique_email()
    _register(client, email)
    response = _login(client, email, password="definitely-not-the-password")
    assert response.status_code == 401


def test_login_rejects_unknown_email(client):
    response = _login(client, _unique_email())
    assert response.status_code == 401


def test_me_requires_authentication(client):
    response = client.get("/api/v1/auth/me")
    assert response.status_code == 401


def test_me_returns_account_for_valid_token(client):
    email = _unique_email()
    _register(client, email)
    tokens = _login(client, email).json()
    response = client.get(
        "/api/v1/auth/me",
        headers={"Authorization": f"Bearer {tokens['access_token']}"},
    )
    assert response.status_code == 200
    assert response.json()["email"] == email


def test_me_rejects_tampered_token(client):
    email = _unique_email()
    _register(client, email)
    tokens = _login(client, email).json()
    forged = tokens["access_token"][:-4] + "AAAA"
    response = client.get(
        "/api/v1/auth/me",
        headers={"Authorization": f"Bearer {forged}"},
    )
    assert response.status_code == 401


def test_refresh_issues_new_tokens(client):
    email = _unique_email()
    _register(client, email)
    tokens = _login(client, email).json()
    response = client.post(
        "/api/v1/auth/refresh",
        json={"refresh_token": tokens["refresh_token"]},
    )
    assert response.status_code == 200
    body = response.json()
    assert body["access_token"]
    assert body["refresh_token"]
    assert body["token_type"] == "bearer"


def test_refresh_rejects_access_token(client):
    email = _unique_email()
    _register(client, email)
    tokens = _login(client, email).json()
    response = client.post(
        "/api/v1/auth/refresh",
        json={"refresh_token": tokens["access_token"]},
    )
    assert response.status_code == 401
