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

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>

class QFileSystemWatcher;
class BaseInstance;
class MinecraftInstance;
class TeslaSyncEngine;
class TeslaAuthManager;

namespace TeslaSync {

//! Continuous background synchronization.
//!
//! Combines three triggers into one engine, independent of any window:
//!   * filesystem watchers on registered instance directories (debounced),
//!   * a periodic full-rescan safety net (watchers can miss events),
//!   * an explicit "sync now" entry point used by the tray and UI.
//!
//! While Minecraft runs, modified `saves/` content of the running instance is
//! deferred until the game exits (conservative world-data protection); all
//! unrelated changes still synchronize.
class BackgroundSyncManager : public QObject {
    Q_OBJECT
   public:
    explicit BackgroundSyncManager(TeslaAuthManager* auth, TeslaSyncEngine* engine, QObject* parent = nullptr);
    ~BackgroundSyncManager() override;

    //! Start watching all known instances. Safe to call repeatedly.
    void start();
    void stop();

    //! Register/unregister one instance directory for watching.
    void watchInstance(MinecraftInstance* instance);
    void unwatchInstance(const QString& localInstanceId);

    //! Mark an instance as currently running; its save data is deferred.
    void setInstanceRunning(const QString& localInstanceId, bool running);

    //! Queue a full push+pull cycle for one instance (manual sync).
    void syncInstanceNow(const QString& localInstanceId);
    //! Priority push after the game exited: bypasses the running-instance
    //! guard and is dispatched before ordinary watcher work.
    void syncInstanceAfterExit(const QString& localInstanceId);
    //! Queue a cycle for every registered instance.
    void syncAllNow();

    //! Wait for stability of a file: unchanged size+mtime on two checks.
    static bool waitForFileStability(const QString& path, int attempts = 4, int intervalMs = 250);

    //! True while a drain (exit) is in progress: no new work is accepted.
    bool draining() const { return m_draining; }
    void setDraining(bool draining) { m_draining = draining; }

   signals:
    void instanceChanged(const QString& localInstanceId);
    void syncQueued(const QString& localInstanceId, const QString& reason);

   private slots:
    void onDirectoryChanged(const QString& path);
    void onRescanTimer();
    void onRetryTimer();
    void onProcessWatchQueue();
    void onInstanceSyncFinished(const QString& localInstanceId, const QString& cloudInstanceId, bool ok, const QString& error);

   private:
    struct InstanceWatch {
        QString localInstanceId;
        QString rootPath;
        bool running = false;
    };

    QString instanceForPath(const QString& path) const;
    void scheduleInstance(const QString& localInstanceId, const QString& reason, int delayMs = 0);
    void rewatchDirectory(const QString& path);
    void addWatchTree(const QString& root);

    TeslaAuthManager* m_auth = nullptr;
    TeslaSyncEngine* m_engine = nullptr;

    QFileSystemWatcher* m_watcher = nullptr;
    QHash<QString, InstanceWatch> m_watches;   // root path -> watch info
    QHash<QString, QString> m_instanceByRoot;  // root path -> local instance id

    QTimer m_rescanTimer;    // periodic full scans
    QTimer m_retryTimer;     // retry/backoff for failed syncs
    QTimer m_debounceTimer;  // coalesces watcher bursts
    QTimer m_queueTimer;     // dispatches scheduled syncs

    QHash<QString, QPair<QString, qint64>> m_scheduled;  // local id -> (reason, due epoch ms)
    QSet<QString> m_pendingSyncs;                        // local ids currently queued/running
    QSet<QString> m_failedOnce;

    bool m_draining = false;
    bool m_started = false;
};

}  // namespace TeslaSync
