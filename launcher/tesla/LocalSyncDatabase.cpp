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

#include "LocalSyncDatabase.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QVariant>

namespace TeslaSync {

namespace {
constexpr int kSchemaVersion = 1;

// Qt's SQLite driver binds a null QString as SQL NULL; normalize to ''.
QString nz(const QString& s) { return s.isNull() ? QString(QLatin1String("")) : s; }
}

LocalSyncDatabase::LocalSyncDatabase(QObject* parent) : QObject(parent) {}

LocalSyncDatabase::~LocalSyncDatabase()
{
    close();
}

QString LocalSyncDatabase::uniqueConnectionString()
{
    static int counter = 0;
    return QString(QStringLiteral("tesla_sync_db_%1")).arg(++counter);
}

bool LocalSyncDatabase::open(const QString& filePath)
{
    QMutexLocker lock(&m_mutex);
    m_lastError.clear();
    if (m_open) {
        close();
    }

    QDir().mkpath(QFileInfo(filePath).absolutePath());

    m_filePath = filePath;
    m_connectionName = uniqueConnectionString();
    auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    db.setDatabaseName(filePath);
    if (!db.open()) {
        m_lastError = db.lastError().text();
        QSqlDatabase::removeDatabase(m_connectionName);
        return false;
    }

    m_db = new QSqlDatabase(db);
    m_open = true;

    // Durability first: a crashed process must never corrupt committed state.
    QSqlQuery pragma(*m_db);
    pragma.exec(QStringLiteral("PRAGMA journal_mode=WAL"));
    pragma.exec(QStringLiteral("PRAGMA synchronous=FULL"));
    pragma.exec(QStringLiteral("PRAGMA foreign_keys=ON"));

    if (!ensureSchema()) {
        close();
        return false;
    }
    return true;
}

void LocalSyncDatabase::close()
{
    if (!m_open) {
        return;
    }
    if (m_db) {
        m_db->close();
        delete m_db;
        m_db = nullptr;
    }
    QSqlDatabase::removeDatabase(m_connectionName);
    m_open = false;
}

bool LocalSyncDatabase::tableExists(const QString& name) const
{
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral("SELECT name FROM sqlite_master WHERE type='table' AND name=:name"));
    q.bindValue(QStringLiteral(":name"), name);
    return q.exec() && q.next();
}

bool LocalSyncDatabase::exec(const QString& sql, const QList<QVariant>& binds) const
{
    QSqlQuery q(*m_db);
    q.prepare(sql);
    for (const auto& b : binds) {
        q.addBindValue(b);
    }
    if (!q.exec()) {
        m_lastError = q.lastError().text();
        qWarning() << "LocalSyncDatabase: failed:" << sql << m_lastError;
        return false;
    }
    return true;
}

