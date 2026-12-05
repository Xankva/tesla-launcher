"""
Shared pytest fixtures for TeslaLauncher backend tests.

Environment variables are set BEFORE the application is imported, because
``db.database`` builds its SQLAlchemy engine at import time.
"""
import os
import tempfile
from pathlib import Path

_TMP_DIR = Path(tempfile.mkdtemp(prefix="tesla-launcher-tests-"))

os.environ["DATABASE_URL"] = f"sqlite+aiosqlite:///{_TMP_DIR / 'test.db'}"
os.environ["STORAGE_TYPE"] = "local"
os.environ["STORAGE_PATH"] = str(_TMP_DIR / "storage")
os.environ["JWT_SECRET"] = "test-only-secret-never-use-in-production"
os.environ["LOG_LEVEL"] = "WARNING"
# Tests make far more than 100 requests per minute from one client; lift the
# limiter so the full suite does not trip it (a dedicated limiter test
# exercises the middleware logic itself).
os.environ["RATE_LIMIT_REQUESTS"] = "100000"

import pytest  # noqa: E402
from fastapi.testclient import TestClient  # noqa: E402

from main import app  # noqa: E402  (imported after environment setup)


@pytest.fixture(scope="session")
def client():
    """HTTP client against the real app, with lifespan (DB init) executed."""
    with TestClient(app) as test_client:
        yield test_client
