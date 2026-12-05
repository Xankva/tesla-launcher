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
#include <QMutex>
#include <QVariantMap>
#include <optional>

class QSqlDatabase;
class QSqlQuery;

namespace TeslaSync {

//! A single pending/queued transfer tracked durably so it survives crashes.
struct PendingTransfer {
    qint64 id = 0;
    QString kind;               // "upload" | "download"
    QString cloudInstanceId;
    QString localInstanceId;
    QString relativePath;       // normalized '/'-separated path
    QString sha256;             // expected content hash ("" when unknown)
    qint64 size = 0;
    qint64 bytesDone = 0;
    QString state;              // "pending" | "running" | "failed" | "done"
    int attempts = 0;
    QString lastError;
    QDateTime createdAt;
    QDateTime updatedAt;
};

//! Persistent conflict record; survives restarts until resolved.
struct ConflictRecord {
    QString conflictId;         // UUID
    QString cloudInstanceId;
    QString relativePath;
    QString localSha256;
    QString remoteSha256;
    QString baseSha256;
    QString state;              // "open" | "resolved"
    QString resolution;         // "" | "keep_local" | "keep_remote" | "keep_both"
    QString localCopyPath;      // preserved copy (may be empty)
    QString remoteCopyPath;
    QString baseCopyPath;
    QDateTime createdAt;
    QDateTime resolvedAt;
};

//! Persistent playtime event used to guarantee exactly-once submission.
struct PlaytimeEvent {
    QString sessionUuid;        // primary key
    QString cloudInstanceId;
    QString deviceId;
    QDateTime startTime;
    QDateTime endTime;          // invalid while active
    qint64 durationMs = 0;
    QString status;             // "active" | "finished" | "crashed"
    bool submitted = false;
    QDateTime lastHeartbeat;
};

//! Base-snapshot reference: the last snapshot this device knows is fully synced.
struct BaseSnapshotRef {
    QString cloudInstanceId;
    QString snapshotId;
    qint64 generation = 0;
    QString manifestSha256;     // hash of the manifest blob
    QDateTime recordedAt;
};

//! Durable client-side synchronization state (SQLite).
//!
//! All state the sync engine needs to recover from a crash lives here:
//! instance identity mapping, base snapshot references, pending transfer
//! queues, interrupted transfers, conflict records and playtime events.
class LocalSyncDatabase : public QObject {
    Q_OBJECT
   public:
    explicit LocalSyncDatabase(QObject* parent = nullptr);
    ~LocalSyncDatabase() override;

    //! Open (creating if needed) the database at path. Returns false on failure.
    bool open(const QString& filePath);
    void close();
    bool isOpen() const { return m_open; }
    QString filePath() const { return m_filePath; }
    QString lastError() const { return m_lastError; }

    // ---- device identity -------------------------------------------------
    void setDeviceIdentity(const QString& deviceId, const QString& deviceName, const QString& platform);
    QString deviceId() const;
    QString deviceName() const;
    QString platform() const;

    // ---- instance mapping (local <-> cloud, rename-safe) -----------------
    //! Returns the cloud instance id mapped to the local instance, if any.
    std::optional<QString> cloudInstanceIdFor(const QString& localInstanceId) const;
    //! Reverse lookup: local instance for a cloud instance id.
    std::optional<QString> localInstanceIdFor(const QString& cloudInstanceId) const;
    //! Create or update the mapping. Returns false on constraint failure
    //! (e.g. cloud instance already mapped to another local instance).
    bool linkInstance(const QString& localInstanceId, const QString& cloudInstanceId);
    //! Remove mapping (instance deleted locally).
    void unlinkInstance(const QString& localInstanceId);
    //! All known local instance ids with a cloud mapping.
    QList<QString> mappedLocalInstances() const;

    // ---- base snapshot references ----------------------------------------
    std::optional<BaseSnapshotRef> baseSnapshot(const QString& cloudInstanceId) const;
    void setBaseSnapshot(const BaseSnapshotRef& ref);

    // ---- pending transfer queue ------------------------------------------
    //! Insert or update a pending transfer keyed on (kind, cloudInstanceId,
    //! relativePath). Returns the row id.
    qint64 upsertPendingTransfer(const PendingTransfer& transfer);
    bool updatePendingTransferProgress(qint64 id, qint64 bytesDone, const QString& state, const QString& error = QString());
    bool removePendingTransfer(qint64 id);
    //! Queue rows in creation order, optionally filtered.
    QList<PendingTransfer> pendingTransfers(const QString& kind = QString(), const QString& cloudInstanceId = QString()) const;
    int pendingTransferCount(const QString& kind = QString()) const;
    qint64 pendingTransferBytes(const QString& kind = QString()) const;

    // ---- conflicts ---------------------------------------------------------
    bool upsertConflict(const ConflictRecord& record);
    std::optional<ConflictRecord> conflict(const QString& conflictId) const;
    QList<ConflictRecord> conflicts(const QString& cloudInstanceId = QString(), bool openOnly = false) const;
    bool resolveConflict(const QString& conflictId, const QString& resolution);
    int openConflictCount() const;

    // ---- playtime ----------------------------------------------------------
    bool upsertPlaytimeEvent(const PlaytimeEvent& event);
    std::optional<PlaytimeEvent> playtimeEvent(const QString& sessionUuid) const;
    //! Unsubmitted finished (or crashed) sessions, oldest first.
    QList<PlaytimeEvent> unsubmittedPlaytimeEvents() const;
    bool markPlaytimeSubmitted(const QString& sessionUuid);
    QList<PlaytimeEvent> activePlaytimeEvents() const;
    void cleanupPlaytimeEvents(int keepDays = 365);

    // ---- misc key/value state ---------------------------------------------
    void setMeta(const QString& key, const QString& value);
    QString meta(const QString& key, const QString& fallback = QString()) const;

    // ---- maintenance --------------------------------------------------------
    //! Flush any journal, checkpoint WAL. Call on graceful shutdown.
    void flush();
    //! Total bytes stored by pending uploads (for exit progress).
    qint64 totalPendingUploadBytes() const;

   private:
    bool ensureSchema();
    bool exec(const QString& sql, const QList<QVariant>& binds = QList<QVariant>()) const;
    bool tableExists(const QString& name) const;
    QString uniqueConnectionString();

    QString m_filePath;
    QString m_connectionName;
    QSqlDatabase* m_db = nullptr;   // wrapped; raw pointer to avoid including QSqlDatabase in header
    mutable QMutex m_mutex;
    bool m_open = false;
    mutable QString m_lastError;  // written by const exec() helpers
};

}  // namespace TeslaSync

Q_DECLARE_METATYPE(TeslaSync::PendingTransfer)
Q_DECLARE_METATYPE(TeslaSync::ConflictRecord)
Q_DECLARE_METATYPE(TeslaSync::PlaytimeEvent)
