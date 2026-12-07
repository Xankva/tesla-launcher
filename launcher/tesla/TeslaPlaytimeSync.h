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
#include <QString>
#include <QDateTime>
#include <QList>
#include <QMap>
#include <memory>
#include "TeslaAuthManager.h"
#include <QJsonObject>
#include <QTimer>

class MinecraftInstance;

class TeslaPlaytimeSync : public QObject
{
    Q_OBJECT
public:
    enum class SessionState {
        Active,
        Ended,
        Crashed,      // Session ended unexpectedly
        SyncPending,  // Waiting to sync
        Synced
    };
    Q_ENUM(SessionState)

    struct PlaytimeSession {
        QString uuid;
        QString instanceId;
        QString teslaInstanceId;
        QString deviceId;
        QDateTime startTime;
        QDateTime endTime;
        qint64 durationMs = 0;
        SessionState state = SessionState::Active;
        bool synced = false;
        QDateTime syncedAt;
    };

    struct AggregatedPlaytime {
        QString instanceId;
        QString instanceName;
        qint64 localDurationMs = 0;
        qint64 cloudDurationMs = 0;
        qint64 totalDurationMs = 0;
        int sessionCount = 0;
        QDateTime lastPlayed;
        QMap<QString, qint64> perDeviceDuration; // deviceId -> duration
    };

    explicit TeslaPlaytimeSync(TeslaAuthManager* authManager, QObject* parent = nullptr);
    virtual ~TeslaPlaytimeSync() override;

    // Initialize playtime sync
    void initialize();

    //! Override the local persistence file (used by tests for isolation).
    //! Replaces all in-memory state with the contents of the new file.
    void setStoragePath(const QString& path)
    {
        m_storagePath = path;
        m_activeSessions.clear();
        m_completedSessions.clear();
        m_sessionMap.clear();
        loadLocalSessions();
    }
    QString storagePath() const { return m_storagePath; }

    // Start a new playtime session for an instance. localInstanceId is the
    // launcher-side instance id; cloudInstanceId may be empty when the
    // instance is not (yet) linked to the cloud.
    QString startSession(const QString& localInstanceId, const QString& cloudInstanceId = QString());

    // End a playtime session
    void endSession(const QString& sessionUuid);

    //! End the active session for an instance (no-op when none is active).
    void endActiveSession(const QString& localInstanceId);
    //! End every active session (used on graceful shutdown).
    void endAllActiveSessions();

    // Handle crash recovery (called on startup)
    void recoverCrashedSessions();

    // Sync playtime sessions with cloud
    void syncPlaytime();

    // Get aggregated playtime for an instance
    AggregatedPlaytime getAggregatedPlaytime(const QString& instanceId) const;

    // Get all aggregated playtimes
    QList<AggregatedPlaytime> getAllAggregatedPlaytimes() const;

    // Get session history for an instance
    QList<PlaytimeSession> getSessionHistory(const QString& instanceId, int limit = 100) const;

    // Format duration for display
    static QString formatDuration(qint64 milliseconds);

signals:
    void sessionStarted(const QString& sessionUuid, const QString& instanceId);
    void sessionEnded(const QString& sessionUuid, qint64 durationMs);
    void sessionSynced(const QString& sessionUuid);
    void syncCompleted(bool success, const QString& errorMessage = QString());
    void playtimeUpdated(const QString& instanceId);

private slots:
    void onInstanceLaunched(MinecraftInstance* instance);
    void onInstanceClosed(MinecraftInstance* instance);
    void onSyncTimerTimeout();
    void onAuthStateChanged(TeslaAuthManager::AuthState state);

private:
    QJsonObject sessionToJson(const PlaytimeSession& session);
    void loadLocalSessions();
    void saveLocalSessions();
    void submitSessionsToCloud(const QList<PlaytimeSession>& sessions);
    void fetchCloudSessions();
    void mergeCloudSessions(const QList<PlaytimeSession>& cloudSessions);
    void deduplicateSessions();
    void cleanupOldSessions();

    TeslaAuthManager* m_authManager = nullptr;
    QString m_deviceId;

    QMap<QString, PlaytimeSession> m_activeSessions; // instanceId -> session
    QList<PlaytimeSession> m_completedSessions;
    QMap<QString, PlaytimeSession> m_sessionMap; // uuid -> session

    QTimer* m_syncTimer = nullptr;
    bool m_syncInProgress = false;

    // Local storage path
    QString m_storagePath;
};

using TeslaPlaytimeSyncPtr = std::shared_ptr<TeslaPlaytimeSync>;

Q_DECLARE_METATYPE(TeslaPlaytimeSync::SessionState)
Q_DECLARE_METATYPE(TeslaPlaytimeSync::PlaytimeSession)
Q_DECLARE_METATYPE(TeslaPlaytimeSync::AggregatedPlaytime)