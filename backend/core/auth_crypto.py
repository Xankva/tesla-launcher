"""Pure-Python JWT (HS256) and password hashing.

The Worker runtime cannot load the native extensions used by ``python-jose``
(cryptography), ``passlib`` (bcrypt) or ``argon2-cffi``. These implementations
use only the standard library. Tokens are standard HS256 JWTs and remain
compatible with tokens produced by python-jose for the same secret.
"""
from __future__ import annotations

import base64
import hashlib
import hmac
import json
import secrets
from datetime import datetime, timezone
from typing import Any, Optional

# 100k is the maximum the Cloudflare Workers WebCrypto PBKDF2 implementation
# accepts; keeping one constant makes hashes portable between server and Worker.
PBKDF2_ITERATIONS = 100_000
PBKDF2_PREFIX = "pbkdf2_sha256"


class JWTError(Exception):
    """Raised when a token cannot be decoded or verified."""


def _b64url_encode(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def _b64url_decode(data: str) -> bytes:
    padding = "=" * (-len(data) % 4)
    return base64.urlsafe_b64decode(data + padding)


def _json_default(value: Any) -> Any:
    if isinstance(value, datetime):
        if value.tzinfo is None:
            value = value.replace(tzinfo=timezone.utc)
        return int(value.timestamp())
    raise TypeError(f"Object of type {type(value).__name__} is not JSON serializable")


def jwt_encode(payload: dict, secret: str, algorithm: str = "HS256") -> str:
    if algorithm != "HS256":
        raise JWTError(f"Unsupported JWT algorithm: {algorithm}")
    header = {"alg": "HS256", "typ": "JWT"}
    segments = [
        _b64url_encode(json.dumps(header, separators=(",", ":")).encode()),
        _b64url_encode(json.dumps(payload, separators=(",", ":"), default=_json_default).encode()),
    ]
    signing_input = ".".join(segments).encode("ascii")
    signature = hmac.new(secret.encode(), signing_input, hashlib.sha256).digest()
    segments.append(_b64url_encode(signature))
    return ".".join(segments)


def jwt_decode(token: str, secret: str, algorithms: Optional[list[str]] = None) -> dict:
    if algorithms is not None and "HS256" not in algorithms:
        raise JWTError("Unsupported JWT algorithm")
    try:
        header_b64, payload_b64, signature_b64 = token.split(".")
    except ValueError:
        raise JWTError("Not enough segments")

    signing_input = f"{header_b64}.{payload_b64}".encode("ascii")
    expected = hmac.new(secret.encode(), signing_input, hashlib.sha256).digest()
    try:
        signature = _b64url_decode(signature_b64)
        header = json.loads(_b64url_decode(header_b64))
        payload = json.loads(_b64url_decode(payload_b64))
    except Exception:
        raise JWTError("Invalid token")

    if header.get("alg") != "HS256":
        raise JWTError("Unsupported JWT algorithm")
    if not hmac.compare_digest(expected, signature):
        raise JWTError("Signature verification failed")

    exp = payload.get("exp")
    if exp is not None and datetime.now(tz=timezone.utc).timestamp() > float(exp):
        raise JWTError("Signature has expired")
    return payload


def _pbkdf2_sha256(password: bytes, salt: bytes, iterations: int) -> bytes:
    """PBKDF2-HMAC-SHA256, falling back to a pure-Python implementation.

    Pyodide's hashlib does not expose ``pbkdf2_hmac``; the fallback is slower
    but only runs on login/registration.
    """
    try:
        return hashlib.pbkdf2_hmac("sha256", password, salt, iterations)
    except AttributeError:
        block = hmac.new(password, salt + b"\x00\x00\x00\x01", hashlib.sha256).digest()
        result = bytearray(block)
        for _ in range(iterations - 1):
            block = hmac.new(password, block, hashlib.sha256).digest()
            for i in range(len(result)):
                result[i] ^= block[i]
        return bytes(result)


async def _pbkdf2_webcrypto(password: bytes, salt: bytes, iterations: int) -> bytes:
    """PBKDF2-HMAC-SHA256 through the runtime's native WebCrypto.

    Pure-Python PBKDF2 takes seconds of CPU and blows the Worker CPU limit,
    while crypto.subtle is native and effectively free.
    """
    import js
    from pyodide.ffi import to_js

    key = await js.crypto.subtle.importKey("raw", to_js(password), "PBKDF2", False, to_js(["deriveBits"]))
    bits = await js.crypto.subtle.deriveBits(
        to_js({"name": "PBKDF2", "salt": to_js(salt), "iterations": iterations, "hash": "SHA-256"}),
        key,
        256,
    )
    return bytes(bits.to_py())


async def hash_password_async(password: str) -> str:
    from core.worker_runtime import is_worker_runtime

    salt = secrets.token_hex(16)
    if is_worker_runtime():
        digest = await _pbkdf2_webcrypto(password.encode(), salt.encode(), PBKDF2_ITERATIONS)
    else:
        digest = _pbkdf2_sha256(password.encode(), salt.encode(), PBKDF2_ITERATIONS)
    return f"{PBKDF2_PREFIX}${PBKDF2_ITERATIONS}${salt}${digest.hex()}"


async def verify_password_async(plain_password: str, hashed_password: str) -> bool:
    from core.worker_runtime import is_worker_runtime

    if hashed_password.startswith(PBKDF2_PREFIX + "$") and is_worker_runtime():
        try:
            _, iterations, salt, expected = hashed_password.split("$", 3)
            digest = await _pbkdf2_webcrypto(plain_password.encode(), salt.encode(), int(iterations))
        except (ValueError, TypeError):
            return False
        return hmac.compare_digest(digest.hex(), expected)
    return verify_password(plain_password, hashed_password)


def hash_password(password: str) -> str:
    salt = secrets.token_hex(16)
    digest = _pbkdf2_sha256(password.encode(), salt.encode(), PBKDF2_ITERATIONS)
    return f"{PBKDF2_PREFIX}${PBKDF2_ITERATIONS}${salt}${digest.hex()}"


def verify_password(plain_password: str, hashed_password: str) -> bool:
    if hashed_password.startswith(PBKDF2_PREFIX + "$"):
        try:
            _, iterations, salt, expected = hashed_password.split("$", 3)
            digest = _pbkdf2_sha256(plain_password.encode(), salt.encode(), int(iterations))
        except (ValueError, TypeError):
            return False
        return hmac.compare_digest(digest.hex(), expected)

    # Legacy argon2/bcrypt hashes can only be checked where passlib is
    # installed (local dev); the Worker runtime cannot load those extensions.
    try:
        from passlib.context import CryptContext
    except Exception:
        return False
    return CryptContext(schemes=["argon2", "bcrypt"], deprecated="auto").verify(plain_password, hashed_password)