bool LocalSyncDatabase::ensureSchema()
{
    // QSqlQuery executes one statement at a time; keep each DDL atomic.
    const QStringList schema = {
        QStringLiteral("CREATE TABLE IF NOT EXISTS device ("
                       "id TEXT PRIMARY KEY,"
                       "name TEXT NOT NULL DEFAULT '',"
                       "platform TEXT NOT NULL DEFAULT '',"
                       "created_at TEXT NOT NULL DEFAULT '')"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS instance_mapping ("
                       "local_instance_id TEXT PRIMARY KEY,"
                       "cloud_instance_id TEXT NOT NULL UNIQUE,"
                       "updated_at TEXT NOT NULL DEFAULT '')"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS base_snapshot ("
                       "cloud_instance_id TEXT PRIMARY KEY,"
                       "snapshot_id TEXT NOT NULL,"
                       "generation INTEGER NOT NULL DEFAULT 0,"
                       "manifest_sha256 TEXT NOT NULL DEFAULT '',"
                       "recorded_at TEXT NOT NULL DEFAULT '')"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS pending_transfer ("
                       "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                       "kind TEXT NOT NULL,"
                       "cloud_instance_id TEXT NOT NULL,"
                       "local_instance_id TEXT NOT NULL DEFAULT '',"
                       "relative_path TEXT NOT NULL,"
                       "sha256 TEXT NOT NULL DEFAULT '',"
                       "size INTEGER NOT NULL DEFAULT 0,"
                       "bytes_done INTEGER NOT NULL DEFAULT 0,"
                       "state TEXT NOT NULL DEFAULT 'pending',"
                       "attempts INTEGER NOT NULL DEFAULT 0,"
                       "last_error TEXT NOT NULL DEFAULT '',"
                       "created_at TEXT NOT NULL DEFAULT '',"
                       "updated_at TEXT NOT NULL DEFAULT '',"
                       "UNIQUE(kind, cloud_instance_id, relative_path))"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS ix_pending_transfer_kind ON pending_transfer(kind, state)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS conflict_record ("
                       "conflict_id TEXT PRIMARY KEY,"
                       "cloud_instance_id TEXT NOT NULL,"
                       "relative_path TEXT NOT NULL,"
                       "local_sha256 TEXT NOT NULL DEFAULT '',"
                       "remote_sha256 TEXT NOT NULL DEFAULT '',"
                       "base_sha256 TEXT NOT NULL DEFAULT '',"
                       "state TEXT NOT NULL DEFAULT 'open',"
                       "resolution TEXT NOT NULL DEFAULT '',"
                       "local_copy_path TEXT NOT NULL DEFAULT '',"
                       "remote_copy_path TEXT NOT NULL DEFAULT '',"
                       "base_copy_path TEXT NOT NULL DEFAULT '',"
                       "created_at TEXT NOT NULL DEFAULT '',"
                       "resolved_at TEXT NOT NULL DEFAULT '')"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS ix_conflict_open ON conflict_record(cloud_instance_id, state)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS playtime_event ("
                       "session_uuid TEXT PRIMARY KEY,"
                       "cloud_instance_id TEXT NOT NULL DEFAULT '',"
                       "device_id TEXT NOT NULL DEFAULT '',"
                       "start_time TEXT NOT NULL DEFAULT '',"
                       "end_time TEXT NOT NULL DEFAULT '',"
                       "duration_ms INTEGER NOT NULL DEFAULT 0,"
                       "status TEXT NOT NULL DEFAULT 'active',"
                       "submitted INTEGER NOT NULL DEFAULT 0,"
                       "last_heartbeat TEXT NOT NULL DEFAULT '')"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS meta ("
                       "key TEXT PRIMARY KEY,"
                       "value TEXT NOT NULL DEFAULT '')"),
    };

    for (const QString& statement : schema) {
        if (!exec(statement)) {
            return false;
        }
    }

    QSqlQuery v(*m_db);
    v.exec(QStringLiteral("PRAGMA user_version"));
    int version = 0;
    if (v.next()) {
        version = v.value(0).toInt();
    }
    if (version < kSchemaVersion) {
        if (!exec(QStringLiteral("PRAGMA user_version=%1").arg(kSchemaVersion))) {
            return false;
        }
    }
    return true;
}

// ---------------- device identity ----------------

void LocalSyncDatabase::setDeviceIdentity(const QString& deviceId, const QString& deviceName, const QString& platform)
{
    QMutexLocker lock(&m_mutex);
    exec(QStringLiteral(
             "INSERT INTO device(id, name, platform, created_at) VALUES(?,?,?,?) "
             "ON CONFLICT(id) DO UPDATE SET name=excluded.name, platform=excluded.platform"),
         { deviceId, deviceName, platform, QDateTime::currentDateTimeUtc().toString(Qt::ISODate) });
}

QString LocalSyncDatabase::deviceId() const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.exec(QStringLiteral("SELECT id FROM device LIMIT 1"));
    return q.next() ? q.value(0).toString() : QString();
}

QString LocalSyncDatabase::deviceName() const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.exec(QStringLiteral("SELECT name FROM device LIMIT 1"));
    return q.next() ? q.value(0).toString() : QString();
}

QString LocalSyncDatabase::platform() const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.exec(QStringLiteral("SELECT platform FROM device LIMIT 1"));
    return q.next() ? q.value(0).toString() : QString();
}

// ---------------- instance mapping ----------------

std::optional<QString> LocalSyncDatabase::cloudInstanceIdFor(const QString& localInstanceId) const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral("SELECT cloud_instance_id FROM instance_mapping WHERE local_instance_id=:l"));
    q.bindValue(QStringLiteral(":l"), localInstanceId);
    if (q.exec() && q.next()) {
        return q.value(0).toString();
    }
    return std::nullopt;
}

std::optional<QString> LocalSyncDatabase::localInstanceIdFor(const QString& cloudInstanceId) const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral("SELECT local_instance_id FROM instance_mapping WHERE cloud_instance_id=:c"));
    q.bindValue(QStringLiteral(":c"), cloudInstanceId);
    if (q.exec() && q.next()) {
        return q.value(0).toString();
    }
    return std::nullopt;
}

