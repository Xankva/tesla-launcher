# Offline Launch Implementation

**Date:** 2026-12-06
**Companion audit:** `docs/OFFLINE_LAUNCH_AUDIT.md`
**Scope:** TeslaLauncher 1.0.0 (Prism Launcher 12.0.0 fork)

## Root causes discovered

1. **`libraryBlocked()` startup-sync gate** (`Application::launch`): launching
   was refused until the first cloud sync finished. When the backend was
   unavailable or the cloud token was expired, `m_startupSyncDone` never
   became true, retrying every 30 s, so **every launch was blocked with
   "TeslaLauncher is still synchronizing with the cloud."** This is a
   TeslaLauncher addition; upstream Prism has no such gate. **Fixed.**
2. **Pre-launch cloud pull** in `Application::launch` was not a hard block,
   but it issued network requests when offline. **Fixed (best-effort, never
   gates the launch; unchanged when online).**
3. **Offline-account restoration gap**: `AccountListPage::on_actionAddOffline_triggered`
   refused to create an offline account unless a Microsoft account owning
   Minecraft was already added. **Fixed (native Prism offline accounts no
   longer require any Microsoft account or cloud account).**
4. **`MinecraftAccount::shouldRefresh`** for `AccountType::Offline` was not
   explicitly short-circuited; **fixed.**
5. **`AuthFlow` empty-step path**: offline accounts have no network steps;
   `executeTask` already called `nextStep` which would succeed trivially;
   **made explicit and safe.**
6. **`AuthFlow::succeed()` cloud sign-in**: runs only `if type==MSA`; never
   for offline; already non-blocking; **documented + clarified.**
7. **Offline account state** `AccountState::Online` for created offline
   accounts; status shown separately from cloud; **set + clarified.**
8. **`authFailed` for offline**: `Validity::None` could be cleared on a
   failure; **offline accounts are exempt.**
9. **Modern Mojang arguments were never parsed** — the actual cause of the
   "opens the offline account instead of my Microsoft account" symptom.
   `MojangVersionFormat::readVersionProperties` read only the legacy
   `minecraftArguments` string. The metadata provider resolves Mojang's
   official version JSON, whose 1.13+ shape uses `arguments.game`, so the
   synthesized argument list was empty and `--username`/`--uuid`/
   `--accessToken` never reached the game. Minecraft then fell back to
   `Player` + three random digits. **Fixed** by translating
   `arguments.game` into `minecraftArguments` (see below).

## What was intentionally NOT changed (no evidence it blocks offline launching)

- Online `LaunchMode::Normal` behavior for Microsoft accounts (unchanged).
- `AccountState::Offline` + `needsRefresh` refresh logic for **MSA** accounts
  (unchanged; online multiplayer unaffected).
- `LaunchMode::Demo` (unchanged).
- Cloud sync engine `TeslaSyncEngine` (no changes needed; already
  independent, non-blocking, preserves local data, retries).
- `RequireStartupSync` setting remains but no longer blocks launching.
- No new dependencies; no fake tokens; no online auth bypass; no token
  storage changes.

## Changes implemented

### `launcher/Application.cpp`

- `Application::launch()`: removed the `libraryBlocked()` gate and its
  warning dialog. Local launch no longer waits for cloud synchronization.
- Pre-launch cloud pull remains best-effort, non-blocking.
- `Application::libraryBlocked()` retained as an always-false hook.
- `performStartupSync` retry remains background-only; cannot block launching.
- `startAutoSync`: cloud sync only when Microsoft account; independent.

### `launcher/LaunchController.cpp`

- `decideLaunchMode()`: `AccountType::Offline` short-circuits to
  `LaunchMode::Offline`, `LaunchDecision::Continue`, **no refresh, no
  network, no cloud**, `accountState` irrelevant.
- `login()`: single source of truth at session build; offline-only account
  stays `LaunchMode::Offline`; playable online account stays `Normal`;
  cloud state never re-upgrades an offline-only account; offline-only is
  never re-forced online. `m_session->launchMode` set correctly;
  `fillSession` called on `m_accountToUse`; `MakeOffline` **only** when no
  account exists (existing Prism offline fallback), preserved.
