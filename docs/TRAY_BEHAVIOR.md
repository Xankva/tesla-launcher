# TeslaLauncher Tray & Application Lifecycle Behavior

## Close-to-tray

- Closing the main window (X button) hides it to the system tray by default. Setting: `CloseToTray` (default `true`).
- The application process stays alive; the background synchronization engine (watchers, periodic scans, upload queue) keeps running independently of any window.
- Minimizing behaves normally.
- If no system tray is available (some Wayland sessions, minimal desktops), closing the window exits the application as before and a warning is logged — the launcher never becomes unkillable.

## Tray icon & menu

```text
TeslaLauncher

Cloud: Connected | Connecting… | Synchronizing… | Disconnected | Error — detail
Synchronization: Up to date | N upload(s) pending, M conflict(s)

Synchronize now
Open TeslaLauncher
Settings

Exit TeslaLauncher
```

- **Left click** (or double click) on the icon → open/restore the main window.
- **Synchronize now** → queues a push+pull cycle for every registered instance.
- **Settings** → opens the global settings dialog on the Tesla Cloud page.
- **Exit TeslaLauncher** → starts the exit-and-wait drain (below).
- Status transitions (`setCloudStatus`) come from auth state, connectivity probes and sync progress; counts come from the sync engine.

## Notifications

Transient desktop notifications (via the tray) are used for:

- startup sync failures,
- conflict appearance,
- exit drain timeout (pending changes kept).

## Exit-and-wait policy (mandatory behavior)

When the user selects Exit:

1. Stop accepting new synchronization work (`BackgroundSyncManager::setDraining(true)`, timers stop).
2. End all active playtime sessions so they submit cleanly.
3. Finish active scans, queued uploads and snapshot commits (the engine completes its in-flight work).
4. Show `ExitWaitDialog`: pending upload/download/snapshot counts, transferred bytes, current operation, **Cancel exit**.
5. If the user cancels → drain is aborted, the background engine resumes, the launcher stays alive.
6. Safety timeout (10 minutes): if uploads cannot finish (e.g. connection lost), the durable queue in `LocalSyncDatabase` is retained, the user is notified, and the application exits. Pending changes are retried after the next startup.
7. On graceful drain completion: WAL checkpoint + close of the local database, then application exit.

Forced termination or power loss never discards queued work: `LocalSyncDatabase` (SQLite, `synchronous=FULL`) holds the pending queue and is reconciled on the next start.

## Implementation map

| Behavior | Code |
| --- | --- |
| Tray icon/menu/notifications | `launcher/tesla/TrayManager.{h,cpp}` |
| Close-to-tray decision | `MainWindow::closeEvent` + `Application::closeToTrayEnabled()` |
| Background engine | `launcher/tesla/BackgroundSyncManager.{h,cpp}` |
| Exit drain | `Application::requestExit()` + `launcher/ui/dialogs/ExitWaitDialog.{h,cpp}` |
| Durable queue/recovery | `launcher/tesla/LocalSyncDatabase.{h,cpp}` |
