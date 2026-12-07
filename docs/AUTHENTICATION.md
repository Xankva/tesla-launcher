# TeslaLauncher Authentication

## Identity model

TeslaLauncher uses **one identity for everything**: the player's Microsoft/Minecraft account.

- Minecraft game credentials continue to come from Prism Launcher's existing Microsoft OAuth + Xbox + Minecraft services flow (`minecraft/auth/*`) — untouched.
- After a successful Minecraft authentication, `AuthFlow` signs the same identity into the Tesla Cloud backend using the already-obtained Minecraft access token (`TeslaAuthManager::loginWithMicrosoftToken`). Cloud failures never block launching the game.
- The backend **verifies the token server-side** against `api.minecraftservices.com/minecraft/profile`, extracts the profile id, and derives the cloud account from it. Client-supplied account IDs are never trusted.
- Only accounts created through this Microsoft path (`auth_provider = "microsoft"`) can access sync endpoints (`require_microsoft_account` on every sync/instance/blob/playtime route). Optional email/password accounts may exist for other API features but cannot touch sync data.

## Endpoints

| Endpoint | Purpose |
| --- | --- |
| `POST /api/v1/auth/microsoft` | Exchange a Minecraft access token (verified with Mojang) for backend JWTs |
| `POST /api/v1/auth/refresh` | Rotate an access token with a refresh token |
| `POST /api/v1/auth/logout` | Revoke the presented refresh token |
| `GET  /api/v1/auth/me` | Current account profile |

## Tokens

- **Access token**: JWT, HS256, short-lived (`ACCESS_TOKEN_EXPIRE_MINUTES`, default 30 min), claims: account id, email, provider.
- **Refresh token**: separate JWT, long-lived (`REFRESH_TOKEN_EXPIRE_DAYS`, default 30), stored server-side-validated; rotation on refresh; logout revokes it.
- Client storage: `TeslaAuthManager` persists the session (tokens + account) in the launcher's settings store, machine-local. Device id is a per-installation UUID also persisted locally and registered with the backend.
- The client refreshes proactively when a 401 is received, then retries the failed call once.

## Microsoft OAuth for the game (unchanged Prism flow)

- Authorization Code flow with PKCE through the system browser (`MSAStep`), device-code flow as fallback (`MSADeviceCodeStep`).
- No Microsoft passwords ever pass through TeslaLauncher code.

## Offline behavior

- Without connectivity, sync operations fail softly: pending changes stay in the durable local queue, the tray shows *Cloud: Disconnected*, and retries run with backoff.
- The cloud account is required for **synchronization**; the launcher does not currently hard-block game launches while offline (tracked in KNOWN_ISSUES #12 against the online-only v1.0.0 requirement).

## Account linking / revocation

- One cloud account per Minecraft identity (`msa_uuid` unique). Signing in from a second device registers a second **device** under the same account — that is how multi-device sync works.
- Devices can be renamed and revoked from the Cloud page (`/api/v1/devices`); a revoked device's tokens stop working on the next authenticated call.
