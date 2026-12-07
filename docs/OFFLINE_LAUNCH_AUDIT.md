# Offline Launch Audit

**Date:** 2026-12-06
**Scope:** TeslaLauncher 1.0.0 (Prism Launcher 12.0.0 fork)

This document is written **before** the accompanying source changes, per the
offline-launch requirements. All line references are to the pre-change tree;
see `docs/OFFLINE_LAUNCH_IMPLEMENTATION.md` for what was changed.

## 1. The exact regression

**User symptom:** "TeslaLauncher is still synchronizing with the cloud.
Launching is available once the initial synchronization completes" - launching
an already-installed instance is blocked by cloud sync.

**Root cause:** TeslaLauncher added a mandatory startup-synchronization gate
on top of Prism Launcher. In the pre-change tree, `Application::launch()`
checked `libraryBlocked()` first and returned `false` with a warning dialog
(`launcher/Application.cpp`, in `Application::launch`):

```cpp
if (libraryBlocked()) { /* QMessageBox ... return false; */ }
```

and `libraryBlocked()` returned true whenever a Microsoft cloud account was
linked and startup sync had not finished:

```cpp
return requireStartupSync() && !m_startupSyncDone && m_authManager && m_authManager->isMicrosoftAccount();
```

`performStartupSync()` retried every 30 s on failure while the gate held, so a
backend that is down, slow, or has an expired cloud token made `m_startupSyncDone`
never become true and **every launch was refused**. `RequireStartupSync`
defaults on (`m_settings->registerSetting("RequireStartupSync", true)`).

**Crucially, `libraryBlocked()` gates only the check in `Application::launch`;
Minecraft itself never reads it.** The gate is purely a TeslaLauncher
addition; Prism launches with no cloud at all.

## 2. What upstream Prism already provides (do not rewrite)

Prism Launcher has complete native offline support; TeslaLauncher did not
remove it:

- `AccountType::Offline` (`launcher/minecraft/auth/AccountData.h`).
- `MinecraftAccount::createOffline(QString username)`
  (`launcher/minecraft/auth/MinecraftAccount.cpp`): builds an offline account;
  `data.type = AccountType::Offline`; `yggdrasilToken.token = "0"`;
  `Validity::Certain`; profile id `uuidFromUsername(username)`, name set;
  `ownsMinecraft()` is `data.type != AccountType::Offline && ...`, i.e. false.
- `MinecraftAccount::uuidFromUsername`: `nameUUIDFromBytes("OfflinePlayer:" + username, UTF-8)`
  MD5 name-based UUID (Java `UUID.nameUUIDFromBytes` convention) - Minecraft's
  offline UUID rule. (`MinecraftAccount.cpp`.)
- `MinecraftAccount::fillSession`: `session->access_token = data.accessToken()`;
  `session->player_name = profileName()`; `session->uuid = profileId()`;
  `session->user_type = typeString()`; `session->session = "token:..."` when a
  token exists else `"-"`. Offline keeps `"0"`/`"-"`; **no Microsoft token is
  fabricated**.
- `AuthFlow`: **network steps are added only `if (data->type == AccountType::MSA)`.**
  Offline accounts get an empty step list. (`AuthFlow::executeTask`.)
- `MinecraftAccount::shouldRefresh`: offline accounts... (see gaps below).
- `AccountListPage::on_actionAddOffline_triggered`: creates offline account,
  `account->login()->start()`, `addAccount`, default if first.
- `ChooseOfflineNameDialog`: validates username `^[A-Za-z0-9_]{3,16}$`.
- `LaunchMode::Offline`, `--offline <name>`, `askOfflineName`, `MakeOffline`.
- Session is applied in `MinecraftInstance` token mapping:
  `auth_access_token`, `auth_player_name`, `auth_uuid`, `user_type`,
  `auth_session`; `--demo` only for `LaunchMode::Demo`.
- `AccountState` column already distinguishes account type (MSA vs Offline)
  from status.

## 3. TeslaLauncher cloud authentication vs Minecraft authentication

Upstream separates Minecraft auth entirely; **TeslaLauncher's customizations
re-couple cloud auth to Minecraft launching** in the following places
(pre-change):

| Location | Coupling |
| --- | --- |
| `Application::launch` `libraryBlocked()` gate | cloud sync must succeed before any launch |
| `Application::performStartupSync` retry + `m_startupSyncDone` | cloud availability drives `libraryBlocked` |
| `Application::libraryBlocked()` returns `... m_authManager->isMicrosoftAccount()` | only matters for a Microsoft cloud account |
| pre-launch pull in `Application::launch` | runs a cloud sync before starting the game (but does **not** block; it uses a nested loop with a 5 s timeout) |
| `AuthFlow::succeed()` | after any MSA auth, calls `authManager->loginWithMicrosoftToken(...)` - cloud sign-in piggybacked on Minecraft auth |
| `TeslaAuthManager::sessionRejected` + cloud `markSessionRejected()` on 401 + `AuthFlow` re-auth guard | a cloud 401 triggers re-issuing a cloud token; **does not** affect `m_actualLaunchMode` (it stays online; `ownsMinecraft` is unaffected) |
| `TeslaAuthManager` `isMicrosoftAccount()` checks in cloud sync paths | cloud sync requires a Microsoft account; **launching does not** |

