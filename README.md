<p align="center">
  <img alt="TeslaLauncher" src="logo.jpg" width="40%">
</p>

<p align="center">
  <b>TeslaLauncher</b> is a Minecraft launcher with full-instance cloud synchronization.<br/>
  A fork of <a href="https://github.com/PrismLauncher/PrismLauncher">Prism Launcher</a> that adds a cloud sync
  ecosystem, so your entire Minecraft instances (mods, configs, saves, options) follow you across your computers.
</p>

## Features

TeslaLauncher keeps the complete Prism Launcher experience and adds **Tesla Cloud** on top of it:

- **Full-instance synchronization** — mods, resource packs, configs, saves and options files are synced per instance.
- **Incremental sync with SHA-256 manifests** — only files that actually changed are uploaded or downloaded.
- **Conflict detection and resolution** — if two devices changed the same file, TeslaLauncher detects it and lets you pick.
- **Device management** — register, rename and revoke the devices connected to your account.
- **Playtime tracking across devices** — play sessions are synchronized with your cloud account.
- **Signed in with your Minecraft (Microsoft) account** — no extra password; cloud sync never blocks launching the game.

> **Status:** `1.0.0` — first release. Cloud sync works against a running Tesla Cloud backend; see below. Some
> packaging and automation work is still in progress — see [docs/DEVELOPMENT_CHECKLIST.md](docs/DEVELOPMENT_CHECKLIST.md).

## Tesla Cloud backend

The launcher talks to a self-hostable backend (FastAPI + SQLAlchemy, SQLite for development / PostgreSQL in
production, local disk or MinIO for blob storage). Point the launcher at it via
`TeslaCloudApiUrl` in `~/.local/share/TeslaLauncher/teslalauncher.cfg` (section `[General]`).

Quick start (development, SQLite + local storage, no external services):

```bash
./start_backend.sh          # http://127.0.0.1:8000 — API docs at /docs
```

For production, Docker Compose files for PostgreSQL + MinIO + nginx live in [`docker/`](docker/) and are documented
in [docs/BACKEND_DEPLOYMENT.md](docs/BACKEND_DEPLOYMENT.md).

## Building

Linux, macOS and Windows are supported. You need **CMake ≥ 3.25**, a C++20 compiler, **Qt 6** and
[Ninja](https://ninja-build.org/). The [vcpkg](https://vcpkg.io) dependency submodule is fetched automatically:

```bash
git clone --recursive https://github.com/Xankva/prism-launcher-cloud-sync.git TeslaLauncher
cd TeslaLauncher
cmake --preset default            # uses the toolchain in cmake/vcpkg
cmake --build build --parallel
ctest --test-dir build            # run the unit tests
```

More details: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) describes the codebase layout and the sync design.

## Documentation

| Document | Contents |
| --- | --- |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | Launcher + backend architecture, sync engine design |
| [docs/BACKEND_DEPLOYMENT.md](docs/BACKEND_DEPLOYMENT.md) | Deploying the Tesla Cloud backend |
| [docs/DATABASE_SCHEMA.md](docs/DATABASE_SCHEMA.md) | Database schema and migrations |
| [docs/SECURITY.md](docs/SECURITY.md) | Security model and threat model |
| [docs/DEVELOPMENT_CHECKLIST.md](docs/DEVELOPMENT_CHECKLIST.md) | Feature status / roadmap |

## Forking / redistributing

You are free to fork, redistribute and provide custom builds as long as you follow the terms of the
[license](LICENSE). If you made code changes rather than just packaging a custom build, please make it clear that
your fork is not TeslaLauncher, and review the API keys in [CMakeLists.txt](CMakeLists.txt).

## License [![License: GPL v3](https://img.shields.io/badge/License-GPLv3-C4282D.svg)](LICENSE)

All launcher code is available under the GPL-3.0-only license.

The logo and related assets are under the CC BY-SA 4.0 license.

## Upstream Attribution

TeslaLauncher is based on [Prism Launcher](https://github.com/PrismLauncher/PrismLauncher), which is a fork of
[MultiMC](https://github.com/MultiMC/Launcher). We are grateful for their foundational work.

- Prism Launcher: GPL-3.0-only
- MultiMC: Apache-2.0
- This project: GPL-3.0-only (incorporating the above)
