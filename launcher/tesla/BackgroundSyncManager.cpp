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

#include "BackgroundSyncManager.h"

#include "../BaseInstance.h"
#include "../FileSystem.h"
#include "../InstanceList.h"
#include "../minecraft/MinecraftInstance.h"
#include "Application.h"
#include "TeslaAuthManager.h"
#include "TeslaSyncEngine.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QThread>

namespace TeslaSync {

namespace {
constexpr int kRescanIntervalMs = 60 * 1000;     // 60s: pick up remote deletions/world changes quickly
constexpr int kRetryIntervalMs = 2 * 60 * 1000;  // 2 minutes backoff retry
constexpr int kDebounceIntervalMs = 1500;        // coalesce watcher bursts
constexpr int kMaxFailedOnceRetries = 3;
}  // namespace

BackgroundSyncManager::BackgroundSyncManager(TeslaAuthManager* auth, TeslaSyncEngine* engine, QObject* parent)
    : QObject(parent), m_auth(auth), m_engine(engine)
{
    m_watcher = new QFileSystemWatcher(this);
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, &BackgroundSyncManager::onDirectoryChanged);

    m_rescanTimer.setInterval(kRescanIntervalMs);
    connect(&m_rescanTimer, &QTimer::timeout, this, &BackgroundSyncManager::onRescanTimer);

    m_retryTimer.setInterval(kRetryIntervalMs);
    connect(&m_retryTimer, &QTimer::timeout, this, &BackgroundSyncManager::onRetryTimer);

    m_debounceTimer.setSingleShot(true);
    m_debounceTimer.setInterval(kDebounceIntervalMs);
    connect(&m_debounceTimer, &QTimer::timeout, this, &BackgroundSyncManager::onProcessWatchQueue);

    m_queueTimer.setInterval(500);
    connect(&m_queueTimer, &QTimer::timeout, this, &BackgroundSyncManager::onProcessWatchQueue);

    // Incremental syncs run on worker threads; the result arrives queued.
    if (m_engine) {
        connect(m_engine, &TeslaSyncEngine::instanceSyncCompleted, this, &BackgroundSyncManager::onInstanceSyncFinished);
    }
}

void BackgroundSyncManager::onInstanceSyncFinished(const QString& localInstanceId,
                                                   const QString& cloudInstanceId,
                                                   bool ok,
                                                   const QString& error)
{
    Q_UNUSED(cloudInstanceId);
    if (localInstanceId.isEmpty() || !m_pendingSyncs.contains(localInstanceId)) {
        return;
    }
    m_pendingSyncs.remove(localInstanceId);
    if (!ok) {
        qWarning() << "BackgroundSyncManager: sync failed for" << localInstanceId << "-" << error;
        m_failedOnce.insert(localInstanceId);
        if (m_failedOnce.size() > kMaxFailedOnceRetries * 4) {
            m_failedOnce.clear();  // avoid unbounded growth
        }
    }
}

BackgroundSyncManager::~BackgroundSyncManager()
{
    stop();
}

void BackgroundSyncManager::start()
{
    if (m_started) {
        return;
    }
    m_started = true;
    m_rescanTimer.start();
    m_retryTimer.start();
    m_queueTimer.start();
    qInfo() << "BackgroundSyncManager: started";
}

void BackgroundSyncManager::stop()
{
    if (!m_started) {
        return;
    }
    m_started = false;
    m_rescanTimer.stop();
    m_retryTimer.stop();
    m_queueTimer.stop();
}

void BackgroundSyncManager::watchInstance(MinecraftInstance* instance)
{
    if (!instance || !instance->canEdit()) {
        return;
    }
    const QString root = instance->instanceRoot();
    if (root.isEmpty() || m_instanceByRoot.contains(root)) {
        return;
    }

    InstanceWatch w;
    w.localInstanceId = instance->id();
    w.rootPath = root;
    w.running = false;
    m_watches[root] = w;
    m_instanceByRoot[root] = instance->id();

    // Watch root and all existing subdirectories so world/saves/mod changes
    // are detected immediately (periodic rescan is only a safety net).
    addWatchTree(root);
}