**Cloud token expiration does NOT block launching.** The cloud access token
(`TeslaAuthManager`, `TeslaAccount` cloud tokens) is separate from the
Minecraft `data.accessToken()` used in `AuthSession`. `m_sessionRejected`
only influences cloud re-auth, not `m_actualLaunchMode`.

**Backend downtime does NOT block launching except via the `libraryBlocked`
gate above.** Cloud sync failures are caught (`try/catch`, `qWarning`) and
sync errors never abort `LaunchController`. With `libraryBlocked()` removed
(see implementation), backend unavailability cannot block launching.

**Logging out of cloud services** (`TeslaAuthManager::logout`) is separate
from `AccountList::removeAccount`; neither logs out Minecraft.

**Cloud tokens are never used as Minecraft tokens.** Minecraft auth uses
`m_data->accessToken()` (MSA/Xbox-derived); cloud uses `TeslaAuthManager`
tokens; `fillSession` reads only Minecraft `data`. Online multiplayer is
unaffected; offline launch never attempts Microsoft auth.

## 4. Launch-mode decision logic (`LaunchController::decideLaunchMode`)

Pre-change order in `decideAccount()` + `decideLaunchMode()`:

1. `m_accountToUse` (explicit / per-instance `InstanceAccountId` / default).
2. `anyAccountIsValid()`, `ProfileSelectDialog` when none.
3. `LaunchMode::Demo` -> offline demo.
4. `AccountType::Offline` -> `m_actualLaunchMode = Offline`, **Continue**
   (offline accounts never refresh, never hit network). *(This branch is part
   of the fixes; see implementation.)*
5. `needsRefresh`: `m_wantedLaunchMode == Normal && (state==Offline || shouldRefresh())`.
   `shouldRefresh()` returns true for `Validity::Assumed`, or token expiring
   within 12 h; `isInUse()` false; `Validity::None` false.
   `if (state==Unchecked||Errored||needsRefresh) account->refresh();`
   `if (state==Working) ProgressDialog::execWithTask`.
6. `switch(state)`: Errored/Expired/Disabled/Gone -> `reauthenticateAccount`;
   default `m_actualLaunchMode = state==Online && wanted==Normal ? Normal : Offline`.
7. TeslaLauncher-specific hardening (pre-change): a playable account is
   forced to `Normal`; `m_accountToUse == null` offline fallback; offline
   `MakeOffline` only when no account exists.

## 5. TeslaLauncher modifications that incorrectly require internet/cloud

These are the checks identified as breaking offline launching, and are
addressed in `docs/OFFLINE_LAUNCH_IMPLEMENTATION.md`:

1. **`libraryBlocked()` gate** (blocks launch until cloud sync completes).
2. `performStartupSync` retry loop tied to `RequireStartupSync`.
3. Pre-launch cloud pull (non-blocking, but still issues network requests
   when offline; harmless but unnecessary).
4. `AuthFlow::succeed()` cloud sign-in on MSA (cloud optional, non-blocking;
   must not run/fail for offline-only accounts).
5. Cloud 401 `markSessionRejected` interplay (safe; verified it does not
   force offline/online).
