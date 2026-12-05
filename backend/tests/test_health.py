"""Health and root endpoint checks."""


def test_health_endpoint(client):
    response = client.get("/health")
    assert response.status_code == 200
    body = response.json()
    assert body["status"] == "healthy"
    assert body["service"] == "teslalauncher-api"


def test_root_endpoint_reports_version(client):
    response = client.get("/")
    assert response.status_code == 200
    body = response.json()
    assert body["service"] == "TeslaLauncher API"
    assert body["version"] == "1.0.0"
    assert body["health"] == "/health"
