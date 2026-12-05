"""Runtime helpers for running the backend inside a Cloudflare Python Worker.

In a Worker there is no process-wide environment: bindings (D1, R2, secrets)
arrive with each request in the ASGI scope under ``scope["env"]``. A context
variable carries them to the database and storage layers.
"""
from __future__ import annotations

import contextvars
import os
from typing import Any, Optional

_worker_env: contextvars.ContextVar[Optional[Any]] = contextvars.ContextVar("worker_env", default=None)


def is_worker_runtime() -> bool:
    """True when executing inside the Cloudflare Workers Python runtime."""
    if os.environ.get("WORKER_RUNTIME") == "1":
        return True
    try:
        import js  # noqa: F401  (only importable inside Pyodide/Workers)
        return True
    except Exception:
        return False


def set_worker_env(env: Any) -> None:
    _worker_env.set(env)


def get_worker_env() -> Optional[Any]:
    return _worker_env.get()


def get_binding(name: str) -> Optional[Any]:
    """Return an environment binding (D1/R2/secret) or None outside Workers."""
    env = _worker_env.get()
    if env is None:
        return None
    return getattr(env, name, None)
