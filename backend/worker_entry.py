"""Cloudflare Python Worker entry point for the TeslaLauncher backend."""
from main import app
from workers import asgi

Default = asgi.entrypoint(app)