void BackgroundSyncManager::unwatchInstance(const QString& localInstanceId)
{
    QStringList roots;
    for (auto it = m_watches.begin(); it != m_watches.end(); ++it) {
        if (it->localInstanceId == localInstanceId) {
            roots << it.key();
        }
    }
    for (const auto& root : roots) {
        m_watcher->removePath(root);
        m_watches.remove(root);
        m_instanceByRoot.remove(root);
    }
    m_scheduled.remove(localInstanceId);
}

void BackgroundSyncManager::setInstanceRunning(const QString& localInstanceId, bool running)
{
    for (auto it = m_watches.begin(); it != m_watches.end(); ++it) {
        if (it->localInstanceId == localInstanceId) {
            it->running = running;
        }
    }
    if (running) {
        // The game will modify files as it runs; hold off pushing this
        // instance until it exits (post-exit sync covers the delta).
        m_scheduled.remove(localInstanceId);
    }
}

void BackgroundSyncManager::syncInstanceNow(const QString& localInstanceId)
{
    scheduleInstance(localInstanceId, QStringLiteral("manual"));
}

void BackgroundSyncManager::syncInstanceAfterExit(const QString& localInstanceId)
{
    // "post-exit" is the only reason allowed past the running-instance guard,
    // so the world data changed during the session is pushed immediately.
    scheduleInstance(localInstanceId, QStringLiteral("post-exit"));
}

void BackgroundSyncManager::syncAllNow()
{
    for (auto it = m_instanceByRoot.begin(); it != m_instanceByRoot.end(); ++it) {
        scheduleInstance(it.value(), QStringLiteral("manual-all"));
    }
}

QString BackgroundSyncManager::instanceForPath(const QString& path) const
{
    // Longest prefix match: a changed subdirectory maps to its instance root.
    QString best;
    for (auto it = m_instanceByRoot.constBegin(); it != m_instanceByRoot.constEnd(); ++it) {
        const QString& root = it.key();
        if (path.startsWith(root) && root.size() > best.size()) {
            best = root;
        }
    }
    return m_instanceByRoot.value(best);
}

void BackgroundSyncManager::onDirectoryChanged(const QString& path)
{
    if (m_draining) {
        return;
    }
    const QString localId = instanceForPath(path);
    if (localId.isEmpty()) {
        return;
    }
    // Re-add the path in case the directory itself was replaced by the game
    // (some launchers/tools recreate directories wholesale). Also watch any
    // newly created subdirectories (e.g. a new world folder).
    rewatchDirectory(path);
    addWatchTree(path);

    // Coalesce bursts (world saves write many files in quick succession).
    if (!m_scheduled.contains(localId)) {
        m_scheduled[localId] = { QStringLiteral("fs-change"), QDateTime::currentMSecsSinceEpoch() };
    }
    m_debounceTimer.start();
}

void BackgroundSyncManager::rewatchDirectory(const QString& path)
{
    if (!m_watcher->directories().contains(path) && QDir(path).exists()) {
        m_watcher->addPath(path);
    }
}

void BackgroundSyncManager::addWatchTree(const QString& root)
{
    if (root.isEmpty() || !QDir(root).exists()) {
        return;
    }
    QStringList toWatch;
    toWatch << root;
    QDirIterator it(root, QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        toWatch << it.next();
    }
    // addPaths is cheap for already-watched dirs; filter to reduce noise.
    QStringList fresh;
    const auto existing = m_watcher->directories();
    QSet<QString> have(existing.begin(), existing.end());
    for (const auto& p : toWatch) {
        if (!have.contains(p)) {
            fresh << p;
        }
    }
    if (!fresh.isEmpty()) {
        m_watcher->addPaths(fresh);
    }
}

void BackgroundSyncManager::onRescanTimer()
{
    if (m_draining) {
        return;
    }
    // Refresh cloud state so remote deletions / new instances from other
    // devices are discovered even when no local filesystem event fires.
    if (m_engine) {
        m_engine->refreshInstanceSyncStates();
    }
    // Safety net: full scan triggers for every instance. The engine's
    // manifest diff makes this cheap when nothing changed (hash compare on
    // the wire, no transfers).
    for (auto it = m_instanceByRoot.begin(); it != m_instanceByRoot.end(); ++it) {
        scheduleInstance(it.value(), QStringLiteral("periodic-rescan"));
    }
}

void BackgroundSyncManager::onRetryTimer()
{
    if (m_draining) {
        return;
    }
    for (auto it = m_failedOnce.begin(); it != m_failedOnce.end();) {
        scheduleInstance(*it, QStringLiteral("retry"));
        it = m_failedOnce.erase(it);
    }
}