bool LocalSyncDatabase::linkInstance(const QString& localInstanceId, const QString& cloudInstanceId)
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO instance_mapping(local_instance_id, cloud_instance_id, updated_at) VALUES(?,?,?) "
        "ON CONFLICT(local_instance_id) DO UPDATE SET cloud_instance_id=excluded.cloud_instance_id, updated_at=excluded.updated_at"));
    q.addBindValue(localInstanceId);
    q.addBindValue(cloudInstanceId);
    q.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    if (!q.exec()) {
        m_lastError = q.lastError().text();
        return false;
    }
    return true;
}

void LocalSyncDatabase::unlinkInstance(const QString& localInstanceId)
{
    QMutexLocker lock(&m_mutex);
    exec(QStringLiteral("DELETE FROM instance_mapping WHERE local_instance_id=?"), { localInstanceId });
}

QList<QString> LocalSyncDatabase::mappedLocalInstances() const
{
    QMutexLocker lock(&m_mutex);
    QList<QString> out;
    QSqlQuery q(*m_db);
    q.exec(QStringLiteral("SELECT local_instance_id FROM instance_mapping ORDER BY local_instance_id"));
    while (q.next()) {
        out.append(q.value(0).toString());
    }
    return out;
}

// ---------------- base snapshot ----------------

std::optional<BaseSnapshotRef> LocalSyncDatabase::baseSnapshot(const QString& cloudInstanceId) const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral(
        "SELECT snapshot_id, generation, manifest_sha256, recorded_at FROM base_snapshot WHERE cloud_instance_id=:c"));
    q.bindValue(QStringLiteral(":c"), cloudInstanceId);
    if (q.exec() && q.next()) {
        BaseSnapshotRef ref;
        ref.cloudInstanceId = cloudInstanceId;
        ref.snapshotId = q.value(0).toString();
        ref.generation = q.value(1).toLongLong();
        ref.manifestSha256 = q.value(2).toString();
        ref.recordedAt = QDateTime::fromString(q.value(3).toString(), Qt::ISODate);
        return ref;
    }
    return std::nullopt;
}

void LocalSyncDatabase::setBaseSnapshot(const BaseSnapshotRef& ref)
{
    QMutexLocker lock(&m_mutex);
    exec(QStringLiteral(
             "INSERT INTO base_snapshot(cloud_instance_id, snapshot_id, generation, manifest_sha256, recorded_at) "
             "VALUES(?,?,?,?,?) ON CONFLICT(cloud_instance_id) DO UPDATE SET snapshot_id=excluded.snapshot_id, "
             "generation=excluded.generation, manifest_sha256=excluded.manifest_sha256, recorded_at=excluded.recorded_at"),
         { nz(ref.cloudInstanceId), nz(ref.snapshotId), ref.generation, nz(ref.manifestSha256),
           QDateTime::currentDateTimeUtc().toString(Qt::ISODate) });
}

// ---------------- pending transfer queue ----------------

