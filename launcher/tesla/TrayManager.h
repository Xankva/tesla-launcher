// SPDX-License-Identifier: GPL-3.0-only
/*
 *  TeslaLauncher - Minecraft Launcher with Cloud Synchronization
 *  Copyright (C) 2026 TeslaLauncher Contributors
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <QObject>
#include <QIcon>
#include <QString>
#include <QTimer>

class QSystemTrayIcon;
class QMenu;
class QAction;

namespace TeslaSync {

enum class CloudStatus {
    Disconnected,
    Connecting,
    Connected,
    Syncing,
    Error,
};

//! System-tray integration: Steam-style tray icon, menu and notifications.
//!
//! The tray keeps the application alive when the main window is hidden. When
//! no system tray is available (some Wayland sessions, minimal setups), the
//! manager degrades gracefully: the icon simply is not created and window
//! close falls back to normal behavior.
class TrayManager : public QObject {
    Q_OBJECT
   public:
    explicit TrayManager(QObject* parent = nullptr);
    ~TrayManager() override;

    //! Create the icon; returns false when no tray is available.
    bool initialize();
    bool available() const { return m_tray != nullptr; }

    //! The underlying tray icon (for hiding on shutdown).
    class QSystemTrayIcon* tray() const { return m_tray; }

    void setCloudStatus(CloudStatus status, const QString& detail = QString());
    void setSyncCounts(int pendingUploads, int pendingDownloads, int conflicts);

    //! Popup a transient notification (no-op without a tray).
    void notify(const QString& title, const QString& message);

   signals:
    void openLauncherRequested();
    void syncNowRequested();
    void settingsRequested();
    void exitRequested();

   private:
    void rebuildMenu();

    QSystemTrayIcon* m_tray = nullptr;
    QMenu* m_menu = nullptr;

    QAction* m_statusAction = nullptr;
    QAction* m_countsAction = nullptr;
    QAction* m_syncNowAction = nullptr;
    QAction* m_openAction = nullptr;
    QAction* m_settingsAction = nullptr;
    QAction* m_exitAction = nullptr;

    CloudStatus m_status = CloudStatus::Connecting;
    QString m_statusDetail;
    int m_pendingUploads = 0;
    int m_pendingDownloads = 0;
    int m_conflicts = 0;
    QIcon m_icon;
    QString m_iconKey;
};

}  // namespace TeslaSync