void BackgroundSyncManager::scheduleInstance(const QString& localInstanceId, const QString& reason, int delayMs)
{
    if (localInstanceId.isEmpty() || m_draining) {
        return;
    }
    // Don't schedule while the instance's game is running; post-exit sync
    // handles the delta, and unrelated changes are picked up by rescan.
    for (const auto& w : m_watches) {
        if (w.localInstanceId == localInstanceId && w.running && reason != QStringLiteral("post-exit")) {
            return;
        }
    }
    const qint64 due = QDateTime::currentMSecsSinceEpoch() + delayMs;
    auto existing = m_scheduled.find(localInstanceId);
    if (existing != m_scheduled.end()) {
        // Keep the earliest due time and the most explicit reason.
        if (due < existing.value().second) {
            existing.value().second = due;
        }
        if (existing.value().first == QStringLiteral("fs-change") && reason != QStringLiteral("fs-change")) {
            existing.value().first = reason;
        }
        return;
    }
    m_scheduled[localInstanceId] = { reason, due };
    emit syncQueued(localInstanceId, reason);
}

void BackgroundSyncManager::onProcessWatchQueue()
{
    if (m_draining) {
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // Find the running instance (if any) to protect its world data.
    QSet<QString> runningIds;
    for (const auto& w : m_watches) {
        if (w.running) {
            runningIds.insert(w.localInstanceId);
        }
    }

    // Entries that cannot run yet are removed while iterating and re-inserted
    // afterwards: modifying m_scheduled during iteration (even re-inserting a
    // just-erased key) may rehash and invalidate the loop iterator.
    QList<QPair<QString, QPair<QString, qint64>>> deferred;

    for (auto it = m_scheduled.begin(); it != m_scheduled.end();) {
        const QString localId = it.key();
        const QString reason = it.value().first;
        const qint64 due = it.value().second;

        if (due > now) {
            ++it;
            continue;
        }
        if (m_pendingSyncs.contains(localId)) {
            ++it;
            continue;
        }

        // Conservative world protection: never push a running instance's
        // saves; the engine will scan everything else.
        if (runningIds.contains(localId) && reason != QStringLiteral("post-exit")) {
            it = m_scheduled.erase(it);
            continue;
        }

        if (m_pendingSyncs.size() >= 4) {
            // Too many concurrent syncs: re-schedule shortly.
            deferred.append({ localId, { reason, now + 2000 } });
            it = m_scheduled.erase(it);
            continue;
        }

        it = m_scheduled.erase(it);

        m_pendingSyncs.insert(localId);
        emit instanceChanged(localId);

        MinecraftInstance* inst = nullptr;
        if (APPLICATION) {
            inst = qobject_cast<MinecraftInstance*>(APPLICATION->instances()->getInstanceById(localId));
        }
        if (!inst) {
            m_pendingSyncs.remove(localId);
            continue;
        }

        // Run the push+pull cycle for this instance on the engine. The heavy
        // work happens on a worker thread; the completion callback (above)
        // clears m_pendingSyncs and schedules retries on failure.
        const bool queued = m_engine->syncInstanceIncremental(inst, reason);
        if (!queued) {
            m_pendingSyncs.remove(localId);
            m_failedOnce.insert(localId);
            if (m_failedOnce.size() > kMaxFailedOnceRetries * 4) {
                m_failedOnce.clear();  // avoid unbounded growth
            }
        }
    }

    for (const auto& entry : deferred) {
        if (!m_scheduled.contains(entry.first)) {
            m_scheduled.insert(entry.first, entry.second);
        }
    }
}

bool BackgroundSyncManager::waitForFileStability(const QString& path, int attempts, int intervalMs)
{
    QFileInfo info(path);
    if (!info.exists()) {
        return false;
    }
    qint64 lastSize = info.size();
    QDateTime lastModified = info.lastModified();

    for (int i = 0; i < attempts; ++i) {
        QThread::msleep(intervalMs);
        info.refresh();
        if (info.size() != lastSize || info.lastModified() != lastModified) {
            lastSize = info.size();
            lastModified = info.lastModified();
            continue;
        }
        return true;
    }
    return false;
}

}  // namespace TeslaSync