qint64 LocalSyncDatabase::upsertPendingTransfer(const PendingTransfer& transfer)
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO pending_transfer(kind, cloud_instance_id, local_instance_id, relative_path, sha256, size, bytes_done, "
        "state, attempts, last_error, created_at, updated_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?) "
        "ON CONFLICT(kind, cloud_instance_id, relative_path) DO UPDATE SET sha256=excluded.sha256, size=excluded.size, "
        "state=excluded.state, attempts=excluded.attempts, last_error=excluded.last_error, updated_at=excluded.updated_at"));
    const QString now = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    q.addBindValue(nz(transfer.kind));
    q.addBindValue(nz(transfer.cloudInstanceId));
    q.addBindValue(nz(transfer.localInstanceId));
    q.addBindValue(nz(transfer.relativePath));
    q.addBindValue(nz(transfer.sha256));
    q.addBindValue(transfer.size);
    q.addBindValue(transfer.bytesDone);
    q.addBindValue(nz(transfer.state.isEmpty() ? QStringLiteral("pending") : transfer.state));
    q.addBindValue(transfer.attempts);
    q.addBindValue(nz(transfer.lastError));
    q.addBindValue(transfer.createdAt.isValid() ? transfer.createdAt.toString(Qt::ISODate) : now);
    q.addBindValue(now);
    if (!q.exec()) {
        m_lastError = q.lastError().text();
        qWarning() << "LocalSyncDatabase: upsertPendingTransfer failed:" << m_lastError;
        return -1;
    }
    return q.lastInsertId().toLongLong();
}

bool LocalSyncDatabase::updatePendingTransferProgress(qint64 id, qint64 bytesDone, const QString& state, const QString& error)
{
    QMutexLocker lock(&m_mutex);
    return exec(QStringLiteral(
                    "UPDATE pending_transfer SET bytes_done=?, state=?, last_error=?, updated_at=? WHERE id=?"),
                { bytesDone, nz(state), nz(error), QDateTime::currentDateTimeUtc().toString(Qt::ISODate), id });
}

bool LocalSyncDatabase::removePendingTransfer(qint64 id)
{
    QMutexLocker lock(&m_mutex);
    return exec(QStringLiteral("DELETE FROM pending_transfer WHERE id=?"), { id });
}

static PendingTransfer transferFromQuery(QSqlQuery& q)
{
    PendingTransfer t;
    t.id = q.value(0).toLongLong();
    t.kind = q.value(1).toString();
    t.cloudInstanceId = q.value(2).toString();
    t.localInstanceId = q.value(3).toString();
    t.relativePath = q.value(4).toString();
    t.sha256 = q.value(5).toString();
    t.size = q.value(6).toLongLong();
    t.bytesDone = q.value(7).toLongLong();
    t.state = q.value(8).toString();
    t.attempts = q.value(9).toInt();
    t.lastError = q.value(10).toString();
    t.createdAt = QDateTime::fromString(q.value(11).toString(), Qt::ISODate);
    t.updatedAt = QDateTime::fromString(q.value(12).toString(), Qt::ISODate);
    return t;
}

QList<PendingTransfer> LocalSyncDatabase::pendingTransfers(const QString& kind, const QString& cloudInstanceId) const
{
    QMutexLocker lock(&m_mutex);
    QList<PendingTransfer> out;
    QString sql = QStringLiteral(
        "SELECT id, kind, cloud_instance_id, local_instance_id, relative_path, sha256, size, bytes_done, state, attempts, "
        "last_error, created_at, updated_at FROM pending_transfer");
    bool hasWhere = false;
    if (!kind.isEmpty()) {
        sql += hasWhere ? QStringLiteral(" AND") : QStringLiteral(" WHERE");
        sql += QStringLiteral(" kind=:kind");
        hasWhere = true;
    }
    if (!cloudInstanceId.isEmpty()) {
        sql += hasWhere ? QStringLiteral(" AND") : QStringLiteral(" WHERE");
        sql += QStringLiteral(" cloud_instance_id=:cid");
        hasWhere = true;
    }
    sql += QStringLiteral(" ORDER BY id");
    QSqlQuery q(*m_db);
    q.prepare(sql);
    if (!kind.isEmpty()) {
        q.bindValue(QStringLiteral(":kind"), kind);
    }
    if (!cloudInstanceId.isEmpty()) {
        q.bindValue(QStringLiteral(":cid"), cloudInstanceId);
    }
    if (q.exec()) {
        while (q.next()) {
            out.append(transferFromQuery(q));
        }
    }
    return out;
}

