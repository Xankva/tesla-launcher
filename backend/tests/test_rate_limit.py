"""
Rate limiting middleware unit test.

The suite-wide limiter is lifted in conftest.py (env is read once at import),
so this test drives the middleware class directly with a stub ASGI app.
"""
import json

from main import RateLimitMiddleware


class _StubApp:
    """Records that it was reached and returns 200."""

    def __init__(self):
        self.reached = 0

    async def __call__(self, scope, receive, send):
        self.reached += 1
        body = json.dumps({"ok": True}).encode()
        await send({"type": "http.response.start", "status": 200,
                    "headers": [(b"content-type", b"application/json"),
                                (b"content-length", str(len(body)).encode())]})
        await send({"type": "http.response.body", "body": body})


def _drive(middleware, path: str, method: str = "GET"):
    import asyncio

    scope = {"type": "http", "method": method, "path": path, "client": ("127.0.0.1", 12345)}
    received = {}

    async def receive():
        return {"type": "http.request"}

    async def send(message):
        if message["type"] == "http.response.start":
            received["status"] = message["status"]
            received["headers"] = {k.decode(): v.decode() for k, v in message.get("headers", [])}

    asyncio.run(middleware(scope, receive, send))
    return received


def test_rate_limit_returns_429_and_exempts_health():
    stub = _StubApp()
    mw = RateLimitMiddleware(stub, requests_per_window=3, window_seconds=60)

    # Health is exempt from the limiter.
    for _ in range(10):
        assert _drive(mw, "/health")["status"] == 200
    assert stub.reached == 10

    # Regular endpoints hit the limit after 3 requests.
    statuses = [_drive(mw, "/api/v1/instances/")["status"] for _ in range(5)]
    assert statuses[:3] == [200, 200, 200]
    assert statuses[3] == 429
    assert statuses[4] == 429

    # The 429 carries Retry-After (headers are lowercased by the stub).
    stub2 = _StubApp()
    mw2 = RateLimitMiddleware(stub2, requests_per_window=1, window_seconds=60)
    _drive(mw2, "/api/v1/devices")
    resp = _drive(mw2, "/api/v1/devices")
    assert resp["status"] == 429
    assert resp["headers"].get("retry-after") is not None

    # Separate clients are limited independently.
    import asyncio

    async def drive_from(ip):
        scope = {"type": "http", "method": "GET", "path": "/api/v1/instances/", "client": (ip, 999)}
        received = {}

        async def receive():
            return {"type": "http.request"}

        async def send(message):
            if message["type"] == "http.response.start":
                received["status"] = message["status"]

        await mw(scope, receive, send)
        return received["status"]

    assert asyncio.run(drive_from("10.0.0.99")) == 200


def _drive_with_token(middleware, token: str | None, ip: str = "127.0.0.1"):
    import asyncio

    headers = []
    if token:
        headers.append((b"authorization", f"Bearer {token}".encode()))

    scope = {
        "type": "http",
        "method": "GET",
        "path": "/api/v1/instances/",
        "client": (ip, 12345),
        "headers": headers,
    }
    received = {}

    async def receive():
        return {"type": "http.request"}

    async def send(message):
        if message["type"] == "http.response.start":
            received["status"] = message["status"]

    asyncio.run(middleware(scope, receive, send))
    return received["status"]


def test_authenticated_clients_get_a_separate_bucket():
    """Sync bursts must not be capped by the anonymous per-IP limit."""
    from api.auth import create_access_token

    stub = _StubApp()
    mw = RateLimitMiddleware(
        stub,
        requests_per_window=2,
        window_seconds=60,
        authenticated_requests_per_window=5,
    )
    token = create_access_token({"sub": "42", "email": "sync@example.com"})

    # Well past the anonymous limit, but within the authenticated budget.
    for _ in range(5):
        assert _drive_with_token(mw, token) == 200
    assert _drive_with_token(mw, token) == 429

    # A different account (same IP/NAT) has its own bucket.
    other = create_access_token({"sub": "43", "email": "other@example.com"})
    assert _drive_with_token(mw, other) == 200

    # Anonymous traffic from the same IP is still held to the tighter limit.
    assert _drive_with_token(mw, None) == 200
    assert _drive_with_token(mw, None) == 200
    assert _drive_with_token(mw, None) == 429