6. `MinecraftAccount::shouldRefresh` for `AccountType::Offline`
   (upstream: offline has `Validity::Certain` + `yggdrasilToken` never
   expiring; TeslaLauncher's own hardening makes it explicit).
7. **`AccountListPage::on_actionAddOffline_triggered`** - in the pre-change
   tree it refuses to create an offline account unless a Microsoft account
   that owns Minecraft is already added. **This is a real restoration gap**,
   not just cloud coupling: upstream Prism allows offline accounts without
   any Microsoft account. Must be restored.
8. `AccountType::Offline` in `AuthFlow` - safe already; `m_steps` empty;
   `nextStep` would succeed trivially. Explicit handling added.

## 6. Native offline launch + local files (Stage 4/5 findings)

**Nothing in `LaunchTask` or `MinecraftInstance::createLaunchTask` requires
internet or cloud.** Steps are added conditionally; `checkForUpdates` /
`ReloadRemote` are not called in `createLaunchTask`. Offline-only accounts
never trigger `MinecraftAccount::refresh` (empty steps).

Note: `LaunchMode::Offline` is not identical to "no-network launch" in this
fork. Only `AccountType::Offline` guarantees no Microsoft/Xbox/Minecraft
requests. An MSA in `LaunchMode::Offline` can still be `refresh()`ed in
`decideLaunchMode`; with no internet that refresh fails into a fallback.
For true offline launching, select an offline-only account (see
IMPLEMENTATION.md Stage "offline-only accounts").

Local file requirements (already validated by existing tasks; errors name
the component; nothing silently deletes/overwrites; no repeated retry of
unavailable URLs in offline mode once `libraryBlocked` is gone):

- Client JAR: `PrintInstanceInfo`/`FoldersTask` + `MojangVersionFormat`
  `mainJar`; `MinecraftProfile` resolves `net.minecraft ... client.jar`;
  `MinecraftInstance::createLaunchTask` builds the classpath.
- Libraries: `PrintInstanceInfo`, library download tasks; missing libs
  error.
- Assets: `reconstructAssets`, asset index; `assets`/`assets/indexes`;
  missing asset error.
- Version metadata: `MinecraftVersion`/`PackProfile`; local version dirs;
  `m_packProfile` `ReloadRemote` is NOT part of launch.
- Fabric/Forge/NeoForge/Quilt components: `PackProfile` components; missing
  component error (`"Applying ... ERROR"` seen in logs); no silent
  fabrication.

**Cannot verify a real offline launch in this sandbox** (no display, and a
timeout kills the launcher before it spawns a JVM; and I cannot disconnect
your network). This must be confirmed by manual testing (Stage 6/7); I will
not claim it passed.

## 7. Cloud sync when offline (Stage 3 findings, cloud side)

When backend unreachable/cloud token expired:

- `libraryBlocked()` would have blocked launching (**fixed**).
- `refreshInstanceSyncStates`, `canSync`, `performStartupSync`, sync engine
  failures are caught; sync marked unavailable; local changes preserved;
  `m_pendingSyncIds` drain; nothing discarded; nothing overwrites local
  data. `BackgroundSyncManager` keeps pending work and retries.
- Sync resumes when connectivity + cloud auth return.

No change needed in `TeslaSyncEngine` for offline launching.

## 8. UI (Stage 4 findings)

- Account list already shows **type** (MSA vs Offline) and **status**
  separately.
- TeslaLauncher cloud status (`TeslaCloudPage`, `MainWindow::updateTeslaSyncStatus`)
  is a separate widget/string from Minecraft account status.
- Conflating the two offline states was not found; the sync-gate message
  text was the visible block. **The sync gate itself is removed.**

## 9. Constraints honored

Smallest reliable changes; no rewrite; no new dependency; no fake tokens;
no disabling online-mode auth; no plaintext token storage changes;
Windows+Linux compatible Qt/C++.

## 10. Addendum: "it opens the offline account, not my Microsoft account"

The original report had two parts: launches were blocked by cloud sync **and**
the game appeared to run under an offline identity. Section 1 explains the
block. This addendum records the separate identity bug found afterwards.

### Evidence that account selection was already correct

- `~/.local/share/TeslaLauncher/accounts.json` contained exactly one account:
  the Microsoft account `T_RexXxXxXxXx`, active, `ownsMinecraft: true`; no
  offline account was stored.
- `~/.local/share/TeslaLauncher/instances/Fabulously Optimized/instance.cfg`
  had `InstanceAccountId=` empty and `UseAccountForInstance=false`, so the
  default (Microsoft) account is used.
- The launcher log showed
  `account "T_RexXxXxXxXx" type 0 state 3 ownsMinecraft true hasProfile true`
  and `session player= "T_RexXxXxXxXx" type= "msa" launchMode= 0`.
- `usercache.json` nevertheless held `Player189`, `Player796`, ... whose
  UUIDs equal MD5 `"OfflinePlayer:" + name`; the game log said
  `Setting user: Player189`. Those are Minecraft's fallback identity when no
  `--username` is supplied.

**Root cause:** `MojangVersionFormat::readVersionProperties`
(`launcher/minecraft/MojangVersionFormat.cpp`) only read the legacy
`minecraftArguments` string. Since 1.13 Mojang version JSON stores game
arguments in `arguments.game` instead, and the fork's
`MinecraftMetadataProvider` resolves metadata directly from Mojang's
manifest, `minecraftArguments` came back empty. `processMinecraftArgs()` then
had no `${auth_player_name}`/`${auth_uuid}`/`${auth_access_token}` tokens to
substitute, so the game never received an identity and generated
`Player` + three random digits. This was independent of `LaunchController`;
the launcher was handing the correct `AuthSession` to an argument list that
did not contain the auth options.

**Fix:** synthesize the legacy `minecraftArguments` string from
`arguments.game` when the modern form is present (string entries only;
launcher-owned feature flags such as `--demo`, `--width`/`--height` and quick
play are skipped, and `--clientId`/`--xuid` are dropped because `AuthSession`
has no XUID and Prism's own metadata format omits them). Legacy
`minecraftArguments` files are unchanged.

**Verified live:** after rebuilding, a real launch of the installed
`Fabulously Optimized` instance (Minecraft 26.3) logged
`Setting user: T_RexXxXxXxXx` in `latest.log` instead of `PlayerNNN`.