int LocalSyncDatabase::pendingTransferCount(const QString& kind) const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    if (kind.isEmpty()) {
        q.exec(QStringLiteral("SELECT COUNT(*) FROM pending_transfer"));
    } else {
        q.prepare(QStringLiteral("SELECT COUNT(*) FROM pending_transfer WHERE kind=:k"));
        q.bindValue(QStringLiteral(":k"), kind);
    }
    return q.exec() && q.next() ? q.value(0).toInt() : 0;
}

qint64 LocalSyncDatabase::pendingTransferBytes(const QString& kind) const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    if (kind.isEmpty()) {
        q.exec(QStringLiteral("SELECT COALESCE(SUM(size - bytes_done), 0) FROM pending_transfer"));
    } else {
        q.prepare(QStringLiteral("SELECT COALESCE(SUM(size - bytes_done), 0) FROM pending_transfer WHERE kind=:k"));
        q.bindValue(QStringLiteral(":k"), kind);
    }
    return q.exec() && q.next() ? q.value(0).toLongLong() : 0;
}

qint64 LocalSyncDatabase::totalPendingUploadBytes() const
{
    return pendingTransferBytes(QStringLiteral("upload"));
}

// ---------------- conflicts ----------------

bool LocalSyncDatabase::upsertConflict(const ConflictRecord& record)
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO conflict_record(conflict_id, cloud_instance_id, relative_path, local_sha256, remote_sha256, base_sha256, "
        "state, resolution, local_copy_path, remote_copy_path, base_copy_path, created_at, resolved_at) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?) "
        "ON CONFLICT(conflict_id) DO UPDATE SET state=excluded.state, resolution=excluded.resolution, "
        "local_copy_path=excluded.local_copy_path, remote_copy_path=excluded.remote_copy_path, "
        "base_copy_path=excluded.base_copy_path, resolved_at=excluded.resolved_at"));
    q.addBindValue(nz(record.conflictId));
    q.addBindValue(nz(record.cloudInstanceId));
    q.addBindValue(nz(record.relativePath));
    q.addBindValue(nz(record.localSha256));
    q.addBindValue(nz(record.remoteSha256));
    q.addBindValue(nz(record.baseSha256));
    q.addBindValue(nz(record.state));
    q.addBindValue(nz(record.resolution));
    q.addBindValue(nz(record.localCopyPath));
    q.addBindValue(nz(record.remoteCopyPath));
    q.addBindValue(nz(record.baseCopyPath));
    q.addBindValue(nz(record.createdAt.isValid() ? record.createdAt.toString(Qt::ISODate)
                                                 : QDateTime::currentDateTimeUtc().toString(Qt::ISODate)));
    q.addBindValue(nz(record.resolvedAt.isValid() ? record.resolvedAt.toString(Qt::ISODate) : QString()));
    if (!q.exec()) {
        m_lastError = q.lastError().text();
        return false;
    }
    return true;
}

static ConflictRecord conflictFromQuery(QSqlQuery& q)
{
    ConflictRecord r;
    r.conflictId = q.value(0).toString();
    r.cloudInstanceId = q.value(1).toString();
    r.relativePath = q.value(2).toString();
    r.localSha256 = q.value(3).toString();
    r.remoteSha256 = q.value(4).toString();
    r.baseSha256 = q.value(5).toString();
    r.state = q.value(6).toString();
    r.resolution = q.value(7).toString();
    r.localCopyPath = q.value(8).toString();
    r.remoteCopyPath = q.value(9).toString();
    r.baseCopyPath = q.value(10).toString();
    r.createdAt = QDateTime::fromString(q.value(11).toString(), Qt::ISODate);
    r.resolvedAt = QDateTime::fromString(q.value(12).toString(), Qt::ISODate);
    return r;
}