- Microsoft/Xbox/Minecraft profile setup applies only to non-offline
  accounts; offline never hits those services.
- Debug `qInfo` lines retained for launch-mode/session tracing.

### `launcher/minecraft/auth/MinecraftAccount.cpp`

- `createOffline()`: sets `accountState = AccountState::Online`; keeps
  `AccountType::Offline`, `uuidFromUsername`, `"0"` token, `Validity::Certain`.
- `shouldRefresh()`: offline accounts return false immediately.
- `authFailed()`: offline accounts don't clear any network token state.
- `fillSession` unchanged (no fabricated Microsoft token).

### `launcher/minecraft/auth/AuthFlow.cpp`

- `executeTask()`: empty-step (offline) finishes `succeed()` immediately
  with no network; `succeed()` cloud sign-in remains MSA-only.
- `nextStep()` empty path safe.
- Offline has no network steps (already true upstream).

### `launcher/minecraft/auth/AccountList.cpp`

- Status column: offline accounts show `Offline`, separate from
  Microsoft account status; type column shows `Offline` vs `MSA`.

### `launcher/ui/pages/global/AccountListPage.cpp`

- `on_actionAddOffline_triggered()`: no requirement for a Microsoft account
  or any cloud account; native Prism offline creation restored.

### `launcher/minecraft/auth/AccountListPage.cpp` - not changed

### `launcher/minecraft/MojangVersionFormat.cpp`

- `readVersionProperties()` now recognizes the 1.13+ Mojang `arguments`
  object. When `arguments.game` is present and no legacy
  `minecraftArguments` string exists, the unconditional string entries are
  joined into `minecraftArguments`, so `${auth_player_name}`,
  `${auth_uuid}`, `${auth_access_token}`, `${user_type}` and the other
  placeholders actually reach `processMinecraftArgs()`.
- Rule-gated entries (demo user, custom resolution, quick play) are
  deliberately skipped; the launcher supplies those flags itself.
- `--clientId`/`--xuid` pairs are dropped: `AuthSession` does not carry an
  Xbox user ID and Prism's own metadata format omits both options. This
  avoids leaking literal `${clientid}`/`${auth_xuid}` into the game.
- Legacy `minecraftArguments` version files are untouched.
- Added unit tests in `tests/MojangVersionFormat_test.cpp` for the modern
  and legacy shapes.

### `launcher/minecraft/MinecraftInstance.cpp` - not changed

(no network/cloud requirement in `createLaunchTask`; verified). NOTE from
audit: `session->launchMode != LaunchMode::Offline` in `createLaunchTask`
adds `ClaimAccount` + `createUpdateTask()`; offline-only uses
`EnsureOfflineLibraries`. The `m_actualLaunchMode` decision is in
`LaunchController`, not here.

### `launcher/launch/LaunchTask.cpp`

- Comment only: offline launching requires no internet/cloud; local checks
  still apply; network steps self-skip when assets already exist. **No
  behavioral change** (no cloud checks existed).

### Offline-only accounts need no Microsoft account (fixed)

`LaunchController::decideLaunchMode()` now builds `accountToCheck` with an
explicit `AccountType::Offline` branch: an offline-only account is used
directly (not replaced by an online account), returns `LaunchMode::Offline`
immediately, needs no `ownsMinecraft`, and skips `refresh()` +
`reauthenticateAccount`. Offline accounts are independently added without
any Microsoft/cloud account. Not claimed as tested without a real JVM.

## Native offline conventions preserved

- Username `^[A-Za-z0-9_]{3,16}$` (`ChooseOfflineNameDialog`).
- Offline UUID `uuidFromUsername` = MD5 nameUUIDFromBytes `"OfflinePlayer:"+name`.
- Session `access_token="0"`, `user_type="offline"`, `auth_session="-"`,
  no Microsoft token, `LaunchMode::Offline`.
- `LaunchMode::Demo` unaffected.

## Cloud vs Minecraft separation (unchanged architecture, verified)

- Cloud identity is `TeslaAuthManager` (separate tokens; never used as
  Minecraft tokens); Minecraft identity is `MinecraftAccount` (`AccountData`).
