"""Outbound HTTP that works both locally and inside a Cloudflare Worker."""
from __future__ import annotations

from core.worker_runtime import is_worker_runtime


async def http_get(url: str, headers: dict | None = None, timeout: float = 15.0) -> tuple[int, str]:
    """Perform a GET and return (status_code, body_text)."""
    headers = headers or {}
    if is_worker_runtime():
        from workers.fetch import fetch

        response = await fetch(url, headers=headers)
        return int(response.status), await response.text()

    import httpx

    response = httpx.get(url, headers=headers, timeout=timeout)
    return response.status_code, response.text