static const QString kConflictSelect = QStringLiteral(
    "SELECT conflict_id, cloud_instance_id, relative_path, local_sha256, remote_sha256, base_sha256, state, resolution, "
    "local_copy_path, remote_copy_path, base_copy_path, created_at, resolved_at FROM conflict_record");

std::optional<ConflictRecord> LocalSyncDatabase::conflict(const QString& conflictId) const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(kConflictSelect + QStringLiteral(" WHERE conflict_id=:id"));
    q.bindValue(QStringLiteral(":id"), conflictId);
    if (q.exec() && q.next()) {
        return conflictFromQuery(q);
    }
    return std::nullopt;
}

QList<ConflictRecord> LocalSyncDatabase::conflicts(const QString& cloudInstanceId, bool openOnly) const
{
    QMutexLocker lock(&m_mutex);
    QList<ConflictRecord> out;
    QString sql = kConflictSelect + QStringLiteral(" WHERE 1=1");
    if (!cloudInstanceId.isEmpty()) {
        sql += QStringLiteral(" AND cloud_instance_id=:cid");
    }
    if (openOnly) {
        sql += QStringLiteral(" AND state='open'");
    }
    sql += QStringLiteral(" ORDER BY created_at");
    QSqlQuery q(*m_db);
    q.prepare(sql);
    if (!cloudInstanceId.isEmpty()) {
        q.bindValue(QStringLiteral(":cid"), cloudInstanceId);
    }
    if (q.exec()) {
        while (q.next()) {
            out.append(conflictFromQuery(q));
        }
    }
    return out;
}

bool LocalSyncDatabase::resolveConflict(const QString& conflictId, const QString& resolution)
{
    QMutexLocker lock(&m_mutex);
    return exec(QStringLiteral("UPDATE conflict_record SET state='resolved', resolution=?, resolved_at=? WHERE conflict_id=?"),
                { resolution, QDateTime::currentDateTimeUtc().toString(Qt::ISODate), conflictId });
}

int LocalSyncDatabase::openConflictCount() const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.exec(QStringLiteral("SELECT COUNT(*) FROM conflict_record WHERE state='open'"));
    return q.exec() && q.next() ? q.value(0).toInt() : 0;
}

// ---------------- playtime ----------------

bool LocalSyncDatabase::upsertPlaytimeEvent(const PlaytimeEvent& event)
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO playtime_event(session_uuid, cloud_instance_id, device_id, start_time, end_time, duration_ms, status, "
        "submitted, last_heartbeat) VALUES(?,?,?,?,?,?,?,?,?) "
        "ON CONFLICT(session_uuid) DO UPDATE SET end_time=excluded.end_time, duration_ms=excluded.duration_ms, "
        "status=excluded.status, submitted=excluded.submitted, last_heartbeat=excluded.last_heartbeat"));
    q.addBindValue(nz(event.sessionUuid));
    q.addBindValue(nz(event.cloudInstanceId));
    q.addBindValue(nz(event.deviceId));
    q.addBindValue(nz(event.startTime.isValid() ? event.startTime.toString(Qt::ISODate) : QString()));
    q.addBindValue(nz(event.endTime.isValid() ? event.endTime.toString(Qt::ISODate) : QString()));
    q.addBindValue(event.durationMs);
    q.addBindValue(nz(event.status));
    q.addBindValue(event.submitted ? 1 : 0);
    q.addBindValue(nz(event.lastHeartbeat.isValid() ? event.lastHeartbeat.toString(Qt::ISODate) : QString()));
    if (!q.exec()) {
        m_lastError = q.lastError().text();
        return false;
    }
    return true;
}