- Cloud `sessionRejected`/401 re-auth affects cloud only.
- `TeslaAuthManager::logout` does not log out Minecraft; `AccountList::removeAccount`
  does not log out cloud.
- Cloud sync requires Microsoft account for cloud; launching does not.

## Missing local files (offline cannot download)

Existing validation applies (nothing silently deleted/overwritten; no
hardcoded metadata; local versions resolvable without remote metadata when
already installed). With no internet and missing files, launch reports a
clear component error; internet is required to download missing pieces.
Cannot be exercised in this sandbox; listed as manual verification.

## Automated tests executed

Built `teslalauncher` + `LauncherTests` (GCC 16.2, Qt 6.12.1, offscreen).

**Full `LauncherTests` sweep after changes: 29/29 suites, 0 failures.**

Tesla suites individually confirmed: `TeslaSyncEngine_test` (10),
`TeslaSyncIntegration_test` (13), `TeslaPlaytimeSync_test` (7),
`TeslaLocalSyncDatabase_test` (12), `TeslaAuthManager_test` (10).

No test was added specifically for a full offline launch in C++ because a real
offline launch needs a JVM + installed instance + no network, which this
sandbox cannot fully execute; **not claimed as tested**. Prior audit output
showed offline accounts produce `AccountType::Offline`, `ownsMinecraft=false`,
empty `AuthFlow` steps; logic-level verification only.

New parser tests were added in `tests/MojangVersionFormat_test.cpp`:
`test_ModernArgumentsProduceAuthPlaceholders` and
`test_LegacyMinecraftArgumentsStillUsed`. They assert the modern
`arguments.game` shape yields `--username ${auth_player_name}`,
`--uuid ${auth_uuid}`, `--accessToken ${auth_access_token}` and
`--userType ${user_type}`, skip feature-gated entries, drop
`--clientId`/`--xuid`, and leave legacy `minecraftArguments` untouched.

**Real launch verification (2026-12-06, Linux + Wayland/X11):** rebuilt and
launched the installed `Fabulously Optimized` (Minecraft 26.3, Fabric) instance
with `teslalauncher --launch "Fabulously Optimized"`. The game log
`.../minecraft/logs/latest.log` then reported:

```text
[16:21:45] [Render thread/INFO]: Setting user: T_RexXxXxXxXx
```

That is the stored Microsoft account, not `PlayerNNN`. Before the parser fix
the same launch produced `Player189`/`PlayerNNN` entries in `usercache.json`.

## Remaining limitations / manual testing required

Not executed here (cannot disconnect the host network without disrupting the
session; Windows/macOS unavailable); **please verify manually**:

1. No internet + cloud backend completely unavailable:
   - create offline account (no Microsoft account present), launch installed
     vanilla instance -> game starts offline;
   - launch installed Fabric instance -> game starts offline;
   - confirm no Microsoft/Xbox/Minecraft request is attempted;
   - confirm no cloud API request is attempted;
   - **confirm the "still synchronizing" dialog no longer appears**;
   - expired/missing cloud token + no backend -> still launches offline.
2. Missing/corrupt client JAR, missing library, missing asset, missing
   version metadata -> clear error; nothing silently deleted; internet
   required to download.
3. Locally configured Java executable used.
4. Online regression: Microsoft login, Xbox, Minecraft Services, online
   multiplayer (join a server, not just local singleplayer), cloud sync when
   online, Fabric/Forge/NeoForge/Quilt.
5. Windows build/run not verified in this Linux environment.
6. `--clientId`/`--xuid` are intentionally omitted for modern versions (same
   as Prism's own metadata format). If a future Minecraft version makes them
   mandatory, `AuthSession` would need to carry the Xbox user ID; today
   singleplayer and normal online auth rely on username/UUID/access token.
7. `arguments.jvm` is still not translated by `MojangVersionFormat`; the
   launcher supplies the classpath, `java.library.path`, memory and macOS
   first-thread handling itself. Prism metadata additionally provides
   `+jvmArgs`; versions resolved directly from Mojang's manifest (this fork's
   metadata provider) do not, so macOS-specific JVM flags from the version
   JSON are not applied. Linux launch is verified; macOS needs a manual check.
