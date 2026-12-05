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

#include "TrayManager.h"

#include <QApplication>
#include <QMenu>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QWindow>

namespace TeslaSync {

namespace {
QString statusText(CloudStatus status, const QString& detail)
{
    QString base;
    switch (status) {
        case CloudStatus::Disconnected:
            base = QObject::tr("Cloud: Disconnected");
            break;
        case CloudStatus::Connecting:
            base = QObject::tr("Cloud: Connecting…");
            break;
        case CloudStatus::Connected:
            base = QObject::tr("Cloud: Connected");
            break;
        case CloudStatus::Syncing:
            base = QObject::tr("Cloud: Synchronizing…");
            break;
        case CloudStatus::Error:
            base = QObject::tr("Cloud: Error");
            break;
    }
    if (detail.isEmpty()) {
        return base;
    }
    return base + QStringLiteral(" — ") + detail;
}
}  // namespace

TrayManager::TrayManager(QObject* parent) : QObject(parent) {}

TrayManager::~TrayManager()
{
    // The menu is parented on the tray icon; deleting the tray removes it.
    if (m_tray) {
        m_tray->hide();
        m_tray->deleteLater();
    }
}

bool TrayManager::initialize()
{
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        qWarning() << "TrayManager: no system tray available; running without tray icon";
        return false;
    }

    m_menu = new QMenu();

    m_statusAction = m_menu->addAction(statusText(m_status, m_statusDetail));
    m_statusAction->setEnabled(false);
    m_countsAction = m_menu->addAction(QString());
    m_countsAction->setEnabled(false);

    m_menu->addSeparator();

    m_syncNowAction = m_menu->addAction(QObject::tr("Synchronize now"));
    connect(m_syncNowAction, &QAction::triggered, this, &TrayManager::syncNowRequested);

    m_openAction = m_menu->addAction(QObject::tr("Open TeslaLauncher"));
    connect(m_openAction, &QAction::triggered, this, &TrayManager::openLauncherRequested);

    m_settingsAction = m_menu->addAction(QObject::tr("Settings"));
    connect(m_settingsAction, &QAction::triggered, this, &TrayManager::settingsRequested);

    m_menu->addSeparator();

    m_exitAction = m_menu->addAction(QObject::tr("Exit TeslaLauncher"));
    connect(m_exitAction, &QAction::triggered, this, &TrayManager::exitRequested);

    m_tray = new QSystemTrayIcon(this);
    m_icon = QApplication::windowIcon();
    if (m_icon.isNull()) {
        // No application-wide window icon is set at construction time (the
        // main window sets its own later), so fall back to the branded logo
        // compiled into the binary. Without a non-null icon the tray entry is
        // invisible even when the system tray itself is available.
        m_icon = QIcon(":/tesla/logo.jpg");
    }
    if (m_icon.isNull()) {
        m_icon = QApplication::style()->standardIcon(QStyle::SP_ComputerIcon);
    }
    m_tray->setIcon(m_icon);
    m_tray->setToolTip(QObject::tr("TeslaLauncher"));
    m_tray->setContextMenu(m_menu);

    connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
            emit openLauncherRequested();
        }
    });

    m_tray->show();
    return true;
}

void TrayManager::rebuildMenu()
{
    if (!m_statusAction) {
        return;
    }
    m_statusAction->setText(statusText(m_status, m_statusDetail));

    if (m_pendingUploads == 0 && m_pendingDownloads == 0 && m_conflicts == 0) {
        m_countsAction->setText(QObject::tr("Synchronization: Up to date"));
    } else {
        QStringList parts;
        if (m_pendingUploads > 0) {
            parts << QObject::tr("%n upload(s) pending", "", m_pendingUploads);
        }
        if (m_pendingDownloads > 0) {
            parts << QObject::tr("%n download(s) pending", "", m_pendingDownloads);
        }
        if (m_conflicts > 0) {
            parts << QObject::tr("%n conflict(s)", "", m_conflicts);
        }
        m_countsAction->setText(QObject::tr("Synchronization: %1").arg(parts.join(QStringLiteral(", "))));
    }
}

void TrayManager::setCloudStatus(CloudStatus status, const QString& detail)
{
    m_status = status;
    m_statusDetail = detail;
    rebuildMenu();
    if (m_tray) {
        m_tray->setToolTip(statusText(status, detail));
    }
}

void TrayManager::setSyncCounts(int pendingUploads, int pendingDownloads, int conflicts)
{
    m_pendingUploads = pendingUploads;
    m_pendingDownloads = pendingDownloads;
    m_conflicts = conflicts;
    rebuildMenu();
}

void TrayManager::notify(const QString& title, const QString& message)
{
    if (m_tray) {
        m_tray->showMessage(title, message, QSystemTrayIcon::Information, 6000);
    }
}

}  // namespace TeslaSync
