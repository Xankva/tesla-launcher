"""
TeslaLauncher Backend API
Main entry point for the FastAPI application.
"""
from contextlib import asynccontextmanager
from collections import deque
from fastapi import FastAPI
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import JSONResponse
import logging
import time

try:  # threading is a no-op/absent in the single-threaded Worker runtime
    import threading
except Exception:  # pragma: no cover
    threading = None


def _make_lock():
    # The Worker isolate is single-threaded; a real lock can deadlock the
    # Pyodide event loop, so only use one outside Workers.
    from core.worker_runtime import is_worker_runtime

    if threading is not None and not is_worker_runtime():
        return threading.Lock()

    class _NoopLock:
        def __enter__(self):
            return self

        def __exit__(self, *exc):
            return False

    return _NoopLock()

from api.auth import decode_token, router as auth_router
from api.devices import router as devices_router
from api.instances import router as instances_router
from api.sync import router as sync_router
from api.blobs import router as blobs_router
from api.playtime import router as playtime_router
from db.database import init_db, close_db
from core.config import settings
from core.worker_runtime import set_worker_env

# Configure logging
logging.basicConfig(
    level=getattr(logging, settings.LOG_LEVEL.upper()),
    format="%(asctime)s - %(name)s - %(levelname)s - %(message)s"
)
logger = logging.getLogger(__name__)


@asynccontextmanager
async def lifespan(app: FastAPI):
    """Application lifespan manager."""
    # Startup
    logger.info("Starting TeslaLauncher API...")
    init_db()
    logger.info("Database initialized")

    yield

    # Shutdown
    logger.info("Shutting down TeslaLauncher API...")
    close_db()
    logger.info("Database connections closed")


app = FastAPI(
    title="TeslaLauncher API",
    description="Backend API for TeslaLauncher cloud synchronization",
    version="1.0.0",
    lifespan=lifespan,
    docs_url="/docs",
    redoc_url="/redoc",
    openapi_url="/openapi.json"
)

# CORS middleware
app.add_middleware(
    CORSMiddleware,
    allow_origins=settings.CORS_ORIGINS,
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)


class RateLimitMiddleware:
    """In-memory sliding-window rate limiter.

    Buckets are keyed by authenticated account when a valid access token is
    present, otherwise by client IP:

    * authenticated accounts: RATE_LIMIT_AUTHENTICATED_REQUESTS per window
      (sync traffic is bursty, and NAT must not merge devices),
    * unauthenticated auth endpoints (login/register/refresh):
      RATE_LIMIT_REQUESTS per window (brute-force protection),
    * everything else anonymous: RATE_LIMIT_REQUESTS per window.

    Health endpoints are exempt. For multi-process deployments swap the
    in-memory buckets for a shared store (e.g. Redis); the interface is the
    same.
    """

    EXEMPT_PATHS = {"/health", "/", "/docs", "/redoc", "/openapi.json"}
    AUTH_PATH_PREFIX = "/api/v1/auth/"

    def __init__(self, app, requests_per_window: int, window_seconds: int,
                 authenticated_requests_per_window: int | None = None):
        self.app = app
        self.requests_per_window = max(1, requests_per_window)
        self.window_seconds = max(1, window_seconds)
        self.authenticated_requests_per_window = max(
            self.requests_per_window,
            authenticated_requests_per_window if authenticated_requests_per_window is not None else self.requests_per_window,
        )
        self._buckets: dict[str, deque[float]] = {}
        self._lock = _make_lock()

    def _account_subject(self, scope) -> str | None:
        """Return the access-token subject, or None when unauthenticated.

        The token is only used to pick the rate-limit bucket; endpoint auth
        dependencies still validate it. Invalid/expired tokens fall back to
        the IP bucket.
        """
        for name, value in scope.get("headers") or []:
            if name.lower() != b"authorization":
                continue
            try:
                scheme, _, token = value.decode("latin-1").partition(" ")
                if scheme.lower() != "bearer" or not token:
                    return None
                payload = decode_token(token)
                if payload.get("type") != "access":
                    return None
                subject = payload.get("sub")
                return str(subject) if subject else None
            except Exception:
                return None
        return None

    async def __call__(self, scope, receive, send):
        if scope["type"] != "http" or scope.get("path") in self.EXEMPT_PATHS:
            await self.app(scope, receive, send)
            return

        path = scope.get("path", "")
        subject = self._account_subject(scope)
        if subject:
            key = f"user:{subject}"
            limit = self.authenticated_requests_per_window
        else:
            client = scope.get("client")
            client_ip = client[0] if client else "unknown"
            key = f"ip:{client_ip}"
            limit = self.requests_per_window

        now = time.monotonic()

        with self._lock:
            bucket = self._buckets.setdefault(key, deque())
            # Drop entries outside the window.
            cutoff = now - self.window_seconds
            while bucket and bucket[0] < cutoff:
                bucket.popleft()
            if len(bucket) >= limit:
                retry_after = max(1, int(self.window_seconds - (now - bucket[0])))
                response = JSONResponse(
                    status_code=429,
                    content={"detail": "Rate limit exceeded. Retry later.", "retry_after": retry_after},
                    headers={"Retry-After": str(retry_after)},
                )
                await response(scope, receive, send)
                return
            bucket.append(now)

        await self.app(scope, receive, send)


_warned_missing_secret = [False]


class WorkerBindingsMiddleware:
    """Expose Cloudflare bindings (D1/R2/secrets) to the request context."""

    def __init__(self, app):
        self.app = app

    async def __call__(self, scope, receive, send):
        env = scope.get("env") if scope.get("type") in ("http", "websocket") else None
        if env is not None:
            set_worker_env(env)
            jwt_secret = getattr(env, "JWT_SECRET", None)
            if jwt_secret:
                settings.JWT_SECRET = jwt_secret
            elif not settings.JWT_SECRET and not _warned_missing_secret[0]:
                _warned_missing_secret[0] = True
                logger.error("JWT_SECRET is not configured - tokens will not survive across Worker "
                             "isolates. Run: npx wrangler secret put JWT_SECRET")
        await self.app(scope, receive, send)


app.add_middleware(
    RateLimitMiddleware,
    requests_per_window=settings.RATE_LIMIT_REQUESTS,
    window_seconds=settings.RATE_LIMIT_WINDOW,
    authenticated_requests_per_window=settings.RATE_LIMIT_AUTHENTICATED_REQUESTS,
)
app.add_middleware(WorkerBindingsMiddleware)

# Include routers
app.include_router(auth_router, prefix="/api/v1/auth", tags=["Authentication"])
app.include_router(devices_router, prefix="/api/v1/devices", tags=["Devices"])
app.include_router(instances_router, prefix="/api/v1/instances", tags=["Instances"])
app.include_router(sync_router, prefix="/api/v1/sync", tags=["Synchronization"])
app.include_router(blobs_router, prefix="/api/v1/blobs", tags=["Blob Storage"])
app.include_router(playtime_router, prefix="/api/v1/playtime", tags=["Playtime"])


@app.get("/health")
async def health_check():
    """Health check endpoint."""
    return {"status": "healthy", "service": "teslalauncher-api"}


@app.get("/")
async def root():
    """Root endpoint."""
    return {
        "service": "TeslaLauncher API",
        "version": "1.0.0",
        "docs": "/docs",
        "health": "/health"
    }


if __name__ == "__main__":
    import uvicorn
    uvicorn.run(app, host="0.0.0.0", port=8000)