static PlaytimeEvent playtimeFromQuery(QSqlQuery& q)
{
    PlaytimeEvent e;
    e.sessionUuid = q.value(0).toString();
    e.cloudInstanceId = q.value(1).toString();
    e.deviceId = q.value(2).toString();
    e.startTime = QDateTime::fromString(q.value(3).toString(), Qt::ISODate);
    e.endTime = QDateTime::fromString(q.value(4).toString(), Qt::ISODate);
    e.durationMs = q.value(5).toLongLong();
    e.status = q.value(6).toString();
    e.submitted = q.value(7).toInt() != 0;
    e.lastHeartbeat = QDateTime::fromString(q.value(8).toString(), Qt::ISODate);
    return e;
}

std::optional<PlaytimeEvent> LocalSyncDatabase::playtimeEvent(const QString& sessionUuid) const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral(
        "SELECT session_uuid, cloud_instance_id, device_id, start_time, end_time, duration_ms, status, submitted, "
        "last_heartbeat FROM playtime_event WHERE session_uuid=:u"));
    q.bindValue(QStringLiteral(":u"), sessionUuid);
    if (q.exec() && q.next()) {
        return playtimeFromQuery(q);
    }
    return std::nullopt;
}

QList<PlaytimeEvent> LocalSyncDatabase::unsubmittedPlaytimeEvents() const
{
    QMutexLocker lock(&m_mutex);
    QList<PlaytimeEvent> out;
    QSqlQuery q(*m_db);
    q.exec(QStringLiteral(
        "SELECT session_uuid, cloud_instance_id, device_id, start_time, end_time, duration_ms, status, submitted, "
        "last_heartbeat FROM playtime_event WHERE submitted=0 AND status!='active' ORDER BY start_time"));
    while (q.next()) {
        out.append(playtimeFromQuery(q));
    }
    return out;
}

bool LocalSyncDatabase::markPlaytimeSubmitted(const QString& sessionUuid)
{
    QMutexLocker lock(&m_mutex);
    return exec(QStringLiteral("UPDATE playtime_event SET submitted=1 WHERE session_uuid=?"), { sessionUuid });
}

QList<PlaytimeEvent> LocalSyncDatabase::activePlaytimeEvents() const
{
    QMutexLocker lock(&m_mutex);
    QList<PlaytimeEvent> out;
    QSqlQuery q(*m_db);
    q.exec(QStringLiteral(
        "SELECT session_uuid, cloud_instance_id, device_id, start_time, end_time, duration_ms, status, submitted, "
        "last_heartbeat FROM playtime_event WHERE status='active'"));
    while (q.next()) {
        out.append(playtimeFromQuery(q));
    }
    return out;
}

void LocalSyncDatabase::cleanupPlaytimeEvents(int keepDays)
{
    QMutexLocker lock(&m_mutex);
    const QString cutoff = QDateTime::currentDateTimeUtc().addDays(-keepDays).toString(Qt::ISODate);
    exec(QStringLiteral("DELETE FROM playtime_event WHERE submitted=1 AND end_time < ? AND status!='active'"), { cutoff });
}

// ---------------- meta ----------------

void LocalSyncDatabase::setMeta(const QString& key, const QString& value)
{
    QMutexLocker lock(&m_mutex);
    exec(QStringLiteral("INSERT INTO meta(key, value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value"),
         { key, value });
}

QString LocalSyncDatabase::meta(const QString& key, const QString& fallback) const
{
    QMutexLocker lock(&m_mutex);
    QSqlQuery q(*m_db);
    q.prepare(QStringLiteral("SELECT value FROM meta WHERE key=:k"));
    q.bindValue(QStringLiteral(":k"), key);
    if (q.exec() && q.next()) {
        return q.value(0).toString();
    }
    return fallback;
}

void LocalSyncDatabase::flush()
{
    QMutexLocker lock(&m_mutex);
    if (!m_open || !m_db) {
        return;
    }
    QSqlQuery q(*m_db);
    q.exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"));
}

}  // namespace TeslaSync
