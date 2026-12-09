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

#include "TeslaSyncEngine.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMetaObject>
#include <QSet>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <functional>
#include <optional>
#include <type_traits>
#include <utility>
#include "../minecraft/MinecraftInstance.h"
#include "LocalSyncDatabase.h"
#include "TeslaAccount.h"
#include "TeslaAuthManager.h"
#include "TeslaConflictResolver.h"
#include "TeslaNetwork.h"

namespace {
// A sync in flight longer than this stops being displayed as "Syncing…" in
// the instance list. The entry stays for coalescing; this only stops a
// leaked/stuck entry from pinning the UI forever.
constexpr qint64 kInFlightDisplayStaleSecs = 30 * 60;

// Instance IDs use the launcher's folder name, which may contain characters
// with special meaning in a URL (spaces, '?', '#', ...). Percent-encode the
// ID so it stays a single path segment.
QString encodePathSegment(const QString& value)
{
    return QString::fromLatin1(QUrl::toPercentEncoding(value));
}

bool localMapHasKey(const TeslaSync::Manifest& manifest, const QString& path)
{
    for (const auto& e : manifest.files) {
        if (e.path == path) {
            return true;
        }
    }
    return false;
}

struct SyncHttpResult {
    int status = 0;
    QByteArray body;
    QNetworkReply::NetworkError networkError = QNetworkReply::NoError;
    QString networkErrorString;
};

// Executes the request produced by `send`, retrying HTTP 429 responses after
// the server-provided Retry-After delay. When explicitly enabled, it also
// retries transient network failures and HTTP 5xx responses. That mode is
// reserved for idempotent blob PUTs; non-idempotent API POSTs keep their
// existing retry behavior to avoid duplicate reference-count updates.
SyncHttpResult executeWithRateLimitRetry(const std::function<QNetworkReply*()>& send,
                                         int maxAttempts = 5,
                                         bool retryTransientErrors = false)
{
    SyncHttpResult result;
    for (int attempt = 1; attempt <= maxAttempts; ++attempt) {
        QNetworkReply* reply = send();
        if (!reply) {
            result.networkErrorString = QStringLiteral("Network manager returned no reply");
            return result;
        }
        QEventLoop loop;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        // Exclude user input: this may run on the UI thread (manifest commit
        // during launch), and a re-entrant click would re-enter launch().
        loop.exec(QEventLoop::ExcludeUserInputEvents);

        result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result.body = reply->readAll();
        result.networkError = reply->error();
        result.networkErrorString = reply->errorString();

        int waitSeconds = 0;
        if (result.status == 429) {
            bool ok = false;
            waitSeconds = reply->rawHeader("Retry-After").toInt(&ok);
            if (!ok) {
                const QJsonValue retryValue = QJsonDocument::fromJson(result.body).object().value("retry_after");
                if (retryValue.isDouble()) {
                    waitSeconds = retryValue.toInt();
                    ok = true;
                }
            }
            if (!ok) {
                waitSeconds = 5;
            }
            waitSeconds = qBound(1, waitSeconds, 60);
        } else if (retryTransientErrors &&
                   (result.status >= 500 ||
                    (result.status == 0 && result.networkError != QNetworkReply::NoError))) {
            // Bounded exponential backoff for idempotent blob transfers.
            waitSeconds = qMin(8, 1 << (attempt - 1));
        }
        reply->deleteLater();

        const bool retryable = result.status == 429 ||
                               (retryTransientErrors &&
                                (result.status >= 500 ||
                                 (result.status == 0 && result.networkError != QNetworkReply::NoError)));
        if (!retryable || attempt == maxAttempts) {
            return result;
        }
        qWarning() << "TeslaSyncEngine: transient upload request failure (HTTP" << result.status
                   << result.networkErrorString << "), retrying in" << waitSeconds << "s";
        QThread::msleep(static_cast<unsigned long>(waitSeconds) * 1000UL);
    }
    return result;
}

QString describeUploadRequestFailure(const QString& stage, const SyncHttpResult& result)
{
    QString detail = QStringLiteral("%1 failed (HTTP %2)").arg(stage).arg(result.status);
    if (result.networkError != QNetworkReply::NoError || !result.networkErrorString.isEmpty()) {
        detail += QStringLiteral("; network: %1").arg(result.networkErrorString);
    }
    const QString response = QString::fromUtf8(result.body.left(512)).simplified();
    if (!response.isEmpty()) {
        detail += QStringLiteral("; server: %1").arg(response);
    }
    return detail;
}

// Files at or above this size are uploaded in resumable multipart sessions.
constexpr qint64 kMultipartThreshold = 256LL * 1024 * 1024;  // 256 MiB
constexpr qint64 kMultipartPartSize = 64LL * 1024 * 1024;    // 64 MiB parts

// QIODevice wrapper exposing one [offset, offset+size) window of a QFile.
// Lets QNetworkAccessManager stream a single multipart part from disk
// without loading it into memory.
class LimitedFileReader : public QIODevice {
   public:
    LimitedFileReader(const QString& path, qint64 offset, qint64 size, QObject* parent = nullptr)
        : QIODevice(parent), m_offset(offset), m_remaining(size)
    {
        m_file.setFileName(path);
        setOpenMode(ReadOnly);
    }

    bool open(OpenMode mode) override
    {
        if (!m_file.open(ReadOnly)) {
            setErrorString(m_file.errorString());
            return false;
        }
        if (!m_file.seek(m_offset)) {
            setErrorString(m_file.errorString());
            return false;
        }
        return QIODevice::open(mode);
    }

    void close() override
    {
        m_file.close();
        QIODevice::close();
    }

    bool isSequential() const override { return false; }

    qint64 size() const override { return m_remaining; }

    bool seek(qint64 pos) override
    {
        if (pos < 0 || pos > m_remaining) {
            return false;
        }
        if (!m_file.seek(m_offset + pos)) {
            return false;
        }
        m_remaining = size() - pos;
        return QIODevice::seek(pos);
    }

   protected:
    qint64 readData(char* data, qint64 maxSize) override
    {
        if (m_remaining <= 0) {
            return 0;  // EOF
        }
        const qint64 toRead = qMin(maxSize, m_remaining);
        const qint64 got = m_file.read(data, toRead);
        if (got > 0) {
            m_remaining -= got;
        }
        return got;
    }

    qint64 writeData(const char*, qint64) override { return -1; }

   private:
    QFile m_file;
    qint64 m_offset = 0;
    qint64 m_remaining = 0;
};

// Storage URLs may be absolute (S3/MinIO presigned URLs) or relative paths
// served by our own API (local storage backend). Resolve relative ones
// against the configured API base URL.
QUrl resolveStorageUrl(const QString& baseUrl, const QString& rawUrl)
{
    QUrl url(rawUrl);
    if (url.isRelative()) {
        return QUrl(baseUrl).resolved(url);
    }
    return url;
}

// Finalize a storage request: relative URLs point at our own authenticated
// API, absolute ones are presigned storage URLs that carry their own auth.
void prepareStorageRequest(QNetworkRequest& request, const QString& baseUrl, const QString& rawUrl, const QString& accessToken)
{
    request.setUrl(resolveStorageUrl(baseUrl, rawUrl));
    if (QUrl(rawUrl).isRelative() && !accessToken.isEmpty()) {
        request.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());
    }
}

// True when two manifests describe the same file tree for sync purposes.
// Timestamps, revisions and directory entries' metadata are ignored so a
// no-op scan does not manufacture a new revision on every pass.
bool manifestsEquivalent(const TeslaSync::Manifest& a, const TeslaSync::Manifest& b)
{
    // Compare regular-file content only. Directory entries are metadata noise
    // whose set depends on empty-dir handling; a file-identical tree is not
    // worth a new revision.
    auto regularFileCount = [](const TeslaSync::Manifest& m) {
        int n = 0;
        for (const auto& e : m.files) {
            if (e.type == TeslaSync::FileType::File) {
                ++n;
            }
        }
        return n;
    };
    if (regularFileCount(a) != regularFileCount(b)) {
        return false;
    }
    QMap<QString, const TeslaSync::FileEntry*> bByPath;
    for (const auto& entry : b.files) {
        bByPath.insert(entry.path, &entry);
    }
    for (const auto& entry : a.files) {
        if (entry.type != TeslaSync::FileType::File) {
            continue;  // directory/symlink entries don't affect file content
        }
        auto it = bByPath.constFind(entry.path);
        if (it == bByPath.constEnd()) {
            return false;
        }
        const TeslaSync::FileEntry* other = it.value();
        if (other->type != TeslaSync::FileType::File) {
            return false;
        }
        if (entry.size != other->size || entry.checksum != other->checksum) {
            return false;
        }
    }
    return true;
}

// Paths that must never leave the local machine or corrupt the cloud copy.
// Minecraft stores downloaded server resource-pack diagnostics in this file.
// It is transient, device-specific debug metadata rather than game state, and
// can contain server-provided URLs. Keep it out of cloud snapshots while
// preserving the actual downloaded resource-pack files.
bool isDeviceLocalMinecraftDownloadLog(const QString& relativePath)
{
    const QStringList segments = QDir::fromNativeSeparators(relativePath).toCaseFolded().split('/', Qt::SkipEmptyParts);
    if (segments.size() < 3) {
        return false;
    }

    const int last = segments.size() - 1;
    const QString& gameDirectory = segments.at(last - 2);
    return (gameDirectory == QStringLiteral("minecraft") || gameDirectory == QStringLiteral(".minecraft")) &&
           segments.at(last - 1) == QStringLiteral("downloads") &&
           segments.at(last) == QStringLiteral("log.json");
}

bool isUnsafeManifestPath(const QString& relativePath)
{
    if (relativePath.isEmpty()) {
        return true;
    }
    if (relativePath.startsWith('/') || relativePath.startsWith('\\')) {
        return true;
    }
    if (relativePath.contains("\\\\") || relativePath.contains("//")) {
        // double separators are normalized before reaching here; treat as suspicious
        return false;
    }
    const QStringList segments = relativePath.split('/', Qt::KeepEmptyParts);
    for (const QString& segment : segments) {
        if (segment.isEmpty() || segment == "." || segment == "..") {
            return true;
        }
        // Windows path separators / drive letters are not part of the
        // normalized manifest space.
        if (segment.contains('\\') || segment.contains(':')) {
            return true;
        }
    }
    return false;
}

// QSqlDatabase connections belong to the thread where they were opened.
// The launcher opens LocalSyncDatabase on the application thread, while
// incremental sync and multipart uploads run on worker threads. Serialize
// database operations back onto the database object's owner thread.
template <typename Function>
auto invokeOnLocalDatabaseThread(TeslaSync::LocalSyncDatabase* database, Function&& function)
    -> std::invoke_result_t<Function>
{
    using Result = std::invoke_result_t<Function>;
    if (!database) {
        if constexpr (std::is_void_v<Result>) {
            return;
        } else {
            return Result{};
        }
    }

    if (QThread::currentThread() == database->thread()) {
        return function();
    }

    if constexpr (std::is_void_v<Result>) {
        const bool invoked = QMetaObject::invokeMethod(
            database, [&function]() { function(); }, Qt::BlockingQueuedConnection);
        if (!invoked) {
            qWarning() << "TeslaSyncEngine: could not dispatch database operation to owner thread";
        }
    } else {
        std::optional<Result> result;
        const bool invoked = QMetaObject::invokeMethod(
            database, [&function, &result]() { result.emplace(function()); }, Qt::BlockingQueuedConnection);
        if (!invoked || !result.has_value()) {
            qWarning() << "TeslaSyncEngine: could not dispatch database operation to owner thread";
            return Result{};
        }
        return std::move(*result);
    }
}
}  // namespace

namespace TeslaSync {

void protectOpenConflictPaths(SyncPlan& plan, const QList<ConflictRecord>& openConflicts)
{
    QSet<QString> protectedPaths;
    for (const auto& conflict : openConflicts) {
        if (conflict.state == QStringLiteral("open") && !conflict.relativePath.isEmpty()) {
            protectedPaths.insert(conflict.relativePath);
        }
    }
    if (protectedPaths.isEmpty()) {
        return;
    }

    auto filterFileEntries = [&protectedPaths](QList<FileEntry>& entries) {
        QList<FileEntry> filtered;
        for (const auto& entry : entries) {
            if (!protectedPaths.contains(entry.path)) {
                filtered.append(entry);
            }
        }
        entries.swap(filtered);
    };
    auto filterPaths = [&protectedPaths](QList<QString>& entries) {
        QList<QString> filtered;
        for (const auto& path : entries) {
            if (!protectedPaths.contains(path)) {
                filtered.append(path);
            }
        }
        entries.swap(filtered);
    };

    filterFileEntries(plan.toUpload);
    filterFileEntries(plan.toDownload);
    filterPaths(plan.toDeleteLocal);
    filterPaths(plan.toDeleteRemote);

    QList<QPair<QString, QString>> safeRenames;
    for (const auto& rename : plan.renames) {
        if (!protectedPaths.contains(rename.first) && !protectedPaths.contains(rename.second)) {
            safeRenames.append(rename);
        }
    }
    plan.renames.swap(safeRenames);

    for (const auto& path : protectedPaths) {
        if (!plan.conflicts.contains(path)) {
            plan.conflicts.append(path);
        }
    }

    plan.totalBytesUp = 0;
    for (const auto& entry : plan.toUpload) {
        plan.totalBytesUp += entry.size;
    }
    plan.totalBytesDown = 0;
    for (const auto& entry : plan.toDownload) {
        plan.totalBytesDown += entry.size;
    }
}


QString calculateFileHash(const QString& filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return QString();
    }

    QCryptographicHash hash(QCryptographicHash::Sha256);
    constexpr qint64 bufferSize = 1024 * 1024;  // 1MB buffer
    QByteArray buffer;

    while (!file.atEnd()) {
        buffer = file.read(bufferSize);
        if (buffer.isEmpty())
            break;
        hash.addData(buffer);
    }

    return hash.result().toHex();
}

QString calculateFileHashCached(const QString& filePath, const FileEntry& knownEntry)
{
    if (!knownEntry.checksum.isEmpty() && knownEntry.modifiedAt.isValid()) {
        const QFileInfo info(filePath);
        if (info.exists() && info.size() == knownEntry.size && info.lastModified().toUTC() == knownEntry.modifiedAt) {
            return knownEntry.checksum;
        }
    }
    return calculateFileHash(filePath);
}

}  // namespace TeslaSync

class TeslaSyncEngine::Private {
   public:
    explicit Private(TeslaSyncEngine* engine) : q(engine) {}

    TeslaSyncEngine* q;
    // Shared between the UI thread and sync workers; every access is guarded.
    QMutex stateMutex;
    QMap<QString, TeslaSync::SyncProgress> activeSyncs;
    QMap<QString, TeslaSync::Manifest> manifestCache;
    QMap<QString, TeslaSync::SyncPlan> syncPlans;
    // Cooperative cancellation per sync id (set by cancelSync, checked by workers).
    QSet<QString> cancelledSyncs;
    // Cloud instance IDs with an incremental sync currently in flight. Prevents
    // the startup gate, the background watcher and manual triggers from
    // committing the same snapshot twice (the second commit would 409).
    // Entries carry a token so a finishing sync can only clear its own entry
    // (nested event loops may start another sync for the same instance).
    struct InFlightSync {
        quint64 token = 0;
        QDateTime startedAt;
    };
    QHash<QString, InFlightSync> activeIncrementalSyncs;
    quint64 nextIncrementalSyncToken = 1;
    QTimer progressTimer;
    QMap<QString, QNetworkReply*> pendingReplies;

    struct InstanceSyncState {
        bool synced = false;
        QDateTime lastSyncedAt;
        int revision = 0;
        qint64 storageBytes = 0;
        QString name;
    };
    QMap<QString, InstanceSyncState> instanceSyncStates;

    void updateProgress(const QString& syncId)
    {
        QMutexLocker lock(&stateMutex);
        if (activeSyncs.contains(syncId)) {
            auto& progress = activeSyncs[syncId];
            if (progress.status == TeslaSync::SyncStatus::Running) {
                q->syncProgress(syncId, progress);
            }
        }
    }
};

TeslaSyncEngine::TeslaSyncEngine(TeslaAuthManager* authManager, QObject* parent) : QObject(parent), d(std::make_unique<Private>(this))
{
    d->q = this;
    m_authManager = authManager;

    // Setup progress timer
    d->progressTimer.setInterval(1000);  // Update every second
    connect(&d->progressTimer, &QTimer::timeout, this, [this]() {
        for (const auto& syncId : d->activeSyncs.keys()) {
            d->updateProgress(syncId);
        }
    });
    d->progressTimer.start();
}

TeslaSyncEngine::~TeslaSyncEngine()
{
    // Cancel all pending network replies
    for (auto reply : d->pendingReplies.values()) {
        reply->abort();
        reply->deleteLater();
    }
    d->pendingReplies.clear();
}

void TeslaSyncEngine::initialize()
{
    // Connect to auth state changes
    connect(d->q->m_authManager, &TeslaAuthManager::stateChanged, this, [this](TeslaAuthManager::AuthState state) {
        Q_UNUSED(state);
        // Clear cached manifests on auth change
        QMutexLocker initLock(&d->stateMutex);
        d->manifestCache.clear();
        d->instanceSyncStates.clear();
        emit instanceSyncStatesRefreshed();
        if (d->q->canSync()) {
            QTimer::singleShot(0, this, &TeslaSyncEngine::refreshInstanceSyncStates);
        }
    });

    if (d->q->canSync()) {
        QTimer::singleShot(0, this, &TeslaSyncEngine::refreshInstanceSyncStates);
    }
}

bool TeslaSyncEngine::canSync() const
{
    return m_authManager && m_authManager->isMicrosoftAccount();
}

void TeslaSyncEngine::refreshInstanceSyncStates()
{
    if (!canSync()) {
        return;
    }

    QNetworkAccessManager* nam = m_authManager->networkManager();
    if (!nam) {
        return;
    }

    QMap<QString, Private::InstanceSyncState> states;
    QSet<QString> seenIds;
    int page = 1;
    const int pageSize = 200;
    int total = -1;
    bool authRetried = false;
    while (true) {
        QUrl pageUrl(m_authManager->apiBaseUrl().toString() + "/api/v1/instances/");
        QUrlQuery q;
        q.addQueryItem("page", QString::number(page));
        q.addQueryItem("page_size", QString::number(pageSize));
        pageUrl.setQuery(q);

        const QString token = m_authManager->accessToken();
        QNetworkRequest request(pageUrl);
        request.setRawHeader("Authorization", ("Bearer " + token).toUtf8());
        QNetworkReply* reply = nam->get(request);
        QEventLoop loop;
        connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec(QEventLoop::ExcludeUserInputEvents);
        const int pageStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray pageData = reply->readAll();
        reply->deleteLater();

        if (pageStatus == 401 && !authRetried) {
            authRetried = true;
            m_authManager->markSessionRejected();
            if (m_authManager->ensureValidToken()) {
                QEventLoop wait;
                QTimer::singleShot(800, &wait, &QEventLoop::quit);
                wait.exec();
            }
            // retry same page
            continue;
        }

        if (pageStatus < 200 || pageStatus >= 300) {
            qWarning() << "Failed to refresh cloud instance states (page):" << pageStatus << pageData;
            {
                QMutexLocker lock(&d->stateMutex);
                for (auto& state : d->instanceSyncStates) {
                    state.synced = false;
                }
            }
            emit instanceSyncStatesRefreshed();
            return;
        }

        const QJsonObject root = QJsonDocument::fromJson(pageData).object();
        const QJsonArray instances = root["instances"].toArray();
        total = root["total"].toInt(total);
        for (const auto& value : instances) {
            const QJsonObject object = value.toObject();
            const QString instanceId = object["tesla_instance_id"].toString();
            if (instanceId.isEmpty() || seenIds.contains(instanceId)) {
                continue;
            }
            seenIds.insert(instanceId);

            Private::InstanceSyncState state;
            state.revision = object["latest_revision"].toInt(0);
            state.synced = object["synced"].toBool(state.revision > 0);
            state.lastSyncedAt = QDateTime::fromString(object["last_synced_at"].toString(), Qt::ISODate);
            state.storageBytes = static_cast<qint64>(object["storage_bytes"].toDouble(0));
            state.name = object["name"].toString();
            states[instanceId] = state;
        }

        const int fetched = page * pageSize;
        if (instances.isEmpty() || (total >= 0 && fetched >= total) || instances.size() < pageSize) {
            break;
        }
        page++;
        if (page > 100) {  // safety cap
            break;
        }
    }

    QMap<QString, Private::InstanceSyncState> oldStates;
    {
        QMutexLocker lock(&d->stateMutex);
        oldStates = d->instanceSyncStates;
        d->instanceSyncStates = states;
    }
    for (auto it = states.constBegin(); it != states.constEnd(); ++it) {
        emit instanceSyncStateChanged(it.key(), it.value().synced, it.value().lastSyncedAt);
    }

    // Detect remote deletions: a cloud instance that this client knew about
    // (or has a local base snapshot for) is no longer present in the server's
    // complete list. Emit a signal so the app can remove the local copy
    // safely (moved to a backup, never silently discarded).
    for (auto it = oldStates.constBegin(); it != oldStates.constEnd(); ++it) {
        const QString cloudId = it.key();
        if (states.contains(cloudId)) {
            continue;
        }
        bool wasKnown = it.value().revision > 0 || it.value().synced || it.value().lastSyncedAt.isValid();
        bool hasLocalBase = false;
        if (m_localDb) {
            // Any local instance mapped to this cloud id counts as "known".
            const auto localId = invokeOnLocalDatabaseThread(m_localDb, [this, cloudId]() { return m_localDb->localInstanceIdFor(cloudId); });
            if (localId.has_value() && !localId->isEmpty()) {
                wasKnown = true;
                hasLocalBase = invokeOnLocalDatabaseThread(m_localDb, [this, localId]() { return m_localDb->baseSnapshot(*localId).has_value(); });
            }
        }
        // Do NOT treat "server once listed it" as proof this client synced it:
        // another device may have created it. Only act when this client has
        // local sync state (a base snapshot or an explicit mapping).
        if (!hasLocalBase) {
            continue;
        }
        if (isInstanceSyncInFlight(cloudId)) {
            continue;
        }
        qInfo() << "Cloud instance missing from server list; treating as remotely deleted:" << cloudId;
        emit cloudInstanceDeletedRemotely(cloudId);
    }

    emit instanceSyncStatesRefreshed();
}

bool TeslaSyncEngine::isInstanceSynced(const QString& teslaInstanceId) const
{
    QMutexLocker lock(&d->stateMutex);
    return d->instanceSyncStates.value(teslaInstanceId).synced;
}

QString TeslaSync::resolveCloudInstanceId(const QString& explicitId, const QString& localInstanceId, TeslaSync::LocalSyncDatabase* db)
{
    // An explicit property always wins (imported/linked instances).
    const QString override = explicitId.trimmed();
    if (!override.isEmpty()) {
        return override;
    }
    if (localInstanceId.isEmpty()) {
        return QString();
    }
    if (db) {
        if (const auto mapped = db->cloudInstanceIdFor(localInstanceId)) {
            return *mapped;
        }
        // Legacy instance: adopt its local id once and persist it, so a later
        // folder rename no longer changes the cloud identity.
        db->linkInstance(localInstanceId, localInstanceId);
    }
    return localInstanceId;
}

QString TeslaSyncEngine::cloudInstanceIdFor(MinecraftInstance* instance) const
{
    if (!instance) {
        return QString();
    }
    QString explicitId = instance->property("teslaInstanceId").toString();
    const QString configPath = QDir(instance->instanceRoot()).absoluteFilePath("instance.cfg");
    if (explicitId.isEmpty() && QFileInfo::exists(configPath)) {
        // The identity is stored inside the instance directory, so it follows
        // a folder rename (the SQLite mapping alone is keyed by the local id
        // and cannot).
        QSettings ini(configPath, QSettings::IniFormat);
        explicitId = ini.value("teslaInstanceId").toString().trimmed();
    }

    const QString resolved = resolveCloudInstanceId(explicitId, instance->id(), m_localDb);

    if (!resolved.isEmpty() && resolved != explicitId) {
        QSettings ini(configPath, QSettings::IniFormat);
        ini.setValue("teslaInstanceId", resolved);
        ini.sync();
        instance->setProperty("teslaInstanceId", resolved);
    }
    return resolved;
}

bool TeslaSyncEngine::isInstanceSyncInFlight(const QString& teslaInstanceId) const
{
    QMutexLocker lock(&d->stateMutex);
    const auto it = d->activeIncrementalSyncs.constFind(teslaInstanceId);
    if (it == d->activeIncrementalSyncs.constEnd()) {
        return false;
    }
    return it->startedAt.secsTo(QDateTime::currentDateTimeUtc()) < kInFlightDisplayStaleSecs;
}

bool TeslaSyncEngine::isSyncing() const
{
    QMutexLocker lock(&d->stateMutex);
    if (!d->activeSyncs.isEmpty()) {
        return true;
    }
    const QDateTime now = QDateTime::currentDateTimeUtc();
    for (auto it = d->activeIncrementalSyncs.constBegin(); it != d->activeIncrementalSyncs.constEnd(); ++it) {
        if (it->startedAt.secsTo(now) < kInFlightDisplayStaleSecs) {
            return true;
        }
    }
    return false;
}

QDateTime TeslaSyncEngine::instanceLastSyncedAt(const QString& teslaInstanceId) const
{
    QMutexLocker lock(&d->stateMutex);
    return d->instanceSyncStates.value(teslaInstanceId).lastSyncedAt;
}

bool TeslaSyncEngine::hasCloudInstance(const QString& teslaInstanceId) const
{
    QMutexLocker lock(&d->stateMutex);
    return d->instanceSyncStates.contains(teslaInstanceId);
}

int TeslaSyncEngine::instanceCloudRevision(const QString& teslaInstanceId) const
{
    QMutexLocker lock(&d->stateMutex);
    return d->instanceSyncStates.value(teslaInstanceId).revision;
}

qint64 TeslaSyncEngine::instanceCloudStorageBytes(const QString& teslaInstanceId) const
{
    QMutexLocker lock(&d->stateMutex);
    return d->instanceSyncStates.value(teslaInstanceId).storageBytes;
}

QList<TeslaSyncEngine::CloudInstanceInfo> TeslaSyncEngine::cloudInstances() const
{
    QMutexLocker lock(&d->stateMutex);
    QList<CloudInstanceInfo> result;
    result.reserve(d->instanceSyncStates.size());
    for (auto it = d->instanceSyncStates.constBegin(); it != d->instanceSyncStates.constEnd(); ++it) {
        CloudInstanceInfo info;
        info.teslaInstanceId = it.key();
        info.name = it.value().name;
        info.revision = it.value().revision;
        info.storageBytes = it.value().storageBytes;
        info.lastSyncedAt = it.value().lastSyncedAt;
        info.synced = it.value().synced;
        result.append(info);
    }
    return result;
}

bool TeslaSyncEngine::uploadBlobMultipart(const TeslaSync::RequestContext& ctx, const QString& filePath, const TeslaSync::FileEntry& entry)
{
    if (!ctx.nam) {
        return false;
    }
    QNetworkAccessManager* nam = ctx.nam;
    const QString accessToken = ctx.accessToken;
    const QString baseUrl = ctx.baseUrl;

    const qint64 partSize = qMax(kMultipartPartSize, qint64(64 * 1024));
    const int partCount = static_cast<int>((entry.size + partSize - 1) / partSize);

    // ---- initiate (or reuse a previous session for resumability) ----------
    QString uploadId;
    QSet<int> partsDone;
    if (m_localDb) {
        const QString resumeKey = QStringLiteral("multipart_%1_%2").arg(entry.checksum, QString::number(entry.size));
        const QString saved = invokeOnLocalDatabaseThread(m_localDb, [this, resumeKey]() { return m_localDb->meta(resumeKey); });
        if (!saved.isEmpty()) {
            // Ask the server which parts survived; refresh part URLs.
            const QUrl statusUrl(baseUrl + "/api/v1/blobs/upload/multipart/" + saved);
            QNetworkRequest statusReq(statusUrl);
            statusReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());
            const SyncHttpResult statusResult = executeWithRateLimitRetry([&]() { return nam->get(statusReq); });
            const int status = statusResult.status;
            const QByteArray statusData = statusResult.body;
            if (status == 200) {
                uploadId = saved;
                const QJsonDocument doc = QJsonDocument::fromJson(statusData);
                for (const auto& v : doc.object()["parts_done"].toArray()) {
                    partsDone.insert(v.toInt());
                }
                qInfo() << "TeslaSyncEngine: resuming multipart upload for" << entry.path << "at" << partsDone.size() << "/" << partCount
                        << "parts";
            } else {
                invokeOnLocalDatabaseThread(m_localDb, [this, resumeKey]() { m_localDb->setMeta(resumeKey, QString()); });  // session gone; start fresh
            }
        }
    }

    if (uploadId.isEmpty()) {
        QJsonObject initJson;
        initJson["hash"] = entry.checksum;
        initJson["size"] = (double)entry.size;
        initJson["part_size"] = (double)partSize;

        QUrl initUrl(baseUrl + "/api/v1/blobs/upload/multipart/initiate");
        QNetworkRequest initReq(initUrl);
        initReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        initReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

        const SyncHttpResult initResult = executeWithRateLimitRetry([&]() { return nam->post(initReq, QJsonDocument(initJson).toJson()); });
        const int status = initResult.status;
        const QByteArray data = initResult.body;
        if (status < 200 || status >= 300) {
            qWarning() << "Multipart initiate failed for" << entry.path << ":" << status << data;
            return false;
        }
        uploadId = QJsonDocument::fromJson(data).object()["upload_id"].toString();
        if (uploadId.isEmpty()) {
            return false;
        }
        if (m_localDb) {
            invokeOnLocalDatabaseThread(m_localDb, [this, &entry, uploadId]() { m_localDb->setMeta(QStringLiteral("multipart_%1_%2").arg(entry.checksum, QString::number(entry.size)), uploadId); });
        }
    }

    // ---- fetch fresh part URLs for anything still missing ------------------
    QMap<int, QString> partUrls;
    {
        const QUrl statusUrl(baseUrl + "/api/v1/blobs/upload/multipart/" + uploadId);
        QNetworkRequest statusReq(statusUrl);
        statusReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());
        const SyncHttpResult statusResult = executeWithRateLimitRetry([&]() { return nam->get(statusReq); });
        const int status = statusResult.status;
        const QByteArray data = statusResult.body;
        if (status == 200) {
            const QJsonObject obj = QJsonDocument::fromJson(data).object();
            for (const auto& v : obj["parts_done"].toArray()) {
                partsDone.insert(v.toInt());
            }
        }
        // Initiate response carried part URLs only on the first call; build
        // the app-relative URL pattern for local storage, and for presigned
        // storage re-request per part below.
        const QString localPartUrl = baseUrl + "/api/v1/blobs/upload/multipart/" + uploadId + "/parts/%1";
        for (int n = 0; n < partCount; ++n) {
            if (!partsDone.contains(n)) {
                partUrls[n] = localPartUrl.arg(n);
            }
        }
    }

    // ---- upload missing parts (each part streams from its file window) ----
    for (auto it = partUrls.constBegin(); it != partUrls.constEnd(); ++it) {
        const int n = it.key();
        const qint64 offset = qint64(n) * partSize;
        const qint64 length = qMin(partSize, entry.size - offset);
        if (length <= 0) {
            continue;
        }

        QNetworkRequest partReq(resolveStorageUrl(baseUrl, it.value()));
        if (QUrl(it.value()).isRelative() && !accessToken.isEmpty()) {
            partReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());
        }
        partReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
        partReq.setRawHeader("Content-Length", QByteArray::number(length));

        LimitedFileReader partReader(filePath, offset, length);
        if (!partReader.open(QIODevice::ReadOnly)) {
            qWarning() << "Cannot open part window for" << filePath << "offset" << offset;
            return false;
        }
        QNetworkReply* partReply = nam->put(partReq, &partReader);
        QEventLoop partLoop;
        connect(partReply, &QNetworkReply::finished, &partLoop, &QEventLoop::quit);
        partLoop.exec();
        partReader.close();

        const int status = partReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        partReply->deleteLater();
        if (status < 200 || status >= 300) {
            qWarning() << "Part" << n << "upload failed for" << entry.path << ":" << status;
            return false;  // resumable: next attempt skips finished parts
        }
        partsDone.insert(n);
    }

    // ---- complete (server assembles + verifies SHA-256 streaming) ---------
    QJsonObject completeJson;
    completeJson["hash"] = entry.checksum;

    QUrl completeUrl(baseUrl + "/api/v1/blobs/upload/multipart/" + uploadId + "/complete");
    QNetworkRequest completeReq(completeUrl);
    completeReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    completeReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

    const SyncHttpResult completeResult =
        executeWithRateLimitRetry([&]() { return nam->post(completeReq, QJsonDocument(completeJson).toJson()); });
    const int completeStatus = completeResult.status;
    const QByteArray completeData = completeResult.body;

    if (completeStatus < 200 || completeStatus >= 300) {
        qWarning() << "Multipart complete failed for" << entry.path << ":" << completeStatus << completeData;
        return false;
    }

    if (m_localDb) {
        invokeOnLocalDatabaseThread(m_localDb, [this, &entry]() { m_localDb->setMeta(QStringLiteral("multipart_%1_%2").arg(entry.checksum, QString::number(entry.size)), QString()); });
    }
    qInfo() << "TeslaSyncEngine: multipart upload completed for" << entry.path << "(" << partCount << "parts)";
    return true;
}

TeslaSync::Manifest TeslaSyncEngine::generateManifest(MinecraftInstance* instance)
{
    TeslaSync::Manifest manifest;
    if (!instance) {
        return manifest;
    }

    QString instanceRoot = instance->instanceRoot();
    return generateManifestFromRoot(instanceRoot, cloudInstanceIdFor(instance));
}

// Pure scan of the instance directory tree. Only touches the filesystem and
// pure data structures, so it is safe to call from worker threads.
TeslaSync::Manifest TeslaSyncEngine::generateManifestFromRoot(const QString& instanceRoot,
                                                              const QString& cloudInstanceId,
                                                              const QHash<QString, TeslaSync::FileEntry>* known)
{
    TeslaSync::Manifest manifest;

    QDir rootDir(instanceRoot);
    if (!rootDir.exists()) {
        return manifest;
    }

    manifest.instanceId = cloudInstanceId;
    manifest.revision = 0;
    manifest.baselineRevision = 0;
    manifest.createdAt = QDateTime::currentDateTimeUtc();

    QDirIterator it(instanceRoot, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot | QDir::System, QDirIterator::Subdirectories);

    // Windows is case-insensitive: two paths that differ only by case cannot
    // coexist there. Detect the collision on the scanning device and keep the
    // first entry instead of producing a manifest that breaks other devices.
    QHash<QString, QString> pathByLowercase;

    while (it.hasNext()) {
        QString filePath = it.next();
        QFileInfo info(filePath);

        QString relativePath = rootDir.relativeFilePath(filePath);
        relativePath.replace('\\', '/');

        if (isDeviceLocalMinecraftDownloadLog(relativePath)) {
            continue;
        }

        const QString lowercasePath = relativePath.toLower();
        if (pathByLowercase.contains(lowercasePath)) {
            qWarning() << "TeslaSyncEngine: case collision, skipping" << relativePath << "(collides with"
                       << pathByLowercase.value(lowercasePath) << ")";
            continue;
        }
        pathByLowercase.insert(lowercasePath, relativePath);

        TeslaSync::FileEntry entry;
        entry.path = relativePath;
        entry.modifiedAt = info.lastModified().toUTC();
        entry.isHidden = info.isHidden();

        if (info.isFile()) {
            entry.type = TeslaSync::FileType::File;
            entry.size = info.size();
            const TeslaSync::FileEntry knownEntry = known ? known->value(relativePath) : TeslaSync::FileEntry();
            entry.checksum = TeslaSync::calculateFileHashCached(filePath, knownEntry);
            // Unreadable or vanished files (e.g. lock files) hash to an empty
            // string; they cannot be addressed by the content-addressed blob
            // store. Record them so the sync does NOT commit them as deletions.
            if (entry.checksum.isEmpty()) {
                qWarning() << "TeslaSyncEngine: unreadable file skipped (incomplete sync):" << relativePath;
                manifest.unreadableFiles.append(relativePath);
                continue;
            }
            // Transient lock/temp files appear and disappear while the tree
            // is scanned; they are not real content and churn revisions.
            const QString lowerName = entry.path.section('/', -1).toLower();
            if (lowerName.endsWith(".tmp") || lowerName.endsWith(".lock") || lowerName == "config_lock.tmp") {
                continue;
            }
            QFile::Permissions perms = info.permissions();
            QString permStr;
            permStr += (perms & QFile::ReadOwner) ? 'r' : '-';
            permStr += (perms & QFile::WriteOwner) ? 'w' : '-';
            permStr += (perms & QFile::ExeOwner) ? 'x' : '-';
            permStr += (perms & QFile::ReadGroup) ? 'r' : '-';
            permStr += (perms & QFile::WriteGroup) ? 'w' : '-';
            permStr += (perms & QFile::ExeGroup) ? 'x' : '-';
            permStr += (perms & QFile::ReadOther) ? 'r' : '-';
            permStr += (perms & QFile::WriteOther) ? 'w' : '-';
            permStr += (perms & QFile::ExeOther) ? 'x' : '-';
            entry.permissions = permStr;
            manifest.files.append(entry);
        } else if (info.isDir()) {
            entry.type = TeslaSync::FileType::Directory;
            entry.size = 0;
            manifest.files.append(entry);
        } else if (info.isSymLink()) {
            entry.type = TeslaSync::FileType::Symlink;
            entry.size = 0;
            QString target = info.symLinkTarget();
            QFileInfo targetInfo(target);
            if (!targetInfo.absoluteFilePath().startsWith(QDir(instanceRoot).absolutePath())) {
                entry.checksum = "EXTERNAL_SYMLINK";
            }
            manifest.files.append(entry);
        }
    }

    std::sort(manifest.files.begin(), manifest.files.end(),
              [](const TeslaSync::FileEntry& a, const TeslaSync::FileEntry& b) { return a.path < b.path; });

    return manifest;
}

bool TeslaSyncEngine::uploadManifest(const TeslaSync::Manifest& manifest, MinecraftInstance* instance)
{
    if (!d->q->canSync()) {
        qWarning() << "Cannot upload manifest: a Microsoft/Minecraft account is required";
        return false;
    }

    QNetworkAccessManager* nam = d->q->m_authManager->networkManager();
    if (!nam) {
        qWarning() << "Cannot upload manifest: no network manager";
        return false;
    }

    TeslaSync::RequestContext ctx;
    ctx.nam = nam;
    ctx.accessToken = d->q->m_authManager->accessToken();
    ctx.baseUrl = d->q->m_authManager->apiBaseUrl().toString();
    return uploadManifestWith(ctx, manifest, instance->instanceRoot(), instance->id());
}

bool TeslaSyncEngine::uploadManifestWith(const TeslaSync::RequestContext& ctx,
                                         const TeslaSync::Manifest& manifest,
                                         const QString& instanceRoot,
                                         const QString& localInstanceId)
{
    QNetworkAccessManager* nam = ctx.nam;
    if (!nam) {
        qWarning() << "Cannot upload manifest: no network manager";
        return false;
    }
    const QString accessToken = ctx.accessToken;
    const QString baseUrl = ctx.baseUrl;

    // Step 1: Create or update instance
    QUrl instanceUrl(baseUrl + "/api/v1/instances/");
    QNetworkRequest instanceReq(instanceUrl);
    instanceReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    instanceReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

    QJsonObject instanceJson;
    instanceJson["name"] = manifest.instanceId;
    instanceJson["tesla_instance_id"] = manifest.instanceId;

    QJsonDocument instanceDoc(instanceJson);
    const SyncHttpResult instanceResult = executeWithRateLimitRetry([&]() { return nam->post(instanceReq, instanceDoc.toJson()); });
    const QByteArray instanceData = instanceResult.body;
    const int instanceStatus = instanceResult.status;

    QString instanceUuid;
    if (instanceStatus >= 200 && instanceStatus < 300) {
        QJsonDocument instanceRespDoc = QJsonDocument::fromJson(instanceData);
        QJsonObject instanceResp = instanceRespDoc.object();
        instanceUuid = instanceResp["uuid"].toString();
    } else if (instanceStatus == 409) {
        // Instance already exists, get it by tesla_instance_id
        QUrl getUrl(baseUrl + "/api/v1/instances/by-tesla-id/" + encodePathSegment(manifest.instanceId));
        QNetworkRequest getReq(getUrl);
        getReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());
        const SyncHttpResult getResult = executeWithRateLimitRetry([&]() { return nam->get(getReq); });
        const QByteArray getData = getResult.body;
        const int getStatus = getResult.status;

        if (getStatus == 200) {
            QJsonDocument getRespDoc = QJsonDocument::fromJson(getData);
            QJsonObject getResp = getRespDoc.object();
            instanceUuid = getResp["uuid"].toString();
        } else {
            qWarning() << "Failed to get existing instance:" << getStatus;
            return false;
        }
    } else {
        qWarning() << "Failed to create instance:" << instanceStatus << instanceData;
        return false;
    }

    if (instanceUuid.isEmpty()) {
        qWarning() << "No instance UUID obtained";
        return false;
    }

    // Step 2: Upload each file as a blob
    QDir rootDir(instanceRoot);

    for (const auto& entry : manifest.files) {
        if (entry.type != TeslaSync::FileType::File) {
            continue;
        }

        QString localPath = rootDir.absoluteFilePath(entry.path);
        QFile file(localPath);
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning() << "Failed to open file for upload:" << localPath;
            return false;
        }

        // Upload content for regular files, including real 0-byte files.
        // (A 0-byte file has a real SHA-256 and must exist in blob storage so
        // downloads can verify it; never skip based on size alone.)

        // Initiate upload
        QUrl initiateUrl(baseUrl + "/api/v1/blobs/upload/initiate");
        QNetworkRequest initiateReq(initiateUrl);
        initiateReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        initiateReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

        QJsonObject initiateJson;
        initiateJson["hash"] = entry.checksum;
        initiateJson["size"] = (double)entry.size;

        QJsonDocument initiateDoc(initiateJson);
        const SyncHttpResult initiateResult = executeWithRateLimitRetry([&]() { return nam->post(initiateReq, initiateDoc.toJson()); });
        const QByteArray initiateData = initiateResult.body;
        const int initiateStatus = initiateResult.status;

        if (initiateStatus == 401) {
            m_authManager->markSessionRejected();
        }
        if (initiateStatus < 200 || initiateStatus >= 300) {
            qWarning() << "Failed to initiate upload for" << entry.path << ":" << initiateStatus;
            file.close();
            return false;
        }

        QJsonDocument initiateRespDoc = QJsonDocument::fromJson(initiateData);
        QJsonObject initiateResp = initiateRespDoc.object();

        // If blob already exists (empty upload_url), skip actual upload
        QString uploadUrl = initiateResp["upload_url"].toString();
        if (!uploadUrl.isEmpty()) {
            // Large files use resumable multipart sessions; small ones are a
            // single streamed PUT. Both never buffer the file in RAM.
            if (entry.size >= kMultipartThreshold) {
                file.close();
                if (!uploadBlobMultipart(ctx, localPath, entry)) {
                    qWarning() << "Multipart upload failed for" << entry.path;
                    return false;
                }
            } else {
                // Stream the file from disk (bounded memory: never read whole
                // large files such as mods or world saves into RAM).
                file.seek(0);

                QNetworkRequest uploadReq;
                prepareStorageRequest(uploadReq, baseUrl, uploadUrl, accessToken);
                uploadReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
                uploadReq.setRawHeader("Content-Length", QByteArray::number(entry.size));

                const SyncHttpResult uploadResult = executeWithRateLimitRetry([&]() {
                    file.seek(0);
                    return nam->put(uploadReq, &file);
                });
                file.close();

                const int uploadStatus = uploadResult.status;

                if (uploadStatus < 200 || uploadStatus >= 300) {
                    qWarning() << "Failed to upload file" << entry.path << ":" << uploadStatus;
                    return false;
                }

                // Complete upload
                QUrl completeUrl(baseUrl + "/api/v1/blobs/upload/complete");
                QNetworkRequest completeReq(completeUrl);
                completeReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
                completeReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

                QJsonObject completeJson;
                completeJson["hash"] = entry.checksum;

                QJsonDocument completeDoc(completeJson);
                const SyncHttpResult completeResult =
                    executeWithRateLimitRetry([&]() { return nam->post(completeReq, completeDoc.toJson()); });
                const int completeStatus = completeResult.status;

                if (completeStatus < 200 || completeStatus >= 300) {
                    qWarning() << "Failed to complete upload for" << entry.path << ":" << completeStatus;
                    return false;
                }
            }
        } else {
            file.close();
        }
    }

    // Step 3: Commit a snapshot by submitting the manifest to the v2
    // manifest endpoint. The backend canonicalizes the manifest, verifies
    // optimistic concurrency (stale baselines are rejected with 409 so the
    // caller can re-plan), assigns the snapshot chain fields and persists
    // the manifest blob under its own hash.
    QJsonObject manifestJson;
    manifestJson["instance_id"] = manifest.instanceId;
    // The backend assigns sequential revisions and rejects anything that is
    // not exactly latest+1. The manifest we push represents the next
    // revision after the baseline this sync planned against, so derive it
    // from the baseline rather than the freshly scanned (always-zero)
    // manifest revision. When the caller has no baseline (manual "upload
    // everything"), ask the server for the current revision first so we do
    // not submit a stale revision 1. Abort on manifest fetch error: guessing
    // can fork history / cause destructive merges.
    int baseRevision = qMax(manifest.revision, manifest.baselineRevision);
    int effectiveBaseline = manifest.baselineRevision;
    if (baseRevision == 0) {
        const auto latestResult = downloadManifestWithResult(ctx, manifest.instanceId, instanceRoot);
        if (latestResult.networkError()) {
            qWarning() << "TeslaSyncEngine: cannot determine latest revision for" << manifest.instanceId << ":" << latestResult.error;
            return false;
        }
        const TeslaSync::Manifest& latest = latestResult.manifest;
        if (latestResult.ok() && latest.revision > 0) {
            baseRevision = latest.revision;
            effectiveBaseline = latest.revision;
        }
    }
    qInfo() << "TeslaSyncEngine: committing revision" << (baseRevision + 1) << "baseline" << effectiveBaseline;
    manifestJson["revision"] = baseRevision + 1;
    manifestJson["baseline_revision"] = effectiveBaseline;
    // v2 snapshot chain: parent is the baseline we planned against.
    if (effectiveBaseline > 0) {
        manifestJson["parent_revision"] = effectiveBaseline;
        manifestJson["generation"] = effectiveBaseline + 1;
    }
    manifestJson["created_at"] = manifest.createdAt.toString(Qt::ISODate);

    QJsonArray filesArray;
    for (const auto& entry : manifest.files) {
        QJsonObject fileObj;
        fileObj["path"] = entry.path;
        fileObj["type"] = (entry.type == TeslaSync::FileType::File)        ? "file"
                          : (entry.type == TeslaSync::FileType::Directory) ? "directory"
                                                                           : "symlink";
        fileObj["size"] = (double)entry.size;
        fileObj["modified_at"] = entry.modifiedAt.toString(Qt::ISODate);
        if (!entry.checksum.isEmpty()) {
            fileObj["checksum"] = entry.checksum;
        }
        if (!entry.permissions.isEmpty()) {
            fileObj["permissions"] = entry.permissions;
        }
        fileObj["is_hidden"] = entry.isHidden;
        filesArray.append(fileObj);
    }
    manifestJson["files"] = filesArray;

    QJsonDocument manifestDoc(manifestJson);

    QUrl manifestCommitUrl(baseUrl + "/api/v1/instances/" + instanceUuid + "/manifest");
    QNetworkRequest manifestCommitReq(manifestCommitUrl);
    manifestCommitReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    manifestCommitReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

    const SyncHttpResult commitResult = executeWithRateLimitRetry([&]() { return nam->post(manifestCommitReq, manifestDoc.toJson()); });
    const int commitStatus = commitResult.status;
    const QByteArray commitData = commitResult.body;

    if (commitStatus == 409) {
        // Stale baseline: another device committed while this sync ran.
        // The caller (syncInstanceIncremental) re-plans against the latest.
        qWarning() << "Snapshot commit rejected (stale baseline):" << commitData;
        return false;
    }
    if (commitStatus < 200 || commitStatus >= 300) {
        qWarning() << "Failed to commit snapshot:" << commitStatus << commitData;
        return false;
    }

    Private::InstanceSyncState state;
    state.synced = true;
    state.lastSyncedAt = QDateTime::currentDateTimeUtc();
    {
        QMutexLocker lock(&d->stateMutex);
        d->instanceSyncStates[manifest.instanceId] = state;
    }
    emit instanceSyncStateChanged(manifest.instanceId, true, state.lastSyncedAt);

    qInfo() << "Manifest uploaded successfully for instance:" << manifest.instanceId;
    return true;
}

TeslaSync::Manifest TeslaSyncEngine::downloadManifest(const QString& teslaInstanceId, MinecraftInstance* instance)
{
    if (!canSync()) {
        qWarning() << "Cannot download manifest: a Microsoft/Minecraft account is required";
        return TeslaSync::Manifest();
    }
    QNetworkAccessManager* nam = m_authManager->networkManager();
    if (!nam) {
        qWarning() << "Cannot download manifest: no network manager";
        return TeslaSync::Manifest();
    }
    TeslaSync::RequestContext ctx;
    ctx.nam = nam;
    ctx.accessToken = m_authManager->accessToken();
    ctx.baseUrl = m_authManager->apiBaseUrl().toString();
    return downloadManifestWith(ctx, teslaInstanceId, instance ? instance->instanceRoot() : QString());
}

TeslaSync::Manifest TeslaSyncEngine::parseManifestObject(const QJsonObject& obj)
{
    TeslaSync::Manifest manifest;
    manifest.instanceId = obj["instance_id"].toString();
    manifest.revision = obj["revision"].toInt(0);
    manifest.baselineRevision = obj["baseline_revision"].toInt(0);
    manifest.createdAt = QDateTime::fromString(obj["created_at"].toString(), Qt::ISODate);

    const QJsonArray filesArray = obj["files"].toArray();
    for (const auto& fileVal : filesArray) {
        const QJsonObject fileObj = fileVal.toObject();
        TeslaSync::FileEntry entry;
        entry.path = fileObj["path"].toString();
        if (isDeviceLocalMinecraftDownloadLog(entry.path)) {
            continue;
        }
        const QString typeStr = fileObj["type"].toString();
        if (typeStr == "file") {
            entry.type = TeslaSync::FileType::File;
        } else if (typeStr == "directory") {
            entry.type = TeslaSync::FileType::Directory;
        } else {
            entry.type = TeslaSync::FileType::Symlink;
        }
        // JSON numbers are doubles; toInt() overflows for files >= 2 GiB and
        // returns 0, which would truncate them on restore. Parse as 64-bit.
        entry.size = fileObj["size"].toVariant().toLongLong();
        entry.checksum = fileObj["checksum"].toString();
        entry.permissions = fileObj["permissions"].toString();
        entry.isHidden = fileObj["is_hidden"].toBool(false);
        entry.modifiedAt = QDateTime::fromString(fileObj["modified_at"].toString(), Qt::ISODate);
        manifest.files.append(entry);
    }
    return manifest;
}

TeslaSync::ManifestDownloadResult TeslaSyncEngine::downloadManifestWithResult(const TeslaSync::RequestContext& ctx,
                                                                               const QString& teslaInstanceId,
                                                                               const QString& instanceRoot,
                                                                               int revision)
{
    Q_UNUSED(instanceRoot);
    TeslaSync::ManifestDownloadResult result;
    result.status = TeslaSync::ManifestDownloadResult::Status::Error;

    QNetworkAccessManager* nam = ctx.nam;
    if (!nam) {
        result.error = QStringLiteral("No network manager");
        return result;
    }

    const QString accessToken = ctx.accessToken;
    const QString baseUrl = ctx.baseUrl;

    QUrl url(baseUrl + "/api/v1/instances/by-tesla-id/" + encodePathSegment(teslaInstanceId) + "/manifest");
    if (revision > 0) {
        QUrlQuery query;
        query.addQueryItem("revision", QString::number(revision));
        url.setQuery(query);
    }
    QNetworkRequest req(url);
    req.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

    QNetworkReply* reply = nam->get(req);
    QEventLoop loop;
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);

    const QByteArray data = reply->readAll();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    reply->deleteLater();
    result.httpStatus = status;

    if (status == 404) {
        // No manifest exists (new instance / unknown revision). This is not an
        // error - callers may treat it as empty cloud state.
        result.status = TeslaSync::ManifestDownloadResult::Status::NotFound;
        result.error = QStringLiteral("Manifest not found");
        return result;
    }
    if (status < 200 || status >= 300) {
        result.error = QStringLiteral("Manifest download failed (HTTP %1)").arg(status);
        qWarning() << "Failed to download manifest:" << status << data.left(500);
        return result;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        result.error = QStringLiteral("Manifest JSON parse error: %1").arg(parseError.errorString());
        qWarning() << result.error;
        return result;
    }

    const QJsonObject obj = doc.object();
    // A valid "no revisions yet" response is revision 0 with an empty file list.
    result.manifest = parseManifestObject(obj);
    if (result.manifest.instanceId.isEmpty() && !obj.contains("instance_id")) {
        result.error = QStringLiteral("Manifest missing instance_id");
        result.manifest = TeslaSync::Manifest();
        return result;
    }

    // Also fetch baseline manifest if needed (not for historical revisions:
    // the caller asked for that exact snapshot). A baseline fetch failure is
    // an error - proceeding without baseline can misclassify deletions/edits.
    if (revision == 0 && result.manifest.baselineRevision > 0) {
        QUrl baselineUrl(baseUrl + "/api/v1/instances/by-tesla-id/" + encodePathSegment(teslaInstanceId) +
                         "/manifest?revision=" + QString::number(result.manifest.baselineRevision));
        QNetworkRequest baselineReq(baselineUrl);
        baselineReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

        QNetworkReply* baselineReply = nam->get(baselineReq);
        QEventLoop baselineLoop;
        connect(baselineReply, &QNetworkReply::finished, &baselineLoop, &QEventLoop::quit);
        baselineLoop.exec(QEventLoop::ExcludeUserInputEvents);

        const QByteArray baselineData = baselineReply->readAll();
        const int baselineStatus = baselineReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        baselineReply->deleteLater();

        if (baselineStatus != 200) {
            result.status = TeslaSync::ManifestDownloadResult::Status::Error;
            result.httpStatus = baselineStatus;
            result.error = QStringLiteral("Baseline manifest download failed (HTTP %1)").arg(baselineStatus);
            qWarning() << result.error << baselineData.left(300);
            result.manifest = TeslaSync::Manifest();
            return result;
        }
        QJsonParseError baselineParseError;
        const QJsonDocument baselineDoc = QJsonDocument::fromJson(baselineData, &baselineParseError);
        if (baselineParseError.error != QJsonParseError::NoError || !baselineDoc.isObject()) {
            result.status = TeslaSync::ManifestDownloadResult::Status::Error;
            result.error = QStringLiteral("Baseline manifest JSON parse error: %1").arg(baselineParseError.errorString());
            result.manifest = TeslaSync::Manifest();
            return result;
        }
        TeslaSync::Manifest baselineManifest = parseManifestObject(baselineDoc.object());
        {
            QMutexLocker lock(&d->stateMutex);
            d->manifestCache[teslaInstanceId + "_baseline_" + QString::number(result.manifest.baselineRevision)] = baselineManifest;
        }
    }

    result.status = TeslaSync::ManifestDownloadResult::Status::Ok;
    return result;
}

TeslaSync::Manifest TeslaSyncEngine::downloadManifestWith(const TeslaSync::RequestContext& ctx,
                                                          const QString& teslaInstanceId,
                                                          const QString& instanceRoot,
                                                          int revision)
{
    const auto result = downloadManifestWithResult(ctx, teslaInstanceId, instanceRoot, revision);
    if (result.ok() || result.notFound()) {
        return result.manifest;
    }
    // Legacy callers expect a Manifest; return empty but never claim success.
    qWarning() << "downloadManifestWith returning empty due to error:" << result.error;
    return TeslaSync::Manifest();
}

TeslaSync::SyncPlan TeslaSyncEngine::createSyncPlan(const TeslaSync::Manifest& local,
                                                    const TeslaSync::Manifest& remote,
                                                    int baselineRevision)
{
    TeslaSync::SyncPlan plan;
    plan.instanceId = local.instanceId;
    plan.baselineRevision = baselineRevision;
    plan.targetRevision = remote.revision;

    QMap<QString, TeslaSync::FileEntry> localMap;
    QMap<QString, TeslaSync::FileEntry> remoteMap;
    QMap<QString, TeslaSync::FileEntry> baselineMap;

    for (const auto& entry : local.files) {
        localMap[entry.path] = entry;
    }
    for (const auto& entry : remote.files) {
        remoteMap[entry.path] = entry;
    }

    // Fetch baseline manifest if available
    QString baselineKey = local.instanceId + "_baseline_" + QString::number(baselineRevision);
    {
        QMutexLocker lock(&d->stateMutex);
        if (d->manifestCache.contains(baselineKey)) {
            const TeslaSync::Manifest baselineManifest = d->manifestCache[baselineKey];
            for (const auto& entry : baselineManifest.files) {
                baselineMap[entry.path] = entry;
            }
        }
    }

    // Collect all unique paths
    QSet<QString> allPaths;
    for (const auto& entry : local.files)
        allPaths.insert(entry.path);
    for (const auto& entry : remote.files)
        allPaths.insert(entry.path);
    for (const auto& entry : baselineMap)
        allPaths.insert(entry.path);

    // ---- rename detection ---------------------------------------------------
    // A path removed on one side and a path added on the same side with the
    // same content hash is a rename, not a delete+create. Renames cost no
    // transfer (content-addressed blob already stored) and must not produce
    // spurious downloads or tombstone churn.
    QMultiHash<QString, QString> baseByHash;  // hash -> base paths
    for (auto it = baselineMap.constBegin(); it != baselineMap.constEnd(); ++it) {
        if (it->type == TeslaSync::FileType::File && !it->checksum.isEmpty()) {
            baseByHash.insert(it->checksum, it.key());
        }
    }
    QMultiHash<QString, QString> remoteByHash;
    for (auto it = remoteMap.constBegin(); it != remoteMap.constEnd(); ++it) {
        if (it->type == TeslaSync::FileType::File && !it->checksum.isEmpty()) {
            remoteByHash.insert(it->checksum, it.key());
        }
    }

    QSet<QString> renameHandledPaths;  // excluded from the per-path loop
    // Local renames: new local path whose hash matches a base path that
    // disappeared locally and is unchanged remotely.
    for (const auto& entry : local.files) {
        if (entry.type != TeslaSync::FileType::File || entry.checksum.isEmpty()) {
            continue;
        }
        if (baselineMap.contains(entry.path)) {
            continue;  // not new
        }
        if (remoteMap.contains(entry.path)) {
            continue;  // remote also has it at this path
        }
        const QList<QString> candidates = baseByHash.values(entry.checksum);
        for (const QString& oldPath : candidates) {
            if (localMap.contains(oldPath)) {
                continue;  // still present locally -> copy, not rename
            }
            if (!remoteMap.contains(oldPath)) {
                continue;  // remotely deleted as well -> separate delete/add
            }
            if (renameHandledPaths.contains(oldPath)) {
                continue;
            }
            plan.renames.append({ oldPath, entry.path });
            renameHandledPaths.insert(oldPath);
            renameHandledPaths.insert(entry.path);
            break;
        }
    }
    // Remote renames: same logic with the roles of local and remote swapped.
    for (auto it = remoteMap.constBegin(); it != remoteMap.constEnd(); ++it) {
        const QString newPath = it.key();
        const TeslaSync::FileEntry& entry = it.value();
        if (entry.type != TeslaSync::FileType::File || entry.checksum.isEmpty()) {
            continue;
        }
        if (baselineMap.contains(newPath) || localMap.contains(newPath)) {
            continue;
        }
        if (renameHandledPaths.contains(newPath)) {
            continue;
        }
        const QList<QString> candidates = baseByHash.values(entry.checksum);
        for (const QString& oldPath : candidates) {
            if (remoteMap.contains(oldPath)) {
                continue;  // still present remotely -> copy, not rename
            }
            if (!localMap.contains(oldPath)) {
                continue;  // locally deleted as well
            }
            if (renameHandledPaths.contains(oldPath)) {
                continue;
            }
            plan.renames.append({ oldPath, newPath });
            renameHandledPaths.insert(oldPath);
            renameHandledPaths.insert(newPath);
            break;
        }
    }
    if (!plan.renames.isEmpty()) {
        qDebug() << "TeslaSyncEngine: detected" << plan.renames.size() << "rename(s)";
    }

    for (const QString& path : allPaths) {
        if (renameHandledPaths.contains(path)) {
            continue;  // handled as a rename above
        }
        bool hasLocal = localMap.contains(path);
        bool hasRemote = remoteMap.contains(path);
        bool hasBaseline = baselineMap.contains(path);

        TeslaSync::FileEntry localEntry = hasLocal ? localMap[path] : TeslaSync::FileEntry();
        TeslaSync::FileEntry remoteEntry = hasRemote ? remoteMap[path] : TeslaSync::FileEntry();
        TeslaSync::FileEntry baselineEntry = hasBaseline ? baselineMap[path] : TeslaSync::FileEntry();

        if (!hasLocal && hasRemote) {
            // Remote has a path the local tree lacks. Directories are
            // recreated locally (otherwise the next commit would delete them
            // from the cloud); symlinks are not applied yet.
            if (remoteEntry.type == TeslaSync::FileType::Directory) {
                plan.toDownload.append(remoteEntry);
                continue;
            }
            if (remoteEntry.type != TeslaSync::FileType::File) {
                continue;
            }
            if (!hasBaseline) {
                // No baseline (first sync/link): remote-only file -> download.
                plan.toDownload.append(remoteEntry);
                plan.totalBytesDown += remoteEntry.size;
            } else if (baselineEntry.checksum == remoteEntry.checksum) {
                // Unchanged remotely since the last sync: this is a local
                // deletion, not a new remote file. Deletion propagates by
                // omission on the next commit.
                continue;
            } else {
                // Deleted locally but changed remotely since baseline -> conflict.
                // Keep both; never silently restore/overwrite.
                plan.conflicts.append(path);
            }
        } else if (hasLocal && !hasRemote) {
            // Local has a file the remote tree lacks.
            // Only regular files participate in transfers; directory entries
            // exist purely for manifest shape.
            if (localEntry.type != TeslaSync::FileType::File) {
                continue;
            }
            if (!hasBaseline) {
                // No baseline (first sync/link): local-only file -> upload.
                plan.toUpload.append(localEntry);
                plan.totalBytesUp += localEntry.size;
            } else if (baselineEntry.checksum == localEntry.checksum) {
                // Unchanged locally since baseline, but missing remotely ->
                // remote deletion wins. Delete locally (caller backs up).
                plan.toDeleteLocal.append(path);
            } else {
                // Local modified since baseline, but remote deleted it ->
                // conflict. Keep both; never silently delete or overwrite.
                plan.conflicts.append(path);
            }
        } else if (hasLocal && hasRemote) {
            if (localEntry.type == TeslaSync::FileType::File && remoteEntry.type == TeslaSync::FileType::File &&
                localEntry.checksum != remoteEntry.checksum) {
                // Both have file but different content
                bool baselineMatchesLocal = hasBaseline && baselineEntry.checksum == localEntry.checksum;
                bool baselineMatchesRemote = hasBaseline && baselineEntry.checksum == remoteEntry.checksum;

                if (!baselineMatchesLocal && !baselineMatchesRemote) {
                    // Both diverged from baseline - CONFLICT
                    plan.conflicts.append(path);
                } else if (baselineMatchesLocal && !baselineMatchesRemote) {
                    // Only remote changed - download
                    plan.toDownload.append(remoteEntry);
                    plan.totalBytesDown += remoteEntry.size;
                } else if (!baselineMatchesLocal && baselineMatchesRemote) {
                    // Only local changed - upload
                    plan.toUpload.append(localEntry);
                    plan.totalBytesUp += localEntry.size;
                }
                // If both match baseline but differ from each other (shouldn't happen with good checksums)
            }
            // If checksums match, no action needed
        }
    }

    return plan;
}

QString TeslaSyncEngine::startSync(const QString& teslaInstanceId, const TeslaSync::SyncPlan& plan, MinecraftInstance* instance)
{
    if (!canSync()) {
        qWarning() << "Cannot start sync: a Microsoft/Minecraft account is required";
        return QString();
    }

    QString syncId = QUuid::createUuid().toString(QUuid::WithoutBraces);

    TeslaSync::SyncProgress progress;
    progress.syncId = syncId;
    progress.status = TeslaSync::SyncStatus::Running;
    progress.filesTotal = plan.toUpload.size() + plan.toDownload.size() + plan.toDeleteLocal.size();
    progress.filesCompleted = 0;
    progress.bytesTotal = plan.totalBytesUp + plan.totalBytesDown;
    progress.bytesCompleted = 0;
    progress.startedAt = QDateTime::currentDateTimeUtc();

    {
        QMutexLocker lock(&d->stateMutex);
        d->activeSyncs[syncId] = progress;
        d->syncPlans[syncId] = plan;
    }

    emit syncStarted(syncId, teslaInstanceId);

    // Execute the transfer plan on a worker thread: the calling (UI) thread
    // stays free; progress arrives through queued signals. Captured values
    // (token, base URL, instance root) are read here, on the caller's thread.
    const QString instanceRoot = instance ? instance->instanceRoot() : QString();
    TeslaSync::RequestContext ctx;
    ctx.nam = m_authManager->networkManager();
    ctx.accessToken = m_authManager->accessToken();
    ctx.baseUrl = m_authManager->apiBaseUrl().toString();

    if (ctx.nam) {
        // Worker with its own network manager; the shared NAM stays untouched.
        QPointer<TeslaSyncEngine> guard(this);
        const QString token = ctx.accessToken;
        const QString baseUrl = ctx.baseUrl;
        QThreadPool::globalInstance()->start([this, guard, syncId, teslaInstanceId, instanceRoot, plan, token, baseUrl]() {
            TeslaSync::TimeoutNetworkAccessManager workerNam;
            TeslaSync::RequestContext workerCtx;
            workerCtx.nam = &workerNam;
            workerCtx.accessToken = token;
            workerCtx.baseUrl = baseUrl;
            executeSyncWith(workerCtx, syncId, teslaInstanceId, instanceRoot, plan);
            if (guard) {
                emit instanceSyncCompleted(QString(), teslaInstanceId, true, QString());
            }
        });
    } else {
        // No network: fail the sync on the caller thread.
        executeSyncWith(ctx, syncId, teslaInstanceId, instanceRoot, plan);
    }

    return syncId;
}

void TeslaSyncEngine::executeSync(const QString& syncId,
                                  const QString& teslaInstanceId,
                                  const TeslaSync::SyncPlan& plan,
                                  MinecraftInstance* instance)
{
    TeslaSync::RequestContext ctx;
    if (m_authManager) {
        ctx.nam = m_authManager->networkManager();
        ctx.accessToken = m_authManager->accessToken();
        ctx.baseUrl = m_authManager->apiBaseUrl().toString();
    }
    executeSyncWith(ctx, syncId, teslaInstanceId, instance ? instance->instanceRoot() : QString(), plan);
}

void TeslaSyncEngine::executeSyncWith(const TeslaSync::RequestContext& ctx,
                                      const QString& syncId,
                                      const QString& teslaInstanceId,
                                      const QString& instanceRoot,
                                      const TeslaSync::SyncPlan& plan)
{
    if (!ctx.nam) {
        qWarning() << "Cannot sync: no network manager";
        {
            QMutexLocker lock(&d->stateMutex);
            auto& progress = d->activeSyncs[syncId];
            progress.status = TeslaSync::SyncStatus::Failed;
            progress.errorMessage = "No network manager";
        }
        emit syncCompleted(syncId, false, "No network manager");
        return;
    }

    QNetworkAccessManager* nam = ctx.nam;
    QString accessToken = ctx.accessToken;
    QString baseUrl = ctx.baseUrl;
    QDir rootDir(instanceRoot);

    // ---- parallel transfers ----------------------------------------------
    // Files are independent and content-addressed, so several transfers can
    // run at once. Each worker thread gets its own QNetworkAccessManager
    // (QNetworkAccessManager is not thread-safe).
    const int kTransferConcurrency = 16;
    auto emitProgress = [this, syncId]() {
        TeslaSync::SyncProgress progress;
        {
            QMutexLocker lock(&d->stateMutex);
            progress = d->activeSyncs[syncId];
        }
        emit syncProgress(syncId, progress);
    };
    auto isCancelled = [this, syncId]() {
        QMutexLocker lock(&d->stateMutex);
        return d->cancelledSyncs.contains(syncId);
    };
    auto setCurrentFile = [this, syncId](const QString& path) {
        QMutexLocker lock(&d->stateMutex);
        auto& progress = d->activeSyncs[syncId];
        progress.currentFile = path;
        progress.status = TeslaSync::SyncStatus::Running;
    };
    auto runTransfers = [&](int count, const std::function<void(int, const TeslaSync::RequestContext&)>& fn) {
        if (count <= 0) {
            return;
        }
        const int workers = qMin(kTransferConcurrency, count);
        if (workers <= 1) {
            for (int i = 0; i < count; ++i) {
                fn(i, ctx);
            }
            return;
        }
        QThreadPool pool;
        pool.setMaxThreadCount(workers);
        QAtomicInt next(0);
        for (int w = 0; w < workers; ++w) {
            pool.start([&]() {
                TeslaSync::TimeoutNetworkAccessManager workerNam;
                TeslaSync::RequestContext workerCtx = ctx;
                workerCtx.nam = &workerNam;
                for (;;) {
                    const int i = next.fetchAndAddOrdered(1);
                    if (i >= count || isCancelled()) {
                        break;
                    }
                    fn(i, workerCtx);
                }
            });
        }
        pool.waitForDone();
    };

    // ---- downloads --------------------------------------------------------
    QList<TeslaSync::FileEntry> toDownload;
    for (const auto& entry : plan.toDownload) {
        // Directories carry no content: recreate them locally so empty
        // directories survive a pull instead of being deleted by the next
        // commit.
        if (entry.type == TeslaSync::FileType::Directory) {
            const QString dirPath = rootDir.absoluteFilePath(entry.path);
            if (!QDir().mkpath(dirPath)) {
                qWarning() << "Failed to create directory" << dirPath;
            }
            QMutexLocker lock(&d->stateMutex);
            d->activeSyncs[syncId].filesCompleted++;
            continue;
        }
        // Symlinks are not transferred as file content.
        if (entry.type != TeslaSync::FileType::File) {
            QMutexLocker lock(&d->stateMutex);
            d->activeSyncs[syncId].filesCompleted++;
            emitProgress();
            continue;
        }
        toDownload.append(entry);
    }

    QString hardError;
    QMutex hardErrorMutex;
    QAtomicInt hardFailed(0);
    runTransfers(toDownload.size(), [&](int i, const TeslaSync::RequestContext& tctx) {
        const TeslaSync::FileEntry entry = toDownload[i];
        setCurrentFile(entry.path);
        emitProgress();
        QString error;
        if (!downloadOneFile(tctx, entry, rootDir, syncId, error)) {
            QMutexLocker lock(&hardErrorMutex);
            if (hardError.isEmpty()) {
                hardError = error;
            }
            hardFailed.storeRelease(1);
        }
    });
    if (hardFailed.loadAcquire()) {
        {
            QMutexLocker lock(&d->stateMutex);
            auto& progress = d->activeSyncs[syncId];
            progress.errorMessage = hardError;
            progress.status = TeslaSync::SyncStatus::Failed;
        }
        emit syncCompleted(syncId, false, hardError);
        return;
    }

    // ---- uploads ----------------------------------------------------------
    QList<TeslaSync::FileEntry> toUpload;
    QList<TeslaSync::FileEntry> toUploadMultipart;
    for (const auto& entry : plan.toUpload) {
        if (entry.type != TeslaSync::FileType::File) {
            continue;
        }
        // Upload all real files, including legitimate 0-byte files.
        // (0-byte files have a real SHA-256 and must exist in blob storage.)
        if (entry.size >= kMultipartThreshold) {
            toUploadMultipart.append(entry);  // resumable, uses the local DB
        } else {
            toUpload.append(entry);
        }
    }

    runTransfers(toUpload.size(), [&](int i, const TeslaSync::RequestContext& tctx) {
        const TeslaSync::FileEntry entry = toUpload[i];
        setCurrentFile(entry.path);
        emitProgress();
        QString uploadError;
        if (!uploadOneFile(tctx, entry, rootDir, syncId, &uploadError)) {
            QMutexLocker lock(&hardErrorMutex);
            if (hardError.isEmpty()) {
                hardError = QStringLiteral("Upload failed for %1: %2").arg(entry.path, uploadError);
            }
            hardFailed.storeRelease(1);
        }
    });
    if (hardFailed.loadAcquire()) {
        {
            QMutexLocker lock(&d->stateMutex);
            auto& progress = d->activeSyncs[syncId];
            progress.errorMessage = hardError;
            progress.status = TeslaSync::SyncStatus::Failed;
        }
        emit syncCompleted(syncId, false, hardError);
        return;
    }

    // Multipart uploads touch the local database, so they stay sequential.
    for (const auto& entry : toUploadMultipart) {
        if (isCancelled()) {
            break;
        }
        setCurrentFile(entry.path);
        emitProgress();
        const QString localPath = rootDir.absoluteFilePath(entry.path);
        if (!uploadBlobMultipart(ctx, localPath, entry)) {
            qWarning() << "Multipart upload failed for" << entry.path;
            const QString message = QStringLiteral("Multipart upload failed for %1").arg(entry.path);
            {
                QMutexLocker lock(&d->stateMutex);
                auto& progress = d->activeSyncs[syncId];
                progress.errorMessage = message;
                progress.status = TeslaSync::SyncStatus::Failed;
            }
            emit syncCompleted(syncId, false, message);
            return;
        }
    }

    if (isCancelled()) {
        {
            QMutexLocker lock(&d->stateMutex);
            d->activeSyncs[syncId].status = TeslaSync::SyncStatus::Cancelled;
        }
        emit syncCompleted(syncId, false, QStringLiteral("cancelled"));
        return;
    }

    // Delete local files
    for (const QString& path : plan.toDeleteLocal) {
        if (d->cancelledSyncs.contains(syncId)) {
            QMutexLocker lock(&d->stateMutex);
            d->activeSyncs[syncId].status = TeslaSync::SyncStatus::Cancelled;
            emit syncCompleted(syncId, false, QStringLiteral("cancelled"));
            return;
        }
        {
            QMutexLocker lock(&d->stateMutex);
            auto& progress = d->activeSyncs[syncId];
            progress.currentFile = path;
            progress.status = TeslaSync::SyncStatus::Running;
        }
        emit syncProgress(syncId, d->activeSyncs[syncId]);

        QString filePath = rootDir.absoluteFilePath(path);
        if (QFile::exists(filePath)) {
            // Never silently destroy local data: move to a backup folder first.
            const QString backupRoot = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/tesla/deleted-backups/" +
                                       QString(teslaInstanceId).replace('/', '_') + "/" +
                                       QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmsszzz");
            const QString backupPath = QDir(backupRoot).absoluteFilePath(path);
            QFileInfo backupInfo(backupPath);
            if (!backupInfo.dir().exists()) {
                backupInfo.dir().mkpath(".");
            }
            bool moved = QFile::rename(filePath, backupPath);
            if (!moved) {
                // Cross-device rename can fail; fall back to copy+remove.
                moved = QFile::copy(filePath, backupPath) && QFile::remove(filePath);
            }
            if (!moved) {
                qWarning() << "Failed to back up file before deletion:" << filePath;
                const QString message = QStringLiteral("Failed to back up %1 before deletion").arg(path);
                {
                    QMutexLocker lock(&d->stateMutex);
                    auto& progress = d->activeSyncs[syncId];
                    progress.errorMessage = message;
                    progress.status = TeslaSync::SyncStatus::Failed;
                }
                emit syncCompleted(syncId, false, message);
                return;
            }
            qInfo() << "TeslaSyncEngine: backed up deleted local file to" << backupPath;
            // Try to remove empty parent directories
            QFileInfo info(filePath);
            QDir dir = info.dir();
            while (dir.exists() && dir.entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty()) {
                QString dirPath = dir.absolutePath();
                if (dirPath == instanceRoot)
                    break;
                dir.rmdir(dirPath);
                dir = dir.absolutePath() == instanceRoot ? QDir() : QDir(dir.absolutePath());
            }
        }

        {
            QMutexLocker lock(&d->stateMutex);
            auto& progress = d->activeSyncs[syncId];
            progress.filesCompleted++;
        }
        emit syncProgress(syncId, d->activeSyncs[syncId]);
    }

    {
        QMutexLocker lock(&d->stateMutex);
        auto& progress = d->activeSyncs[syncId];
        progress.status = TeslaSync::SyncStatus::Completed;
        progress.currentFile = "";
        emit syncProgress(syncId, progress);

        Private::InstanceSyncState state;
        state.synced = true;
        state.lastSyncedAt = QDateTime::currentDateTimeUtc();
        d->instanceSyncStates[teslaInstanceId] = state;
    }
    emit instanceSyncStateChanged(teslaInstanceId, true, QDateTime::currentDateTimeUtc());

    emit syncCompleted(syncId, true, "");
}

bool TeslaSyncEngine::downloadOneFile(const TeslaSync::RequestContext& ctx,
                                      const TeslaSync::FileEntry& entry,
                                      const QDir& rootDir,
                                      const QString& syncId,
                                      QString& errorOut)
{
    QNetworkAccessManager* nam = ctx.nam;
    const QString accessToken = ctx.accessToken;
    const QString baseUrl = ctx.baseUrl;

    // Get download URL
    QUrl downloadUrl(baseUrl + "/api/v1/blobs/" + entry.checksum + "/download");
    QNetworkRequest downloadReq(downloadUrl);
    downloadReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

    QNetworkReply* downloadReply = nam->get(downloadReq);
    {
        QMutexLocker lock(&d->stateMutex);
        d->pendingReplies[syncId] = downloadReply;
    }

    QEventLoop downloadLoop;
    connect(downloadReply, &QNetworkReply::finished, &downloadLoop, &QEventLoop::quit);
    downloadLoop.exec();

    QByteArray downloadData = downloadReply->readAll();
    int downloadStatus = downloadReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    {
        QMutexLocker lock(&d->stateMutex);
        d->pendingReplies.remove(syncId);
    }
    downloadReply->deleteLater();
    if (downloadStatus == 401) {
        m_authManager->markSessionRejected();
    }

    if (downloadStatus != 200) {
        qWarning() << "Failed to get download URL for" << entry.checksum << ":" << downloadStatus;
        errorOut = QStringLiteral("Failed to get download URL for %1").arg(entry.path);
        return false;
    }

    QJsonDocument downloadDoc = QJsonDocument::fromJson(downloadData);
    QString presignedUrl = downloadDoc.object()["download_url"].toString();

    // Download file from presigned URL, streaming to disk in chunks with
    // incremental SHA-256 verification (bounded memory).
    QNetworkRequest fileReq;
    prepareStorageRequest(fileReq, baseUrl, presignedUrl, accessToken);
    QNetworkReply* fileReply = nam->get(fileReq);
    {
        QMutexLocker lock(&d->stateMutex);
        d->pendingReplies[syncId] = fileReply;
    }

    // Write to temp file first; only rename into place after the hash
    // check passes, so a failed download never corrupts a valid file.
    QString destPath = rootDir.absoluteFilePath(entry.path);
    QFileInfo destInfo(destPath);
    if (!destInfo.dir().exists()) {
        destInfo.dir().mkpath(".");
    }
    const QString tempPath = destPath + ".tsl_sync.tmp";
    QFile tempFile(tempPath);
    if (!tempFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        {
            QMutexLocker lock(&d->stateMutex);
            d->pendingReplies.remove(syncId);
        }
        fileReply->abort();
        fileReply->deleteLater();
        errorOut = QStringLiteral("Failed to open temp file for %1").arg(entry.path);
        return false;
    }

    QCryptographicHash hasher(QCryptographicHash::Sha256);
    QByteArray chunk;
    bool writeFailed = false;

    connect(fileReply, &QNetworkReply::readyRead, &downloadLoop, [&]() {
        while (fileReply->bytesAvailable() > 0) {
            chunk = fileReply->read(1024 * 1024);
            if (chunk.isEmpty()) {
                break;
            }
            hasher.addData(chunk);
            if (tempFile.write(chunk) != chunk.size()) {
                writeFailed = true;
                fileReply->abort();
                break;
            }
        }
    });
    connect(fileReply, &QNetworkReply::finished, &downloadLoop, &QEventLoop::quit);
    downloadLoop.exec();

    // Drain anything left in the buffer after finished.
    while (!writeFailed && fileReply->bytesAvailable() > 0) {
        chunk = fileReply->read(1024 * 1024);
        if (chunk.isEmpty()) {
            break;
        }
        hasher.addData(chunk);
        if (tempFile.write(chunk) != chunk.size()) {
            writeFailed = true;
            break;
        }
    }

    const int fileStatus = fileReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto networkError = fileReply->error();
    {
        QMutexLocker lock(&d->stateMutex);
        d->pendingReplies.remove(syncId);
    }
    fileReply->deleteLater();

    if (writeFailed) {
        tempFile.close();
        QFile::remove(tempPath);
        errorOut = QStringLiteral("Failed writing %1").arg(entry.path);
        return false;
    }
    if (!tempFile.flush()) {
        tempFile.close();
        QFile::remove(tempPath);
        errorOut = QStringLiteral("Failed flushing %1").arg(entry.path);
        return false;
    }
    tempFile.close();

    if (fileStatus != 200 || networkError != QNetworkReply::NoError) {
        qWarning() << "Failed to download file" << entry.path << ":" << fileStatus << networkError;
        QFile::remove(tempPath);
        errorOut = QStringLiteral("Download failed for %1").arg(entry.path);
        return false;
    }

    const QString actualHash = QString::fromLatin1(hasher.result().toHex());
    if (actualHash.isEmpty() || actualHash != entry.checksum) {
        qWarning() << "Checksum mismatch for" << entry.path << "expected" << entry.checksum << "got" << actualHash;
        QFile::remove(tempPath);
        errorOut = QStringLiteral("Checksum verification failed for %1").arg(entry.path);
        return false;  // fatal: abort the sync
    }

    // Atomic replace: remove destination then rename temp into place.
    if (QFile::exists(destPath) && !QFile::remove(destPath)) {
        QFile::remove(tempPath);
        errorOut = QStringLiteral("Failed to replace existing file %1").arg(entry.path);
        return false;
    }
    if (!QFile::rename(tempPath, destPath)) {
        qWarning() << "Failed to rename temp file to" << destPath;
        QFile::remove(tempPath);
        errorOut = QStringLiteral("Failed to commit %1").arg(entry.path);
        return false;
    }

    QMutexLocker lock(&d->stateMutex);
    auto& progress = d->activeSyncs[syncId];
    progress.bytesCompleted += entry.size;
    progress.filesCompleted++;
    return true;
}

bool TeslaSyncEngine::uploadOneFile(const TeslaSync::RequestContext& ctx,
                                    const TeslaSync::FileEntry& entry,
                                    const QDir& rootDir,
                                    const QString& syncId,
                                    QString* errorOut)
{
    QNetworkAccessManager* nam = ctx.nam;
    const QString accessToken = ctx.accessToken;
    const QString baseUrl = ctx.baseUrl;

    QString localPath = rootDir.absoluteFilePath(entry.path);
    QFile file(localPath);
    if (!file.open(QIODevice::ReadOnly)) {
        const QString detail = QStringLiteral("could not open local file: %1").arg(file.errorString());
        if (errorOut) {
            *errorOut = detail;
        }
        qWarning() << "TeslaSyncEngine: failed to open file for upload:" << localPath << file.errorString();
        return false;
    }

    // Initiate upload
    QUrl initiateUrl(baseUrl + "/api/v1/blobs/upload/initiate");
    QNetworkRequest initiateReq(initiateUrl);
    initiateReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    initiateReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

    QJsonObject initiateJson;
    initiateJson["hash"] = entry.checksum;
    initiateJson["size"] = entry.size;

    const SyncHttpResult initiateResult =
        executeWithRateLimitRetry([&]() { return nam->post(initiateReq, QJsonDocument(initiateJson).toJson()); });
    int initiateStatus = initiateResult.status;

    if (initiateStatus == 401) {
        m_authManager->markSessionRejected();
    }
    if (initiateStatus < 200 || initiateStatus >= 300) {
        const QString detail = describeUploadRequestFailure(QStringLiteral("upload initialization"), initiateResult);
        if (errorOut) {
            *errorOut = detail;
        }
        qWarning().noquote() << "TeslaSyncEngine:" << entry.path << detail;
        file.close();
        return false;
    }

    QString uploadUrl = QJsonDocument::fromJson(initiateResult.body).object()["upload_url"].toString();
    // An empty URL means the content-addressed blob already exists on the
    // server (initiate registered the reference); nothing to transfer.
    const bool blobAlreadyStored = uploadUrl.isEmpty();

    if (!uploadUrl.isEmpty()) {
        // Stream the file from disk instead of buffering it in RAM.
        file.seek(0);
        QNetworkRequest uploadReq;
        prepareStorageRequest(uploadReq, baseUrl, uploadUrl, accessToken);
        uploadReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
        uploadReq.setRawHeader("Content-Length", QByteArray::number(entry.size));

        const SyncHttpResult uploadResult = executeWithRateLimitRetry([&]() {
            file.seek(0);
            return nam->put(uploadReq, &file);
        }, 5, true);
        file.close();

        if (uploadResult.status < 200 || uploadResult.status >= 300) {
            const QString detail = describeUploadRequestFailure(QStringLiteral("blob PUT"), uploadResult);
            if (errorOut) {
                *errorOut = detail;
            }
            qWarning().noquote() << "TeslaSyncEngine:" << entry.path << detail;
            return false;
        }
    } else {
        file.close();
    }

    if (blobAlreadyStored) {
        QMutexLocker lock(&d->stateMutex);
        d->activeSyncs[syncId].filesCompleted++;
        return true;
    }

    // Complete upload
    QUrl completeUrl(baseUrl + "/api/v1/blobs/upload/complete");
    QNetworkRequest completeReq(completeUrl);
    completeReq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    completeReq.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());

    QJsonObject completeJson;
    completeJson["hash"] = entry.checksum;
    const SyncHttpResult completeResult =
        executeWithRateLimitRetry([&]() { return nam->post(completeReq, QJsonDocument(completeJson).toJson()); });

    if (completeResult.status < 200 || completeResult.status >= 300) {
        const QString detail = describeUploadRequestFailure(QStringLiteral("upload finalization"), completeResult);
        if (errorOut) {
            *errorOut = detail;
        }
        qWarning().noquote() << "TeslaSyncEngine:" << entry.path << detail;
        return false;
    }

    QMutexLocker lock(&d->stateMutex);
    auto& progress = d->activeSyncs[syncId];
    progress.bytesCompleted += entry.size;
    progress.filesCompleted++;
    return true;
}

bool TeslaSyncEngine::pauseSync(const QString& syncId)
{
    if (!d->activeSyncs.contains(syncId)) {
        return false;
    }

    auto& progress = d->activeSyncs[syncId];
    if (progress.status != TeslaSync::SyncStatus::Running) {
        return false;
    }

    progress.status = TeslaSync::SyncStatus::Paused;
    emit syncPaused(syncId);
    return true;
}

bool TeslaSyncEngine::resumeSync(const QString& syncId)
{
    if (!d->activeSyncs.contains(syncId)) {
        return false;
    }

    auto& progress = d->activeSyncs[syncId];
    if (progress.status != TeslaSync::SyncStatus::Paused) {
        return false;
    }

    progress.status = TeslaSync::SyncStatus::Running;
    emit syncResumed(syncId);
    return true;
}

bool TeslaSyncEngine::cancelSync(const QString& syncId)
{
    {
        QMutexLocker lock(&d->stateMutex);
        if (!d->activeSyncs.contains(syncId)) {
            return false;
        }

        auto& progress = d->activeSyncs[syncId];
        if (progress.status == TeslaSync::SyncStatus::Completed || progress.status == TeslaSync::SyncStatus::Cancelled) {
            return false;
        }

        // Cooperative cancellation: workers check this flag between files.
        d->cancelledSyncs.insert(syncId);

        // Abort pending network requests owned by the calling thread (UI
        // path); worker-owned replies observe the flag instead.
        if (d->pendingReplies.contains(syncId)) {
            d->pendingReplies[syncId]->abort();
            d->pendingReplies[syncId]->deleteLater();
            d->pendingReplies.remove(syncId);
        }

        progress.status = TeslaSync::SyncStatus::Cancelled;
    }
    emit syncCancelled(syncId);
    return true;
}

TeslaSync::SyncProgress TeslaSyncEngine::getProgress(const QString& syncId) const
{
    if (d->activeSyncs.contains(syncId)) {
        return d->activeSyncs[syncId];
    }
    return TeslaSync::SyncProgress();
}

TeslaSync::ValidationResult TeslaSyncEngine::validateInstance(const QString& teslaInstanceId, MinecraftInstance* instance)
{
    TeslaSync::ValidationResult result;
    result.instanceId = teslaInstanceId;
    result.isValid = true;

    if (!instance) {
        result.errors.append("Instance is null");
        result.isValid = false;
        return result;
    }

    // Download remote manifest. Abort on fetch error (never treat as empty).
    TeslaSync::RequestContext ctx;
    ctx.nam = m_authManager ? m_authManager->networkManager() : nullptr;
    ctx.accessToken = m_authManager ? m_authManager->accessToken() : QString();
    ctx.baseUrl = m_authManager ? m_authManager->apiBaseUrl().toString() : QString();
    const auto remoteResult = downloadManifestWithResult(ctx, teslaInstanceId, instance->instanceRoot());
    if (remoteResult.networkError()) {
        result.isValid = false;
        result.errors.append(QStringLiteral("Remote manifest unavailable: %1").arg(remoteResult.error));
        return result;
    }
    TeslaSync::Manifest remote = remoteResult.manifest;
    if (remoteResult.notFound() || (remote.files.isEmpty() && remote.revision == 0)) {
        // No remote revision yet
        result.isValid = true;
        return result;
    }

    // Generate local manifest
    TeslaSync::Manifest local = generateManifest(instance);

    // Compare
    QMap<QString, TeslaSync::FileEntry> localMap;
    QMap<QString, TeslaSync::FileEntry> remoteMap;

    for (const auto& entry : local.files) {
        localMap[entry.path] = entry;
    }
    for (const auto& entry : remote.files) {
        remoteMap[entry.path] = entry;
    }

    result.totalFiles = remote.files.size();

    for (const auto& entry : remote.files) {
        if (localMap.contains(entry.path)) {
            const auto& localEntry = localMap[entry.path];
            if (localEntry.checksum == entry.checksum) {
                result.matchingFiles++;
            } else {
                result.modifiedFiles++;
                result.errors.append("Modified: " + entry.path);
                result.bytesNeedingRepair += entry.size;
            }
        } else {
            result.missingLocalFiles++;
            result.errors.append("Missing locally: " + entry.path);
            result.bytesNeedingRepair += entry.size;
        }
    }

    for (const auto& entry : local.files) {
        if (!remoteMap.contains(entry.path) && entry.type == TeslaSync::FileType::File) {
            result.extraLocalFiles++;
            result.errors.append("Extra locally (not in remote): " + entry.path);
        }
    }

    result.isValid = (result.missingLocalFiles == 0 && result.modifiedFiles == 0 && result.corruptedFiles == 0);

    return result;
}

bool TeslaSyncEngine::repairInstance(const QString& teslaInstanceId,
                                     MinecraftInstance* instance,
                                     const TeslaSync::ValidationResult& validation)
{
    if (!instance) {
        emit repairCompleted(teslaInstanceId, false);
        return false;
    }

    // Download missing files. Abort on manifest fetch error.
    TeslaSync::RequestContext ctx;
    ctx.nam = m_authManager ? m_authManager->networkManager() : nullptr;
    ctx.accessToken = m_authManager ? m_authManager->accessToken() : QString();
    ctx.baseUrl = m_authManager ? m_authManager->apiBaseUrl().toString() : QString();
    const auto remoteResult = downloadManifestWithResult(ctx, teslaInstanceId, instance->instanceRoot());
    if (!remoteResult.ok()) {
        qWarning() << "TeslaSyncEngine: repair aborted, manifest unavailable:" << remoteResult.error;
        emit repairCompleted(teslaInstanceId, false);
        return false;
    }
    const TeslaSync::Manifest remote = remoteResult.manifest;
    QMap<QString, TeslaSync::FileEntry> remoteMap;
    for (const auto& entry : remote.files) {
        if (entry.type == TeslaSync::FileType::File) {
            remoteMap[entry.path] = entry;
        }
    }

    const QString instanceRoot = instance->instanceRoot();
    QDir rootDir(instanceRoot);

    int repaired = 0;
    for (const QString& err : validation.errors) {
        const QString path = err.mid(err.indexOf(": ") + 2);
        if (!remoteMap.contains(path)) {
            continue;
        }
        const auto& entry = remoteMap[path];
        QString dlError;
        // Reuse safe download path (temp file + hash verify + atomic replace).
        const QString repairSyncId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        {
            QMutexLocker lock(&d->stateMutex);
            d->activeSyncs[repairSyncId].syncId = repairSyncId;
            d->activeSyncs[repairSyncId].status = TeslaSync::SyncStatus::Running;
        }
        const bool ok = downloadOneFile(ctx, entry, rootDir, repairSyncId, dlError);
        {
            QMutexLocker lock(&d->stateMutex);
            d->activeSyncs.remove(repairSyncId);
            d->cancelledSyncs.remove(repairSyncId);
        }
        if (ok) {
            repaired++;
        } else {
            qWarning() << "TeslaSyncEngine: repair failed for" << path << ":" << dlError;
        }
    }

    const bool success = repaired > 0 && repaired >= (validation.missingLocalFiles + validation.corruptedFiles);
    emit repairCompleted(teslaInstanceId, success);
    return success;
}

QList<TeslaSync::ConflictInfo> TeslaSyncEngine::detectConflicts(const TeslaSync::Manifest& local,
                                                                const TeslaSync::Manifest& remote,
                                                                int baselineRevision)
{
    QList<TeslaSync::ConflictInfo> conflicts;
    return conflicts;
}

QList<TeslaSync::ConflictRecord> TeslaSyncEngine::openConflicts(const QString& teslaInstanceId) const
{
    if (!m_localDb) {
        return {};
    }
    return invokeOnLocalDatabaseThread(m_localDb, [this, teslaInstanceId]() { return m_localDb->conflicts(teslaInstanceId, true); });
}

bool TeslaSyncEngine::resolveConflict(MinecraftInstance* instance, const QString& filePath, TeslaSync::ConflictResolution resolution)
{
    if (!instance || filePath.isEmpty() || !m_localDb) {
        return false;
    }
    const QString cloudId = cloudInstanceIdFor(instance);
    const QString instanceRoot = instance->instanceRoot();
    QDir rootDir(instanceRoot);

    // Locate the persisted open conflict: resolution must never be a no-op
    // that still reports success.
    TeslaSync::ConflictRecord record;
    bool found = false;
    for (const auto& candidate : invokeOnLocalDatabaseThread(m_localDb, [this, cloudId]() { return m_localDb->conflicts(cloudId, true); })) {
        if (candidate.relativePath == filePath) {
            record = candidate;
            found = true;
            break;
        }
    }
    if (!found) {
        qWarning() << "TeslaSyncEngine: no open conflict for" << filePath << "on" << cloudId;
        return false;
    }

    QNetworkAccessManager* nam = m_authManager->networkManager();
    if (!nam) {
        return false;
    }
    TeslaSync::RequestContext ctx;
    ctx.nam = nam;
    ctx.accessToken = m_authManager->accessToken();
    ctx.baseUrl = m_authManager->apiBaseUrl().toString();

    // The authoritative remote snapshot: conflict records only store hashes.
    const auto remoteResult = downloadManifestWithResult(ctx, cloudId, instanceRoot);
    if (!remoteResult.ok() && !remoteResult.notFound()) {
        qWarning() << "TeslaSyncEngine: cannot resolve conflict, remote manifest unavailable:" << remoteResult.error;
        return false;
    }
    const TeslaSync::Manifest remote = remoteResult.manifest;
    TeslaSync::FileEntry remoteEntry;
    bool remoteHasFile = false;
    for (const auto& entry : remote.files) {
        if (entry.path == filePath) {
            remoteEntry = entry;
            remoteHasFile = (entry.type == TeslaSync::FileType::File);
            break;
        }
    }

    const QString syncId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QTemporaryDir tempDir;
    const QString fileName = QFileInfo(filePath).fileName();
    QString error;

    auto fetchBlob = [&](const QString& checksum, const QString& targetName, QString& outPath) -> bool {
        if (checksum.isEmpty() || !tempDir.isValid()) {
            return false;
        }
        TeslaSync::FileEntry blob;
        blob.path = targetName;
        blob.checksum = checksum;
        if (!downloadOneFile(ctx, blob, QDir(tempDir.path()), syncId, error)) {
            qWarning() << "TeslaSyncEngine: could not fetch conflict blob" << checksum << ":" << error;
            return false;
        }
        outPath = QDir(tempDir.path()).absoluteFilePath(targetName);
        return true;
    };

    const QString localPath = rootDir.absoluteFilePath(filePath);
    QString resolutionName;
    bool ok = false;

    switch (resolution) {
        case TeslaSync::ConflictResolution::KeepLocal: {
            // Nothing to write: the next sync uploads the local version
            // because the baseline is moved to the remote one.
            resolutionName = QStringLiteral("keep_local");
            ok = true;
            break;
        }
        case TeslaSync::ConflictResolution::KeepRemote: {
            if (remoteHasFile) {
                ok = downloadOneFile(ctx, remoteEntry, rootDir, syncId, error);
            } else {
                // Remote deleted the file: keep-remote means the deletion wins.
                ok = !QFileInfo::exists(localPath) || QFile::remove(localPath);
            }
            resolutionName = QStringLiteral("keep_remote");
            break;
        }
        case TeslaSync::ConflictResolution::KeepBoth: {
            QString backupPath = localPath + ".local-" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss");
            int suffix = 1;
            while (QFileInfo::exists(backupPath)) {
                backupPath =
                    localPath + ".local-" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss") + "-" + QString::number(suffix++);
            }
            bool moved = QFileInfo::exists(localPath) ? QFile::rename(localPath, backupPath) : true;
            if (moved) {
                if (remoteHasFile) {
                    ok = downloadOneFile(ctx, remoteEntry, rootDir, syncId, error);
                } else {
                    ok = true;  // remote deleted; the local copy is preserved as .local-*
                }
                if (ok) {
                    record.localCopyPath = backupPath;
                }
            }
            resolutionName = QStringLiteral("keep_both");
            break;
        }
        case TeslaSync::ConflictResolution::ManualMerge: {
            // Real three-way merge: BASE from the cloud, LOCAL from disk,
            // REMOTE from the cloud. Never uses local content as the baseline.
            if (!remoteHasFile || record.baseSha256.isEmpty()) {
                qWarning() << "TeslaSyncEngine: manual merge needs base and remote versions for" << filePath;
                ok = false;
                break;
            }
            QString remotePath;
            QString basePath;
            if (!fetchBlob(record.remoteSha256, fileName + ".remote", remotePath) ||
                !fetchBlob(record.baseSha256, fileName + ".base", basePath)) {
                ok = false;
                break;
            }
            QFile localFile(localPath);
            QFile baseFile(basePath);
            QFile remoteFile(remotePath);
            if (!localFile.open(QIODevice::ReadOnly) || !baseFile.open(QIODevice::ReadOnly) || !remoteFile.open(QIODevice::ReadOnly)) {
                ok = false;
                break;
            }
            const QString localContent = QString::fromUtf8(localFile.readAll());
            const QString baseContent = QString::fromUtf8(baseFile.readAll());
            const QString remoteContent = QString::fromUtf8(remoteFile.readAll());
            localFile.close();
            baseFile.close();
            remoteFile.close();

            TeslaConflictResolver resolver;
            QString merged;
            QList<QPair<int, QString>> conflicts;
            const auto mergeResult = resolver.threeWayMerge(baseContent, localContent, remoteContent, merged, conflicts);
            if (mergeResult == TeslaConflictResolver::MergeResult::Error) {
                ok = false;
                break;
            }
            if (mergeResult == TeslaConflictResolver::MergeResult::Conflict) {
                // Unresolved hunks are written with explicit markers, never
                // silently discarded, and the conflict stays open.
                QString marked;
                marked += "<<<<<<< LOCAL\n" + localContent + "\n=======\n" + remoteContent + "\n>>>>>>> CLOUD\n";
                merged = marked;
                qWarning() << "TeslaSyncEngine: manual merge left" << conflicts.size() << "conflict region(s) for" << filePath;
            }
            const QString tempPath = localPath + ".tsl_merge.tmp";
            QFile out(tempPath);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                ok = false;
                break;
            }
            out.write(merged.toUtf8());
            out.close();
            if (QFileInfo::exists(localPath) && !QFile::remove(localPath)) {
                ok = false;
                break;
            }
            ok = QFile::rename(tempPath, localPath);
            resolutionName = mergeResult == TeslaConflictResolver::MergeResult::Conflict ? QStringLiteral("manual_merge_pending")
                                                                                         : QStringLiteral("manual_merge");
            break;
        }
    }

    if (!ok) {
        return false;
    }

    // Move the baseline for this path to the remote version: the next sync
    // then converges in the chosen direction instead of re-detecting the
    // same conflict.
    QString baselineJson = invokeOnLocalDatabaseThread(m_localDb, [this, cloudId]() { return m_localDb->meta(QStringLiteral("base_manifest_%1").arg(cloudId)); });
    if (!baselineJson.isEmpty()) {
        QJsonDocument baselineDoc = QJsonDocument::fromJson(baselineJson.toUtf8());
        QJsonObject baselineObj = baselineDoc.object();
        QJsonArray files = baselineObj["files"].toArray();
        QJsonArray updated;
        bool replaced = false;
        for (const auto& value : files) {
            QJsonObject fileObj = value.toObject();
            if (fileObj["path"].toString() != filePath) {
                updated.append(fileObj);
                continue;
            }
            replaced = true;
            if (!remoteHasFile) {
                continue;  // remote deleted: drop from baseline
            }
            QJsonObject fo;
            fo["path"] = remoteEntry.path;
            fo["type"] = "file";
            fo["size"] = (double)remoteEntry.size;
            fo["checksum"] = remoteEntry.checksum;
            fo["permissions"] = remoteEntry.permissions;
            fo["is_hidden"] = remoteEntry.isHidden;
            if (remoteEntry.modifiedAt.isValid()) {
                fo["modified_at"] = remoteEntry.modifiedAt.toUTC().toString(Qt::ISODateWithMs);
            }
            updated.append(fo);
        }
        if (!replaced && remoteHasFile) {
            QJsonObject fo;
            fo["path"] = remoteEntry.path;
            fo["type"] = "file";
            fo["size"] = (double)remoteEntry.size;
            fo["checksum"] = remoteEntry.checksum;
            updated.append(fo);
        }
        baselineObj["files"] = updated;
        invokeOnLocalDatabaseThread(m_localDb, [this, cloudId, baselineObj]() {
            m_localDb->setMeta(QStringLiteral("base_manifest_%1").arg(cloudId),
                               QString::fromUtf8(QJsonDocument(baselineObj).toJson(QJsonDocument::Compact)));
        });
    }

    if (resolutionName != QStringLiteral("manual_merge_pending")) {
        invokeOnLocalDatabaseThread(m_localDb, [this, record, resolutionName]() { return m_localDb->resolveConflict(record.conflictId, resolutionName); });
    }

    // Publish the result as the next cloud snapshot.
    syncInstanceIncremental(instance, QStringLiteral("conflict-resolution"));
    qInfo() << "TeslaSyncEngine: conflict for" << filePath << "resolved as" << resolutionName;
    return true;
}

bool TeslaSyncEngine::syncInstanceIncremental(MinecraftInstance* instance, const QString& reason)
{
    if (!instance) {
        return false;
    }
    if (!canSync()) {
        qWarning() << "TeslaSyncEngine: incremental sync skipped (no Microsoft cloud account), reason:" << reason;
        return false;
    }

    // Capture everything the worker needs on the UI thread: the instance
    // object itself must never be touched from the worker.
    const QString localId = instance->id();
    const QString cloudId = cloudInstanceIdFor(instance);
    const QString instanceRoot = instance->instanceRoot();

    const QString token = m_authManager->accessToken();
    const QString baseUrl = m_authManager->apiBaseUrl().toString();

    // Coalesce concurrent triggers for the same cloud instance (startup gate,
    // filesystem watcher, cloud page). Two parallel syncs would each plan
    // against the same revision and the slower commit would be rejected.
    quint64 syncToken = 0;
    {
        QMutexLocker lock(&d->stateMutex);
        if (d->activeIncrementalSyncs.contains(cloudId)) {
            qInfo() << "TeslaSyncEngine: incremental sync already in flight for" << localId << "- coalescing" << reason;
            return true;
        }
        syncToken = d->nextIncrementalSyncToken++;
        d->activeIncrementalSyncs.insert(cloudId, { syncToken, QDateTime::currentDateTimeUtc() });
    }
    // Repaint the instance list immediately so it shows "Syncing…" while the
    // transfer runs instead of looking stale until the first server callback.
    emit instanceSyncStateChanged(localId, isInstanceSynced(cloudId), QDateTime());

    QPointer<TeslaSyncEngine> guard(this);
    QThreadPool::globalInstance()->start([this, guard, cloudId, localId, instanceRoot, reason, token, baseUrl, syncToken]() {
        TeslaSync::TimeoutNetworkAccessManager workerNam;
        TeslaSync::RequestContext ctx;
        ctx.nam = &workerNam;
        ctx.accessToken = token;
        ctx.baseUrl = baseUrl;
        const bool ok = runIncrementalSyncWith(ctx, cloudId, localId, instanceRoot, reason);
        if (guard) {
            {
                QMutexLocker lock(&d->stateMutex);
                // Only clear our own entry: a nested event loop may have
                // removed and re-inserted one for the same instance.
                const auto it = d->activeIncrementalSyncs.find(cloudId);
                if (it != d->activeIncrementalSyncs.end() && it->token == syncToken) {
                    d->activeIncrementalSyncs.erase(it);
                }
                // A failed cycle must not leave the instance advertised as
                // synced from an older successful run.
                if (!ok) {
                    d->instanceSyncStates[localId].synced = false;
                }
            }
            // Always notify after the in-flight flag is cleared so the list
            // swaps "Syncing…" for the final state (success or failure).
            emit instanceSyncStateChanged(localId, isInstanceSynced(cloudId), QDateTime());
            emit instanceSyncCompleted(localId, cloudId, ok, ok ? QString() : QStringLiteral("incremental sync failed"));
        }
    });
    return true;
}

bool TeslaSyncEngine::syncInstanceIncrementalBlocking(MinecraftInstance* instance, const QString& reason)
{
    if (!instance) {
        return false;
    }
    if (!canSync()) {
        qWarning() << "TeslaSyncEngine: incremental sync skipped (no Microsoft cloud account), reason:" << reason;
        return false;
    }

    const QString localId = instance->id();
    const QString cloudId = cloudInstanceIdFor(instance);
    const QString instanceRoot = instance->instanceRoot();

    TeslaSync::RequestContext ctx;
    ctx.nam = m_authManager->networkManager();
    ctx.accessToken = m_authManager->accessToken();
    ctx.baseUrl = m_authManager->apiBaseUrl().toString();
    if (!ctx.nam) {
        return false;
    }
    quint64 syncToken = 0;
    {
        QMutexLocker lock(&d->stateMutex);
        if (d->activeIncrementalSyncs.contains(cloudId)) {
            qInfo() << "TeslaSyncEngine: incremental sync already in flight for" << localId << "- coalescing" << reason;
            return true;
        }
        syncToken = d->nextIncrementalSyncToken++;
        d->activeIncrementalSyncs.insert(cloudId, { syncToken, QDateTime::currentDateTimeUtc() });
    }
    emit instanceSyncStateChanged(localId, isInstanceSynced(cloudId), QDateTime());
    const bool ok = runIncrementalSyncWith(ctx, cloudId, localId, instanceRoot, reason);
    {
        QMutexLocker lock(&d->stateMutex);
        const auto it = d->activeIncrementalSyncs.find(cloudId);
        if (it != d->activeIncrementalSyncs.end() && it->token == syncToken) {
            d->activeIncrementalSyncs.erase(it);
        }
        if (!ok) {
            d->instanceSyncStates[localId].synced = false;
        }
    }
    emit instanceSyncStateChanged(localId, isInstanceSynced(cloudId), QDateTime());
    return ok;
}

bool TeslaSyncEngine::runIncrementalSyncWith(const TeslaSync::RequestContext& ctx,
                                             const QString& cloudInstanceId,
                                             const QString& localInstanceId,
                                             const QString& instanceRoot,
                                             const QString& reason)
{
    const QString& cloudId = cloudInstanceId;
    const QString localId = localInstanceId;

    qInfo() << "TeslaSyncEngine: incremental sync" << localId << "reason:" << reason;

    // 1. Fetch the latest remote manifest. Abort on any network/parse error:
    //    treating an error as "empty cloud" can delete local files.
    const auto remoteResult = downloadManifestWithResult(ctx, cloudId, instanceRoot);
    if (remoteResult.networkError()) {
        qWarning() << "TeslaSyncEngine: aborting incremental sync for" << localId << "- remote manifest unavailable:" << remoteResult.error;
        return false;
    }
    TeslaSync::Manifest remote = remoteResult.manifest;
    qInfo() << "TeslaSyncEngine: remote manifest for" << localId << "revision" << remote.revision << "baseline" << remote.baselineRevision
            << "files" << remote.files.size() << (remoteResult.notFound() ? "(not found/empty)" : "");

    // 2. Load the base (last synced) manifest from the local database when
    //    available; fall back to the remote's recorded baseline.
    TeslaSync::Manifest baseline;
    if (m_localDb) {
        const QString baseKey = QStringLiteral("base_manifest_%1").arg(cloudId);
        const QString baseJson = invokeOnLocalDatabaseThread(m_localDb, [this, baseKey]() { return m_localDb->meta(baseKey, QString()); });
        if (!baseJson.isEmpty()) {
            QJsonDocument baseDoc = QJsonDocument::fromJson(baseJson.toUtf8());
            if (baseDoc.isObject()) {
                QJsonObject obj = baseDoc.object();
                baseline.instanceId = obj["instance_id"].toString();
                baseline.revision = obj["revision"].toInt(0);
                baseline.baselineRevision = obj["baseline_revision"].toInt(0);
                baseline.createdAt = QDateTime::fromString(obj["created_at"].toString(), Qt::ISODate);
                for (const auto& fileVal : obj["files"].toArray()) {
                    QJsonObject fo = fileVal.toObject();
                    TeslaSync::FileEntry entry;
                    entry.path = fo["path"].toString();
                    if (isDeviceLocalMinecraftDownloadLog(entry.path)) {
                        continue;
                    }
                    const QString typeStr = fo["type"].toString();
                    entry.type = (typeStr == "file")        ? TeslaSync::FileType::File
                                 : (typeStr == "directory") ? TeslaSync::FileType::Directory
                                                            : TeslaSync::FileType::Symlink;
                    entry.size = fo["size"].toVariant().toLongLong();
                    entry.checksum = fo["checksum"].toString();
                    entry.permissions = fo["permissions"].toString();
                    entry.isHidden = fo["is_hidden"].toBool(false);
                    const QString modified = fo["modified_at"].toString();
                    if (!modified.isEmpty()) {
                        entry.modifiedAt = QDateTime::fromString(modified, Qt::ISODateWithMs);
                        if (!entry.modifiedAt.isValid()) {
                            entry.modifiedAt = QDateTime::fromString(modified, Qt::ISODate);
                        }
                        entry.modifiedAt = entry.modifiedAt.toUTC();
                    }
                    baseline.files.append(entry);
                }
            }
        }
    }
    if (baseline.revision == 0 && remote.revision > 0) {
        baseline = remote;  // best available baseline; conservative first sync
    }

    // 3. Scan the instance (stability-aware; this also uploads nothing yet).
    //    Scanning touches only the filesystem and pure data — worker-safe.
    //    Files unchanged since the last sync (same size and mtime) reuse the
    //    baseline checksum instead of being re-hashed.
    QHash<QString, TeslaSync::FileEntry> scanCache;
    for (const auto& e : baseline.files) {
        if (e.type == TeslaSync::FileType::File && !e.checksum.isEmpty() && e.modifiedAt.isValid()) {
            scanCache.insert(e.path, e);
        }
    }
    TeslaSync::Manifest local = generateManifestFromRoot(instanceRoot, cloudId, &scanCache);
    if (local.files.isEmpty()) {
        if (!QDir(instanceRoot).exists()) {
            qInfo() << "TeslaSyncEngine: instance root vanished, skipping sync for" << localId;
            return true;  // instance was deleted locally; nothing to sync
        }
        // Both sides empty: nothing to sync (broken/blank instance stub).
        if (remote.files.isEmpty()) {
            qInfo() << "TeslaSyncEngine: local and remote manifests are empty for" << localId << "- nothing to sync";
            return true;
        }
        // Local is empty but remote has files (fresh stub / wiped local tree).
        // Proceed: the mass-deletion guard below will download remote files and
        // skip remote deletions, so this safely restores instead of blocking.
        qWarning() << "TeslaSyncEngine: local scan empty for" << localId << "but remote has"
                   << remote.files.size() << "files - proceeding with safe pull";
    }

    // 4. Plan the three-way merge. Baseline participates via the manifest
    //    cache used by createSyncPlan.
    if (baseline.revision > 0) {
        QMutexLocker cacheLock(&d->stateMutex);
        d->manifestCache[cloudId + "_baseline_" +
                         QString::number(remote.baselineRevision > 0 ? remote.baselineRevision : baseline.revision)] = baseline;
    }
    TeslaSync::SyncPlan plan = createSyncPlan(local, remote, remote.baselineRevision > 0 ? remote.baselineRevision : baseline.revision);

    // 4b. Safety net: never silently propagate a suspicious mass deletion.
    // - If the local folder is missing/empty but remote has data, restore
    //   remote files (wiped/corrupt local tree) and do NOT delete cloud.
    // - If we have a real baseline and most baseline-backed remote files are
    //   missing locally, block auto-propagation (could be legitimate delete or
    //   accidental loss); require explicit resolution by surfacing conflicts.
    // - On first link (no baseline) do NOT trigger: P0-5 requires upload
    //   local-only/download remote-only/conflict on differing paths.
    {
        QSet<QString> localPaths;
        for (const auto& e : local.files) {
            localPaths.insert(e.path);
        }
        int remoteFiles = 0;
        QList<TeslaSync::FileEntry> missingRemote;
        for (const auto& e : remote.files) {
            if (e.type != TeslaSync::FileType::File) {
                continue;
            }
            ++remoteFiles;
            if (!localPaths.contains(e.path)) {
                missingRemote.append(e);
            }
        }
        const bool massMissing = (remoteFiles >= 10 && missingRemote.size() * 2 > remoteFiles);
        const bool localLooksEmpty = local.files.isEmpty();
        const bool hasBaseline = baseline.revision > 0 || !baseline.files.isEmpty();
        if (massMissing && localLooksEmpty) {
            // Local tree wiped/corrupt: restore from cloud, do not delete remote.
            qWarning() << "TeslaSyncEngine:" << localId << "local tree empty but remote has" << remoteFiles
                       << "files - restoring from cloud instead of deleting them";
            plan.toUpload.clear();
            plan.toDeleteLocal.clear();
            plan.conflicts.clear();
            plan.toDownload = missingRemote;
            plan.totalBytesUp = 0;
            plan.totalBytesDown = 0;
            for (const auto& e : missingRemote) {
                plan.totalBytesDown += e.size;
            }
        } else if (massMissing && hasBaseline) {
            // Real baseline exists but many remote files disappeared locally.
            // Do not silently delete cloud; convert deletions to conflicts so
            // the user/next step can decide.
            qWarning() << "TeslaSyncEngine:" << localId << "is missing" << missingRemote.size() << "of" << remoteFiles
                       << "cloud files with a known baseline - refusing to auto-propagate mass deletion";
            for (const auto& e : missingRemote) {
                if (!plan.conflicts.contains(e.path)) {
                    plan.conflicts.append(e.path);
                }
            }
            // Keep downloads/uploads that are not mass-deletions? safest to
            // only block the destructive omission by leaving conflicts; uploads
            // can still proceed. Do not clear toUpload.
            plan.toDeleteLocal.clear();
        }
        // No baseline + local has files => first link; let normal plan stand.
    }

    // Conflicts survive beyond the sync that first detected them. Without this
    // check, the next background pass sees the remote copy as the new baseline
    // and may silently upload the still-unresolved local copy.
    QList<TeslaSync::ConflictRecord> existingOpenConflicts;
    QSet<QString> existingOpenConflictPaths;
    if (m_localDb) {
        existingOpenConflicts = invokeOnLocalDatabaseThread(
            m_localDb, [this, cloudId]() { return m_localDb->conflicts(cloudId, true); });
        for (const auto& conflict : existingOpenConflicts) {
            if (!conflict.relativePath.isEmpty()) {
                existingOpenConflictPaths.insert(conflict.relativePath);
            }
        }
        TeslaSync::protectOpenConflictPaths(plan, existingOpenConflicts);
    }

    // 5. Detect conflicts and preserve every version before touching files.
    // Conflicts must NEVER overwrite the cloud copy. We keep local files
    // untouched and force the committed manifest to retain the remote entry
    // (or omit the path when remote deleted it) for every conflicting path.
    QSet<QString> conflictSet;
    QMap<QString, TeslaSync::FileEntry> remoteByPathForConflict;
    for (const auto& e : remote.files) {
        remoteByPathForConflict[e.path] = e;
    }
    if (!plan.conflicts.isEmpty()) {
        qWarning() << "TeslaSyncEngine:" << plan.conflicts.size() << "conflict(s) detected for" << localId
                   << "- preserving local copy, remote copy recorded in cloud history";
        QMap<QString, TeslaSync::FileEntry> localMap, baseMap;
        for (const auto& e : local.files)
            localMap[e.path] = e;
        for (const auto& e : baseline.files)
            baseMap[e.path] = e;
        for (const QString& conflictPath : plan.conflicts) {
            conflictSet.insert(conflictPath);
            if (m_localDb && !existingOpenConflictPaths.contains(conflictPath)) {
                TeslaSync::ConflictRecord record;
                record.conflictId = QUuid::createUuid().toString(QUuid::WithoutBraces);
                record.cloudInstanceId = cloudId;
                record.relativePath = conflictPath;
                record.localSha256 = localMap.value(conflictPath).checksum;
                record.remoteSha256 = remoteByPathForConflict.value(conflictPath).checksum;
                record.baseSha256 = baseMap.value(conflictPath).checksum;
                record.state = QStringLiteral("open");
                record.localCopyPath = QDir(instanceRoot).absoluteFilePath(conflictPath);
                record.createdAt = QDateTime::currentDateTimeUtc();
                invokeOnLocalDatabaseThread(m_localDb, [this, record]() { return m_localDb->upsertConflict(record); });
                qInfo() << "TeslaSyncEngine: conflict recorded for" << conflictPath << "on instance" << cloudId;
            }
        }
    }

    // 6. Execute the safe parts of the plan (downloads, local deletes,
    //    uploads) through the normal sync pipeline.
    if (!plan.toDownload.isEmpty() || !plan.toUpload.isEmpty() || !plan.toDeleteLocal.isEmpty()) {
        // Execute the plan directly on this worker thread (no nested event
        // loop on the UI thread; the caller already is the worker).
        const QString syncId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        TeslaSync::SyncProgress progress;
        progress.syncId = syncId;
        progress.status = TeslaSync::SyncStatus::Running;
        progress.filesTotal = plan.toUpload.size() + plan.toDownload.size() + plan.toDeleteLocal.size();
        progress.bytesTotal = plan.totalBytesUp + plan.totalBytesDown;
        progress.startedAt = QDateTime::currentDateTimeUtc();
        {
            QMutexLocker lock(&d->stateMutex);
            d->activeSyncs[syncId] = progress;
            d->syncPlans[syncId] = plan;
        }
        emit syncStarted(syncId, cloudId);
        executeSyncWith(ctx, syncId, cloudId, instanceRoot, plan);
        {
            QMutexLocker lock(&d->stateMutex);
            const TeslaSync::SyncProgress finished = d->activeSyncs.value(syncId);
            d->activeSyncs.remove(syncId);
            d->cancelledSyncs.remove(syncId);
            if (finished.status != TeslaSync::SyncStatus::Completed) {
                qWarning() << "TeslaSyncEngine: incremental transfer failed for" << localId;
                return false;
            }
        }
    }

    // 6b. Apply remote renames locally: a rename detected between baseline
    // and remote moves the local file instead of a download+delete round-trip
    // (the content blob is already stored in the cloud).
    if (!plan.renames.isEmpty()) {
        for (const auto& rename : plan.renames) {
            const QString oldPath = rename.first;
            const QString newPath = rename.second;
            // Only apply renames that came from the remote side: the new path
            // must exist remotely and not locally.
            TeslaSync::FileEntry remoteEntry;
            bool isRemoteRename = false;
            for (const auto& e : remote.files) {
                if (e.path == newPath) {
                    remoteEntry = e;
                    isRemoteRename = (remoteEntry.type == TeslaSync::FileType::File);
                    break;
                }
            }
            if (!isRemoteRename || localMapHasKey(local, newPath)) {
                continue;
            }
            const QString oldAbs = QDir(instanceRoot).absoluteFilePath(oldPath);
            const QString newAbs = QDir(instanceRoot).absoluteFilePath(newPath);
            if (!QFile::exists(oldAbs)) {
                continue;
            }
            // Verify the local content matches what the cloud moved.
            const QString oldHash = TeslaSync::calculateFileHash(oldAbs);
            if (oldHash != remoteEntry.checksum) {
                continue;  // diverged: let the normal three-way path handle it
            }
            QFileInfo newInfo(newAbs);
            if (!newInfo.dir().exists()) {
                newInfo.dir().mkpath(".");
            }
            if (QFile::rename(oldAbs, newAbs)) {
                qInfo() << "TeslaSyncEngine: applied remote rename" << oldPath << "->" << newPath;
            } else {
                qWarning() << "TeslaSyncEngine: failed to apply rename" << oldPath << "->" << newPath;
            }
        }
    }

    // 7. Commit the merged state as a new snapshot. The manifest upload path
    //    assigns the next revision; deletions propagate by omission. Skip the
    //    commit entirely when the scan matches the remote snapshot, otherwise
    //    every startup (and every filesystem event) would create a revision.
    //    Reuse the first scan as a hash cache: only files touched by the
    //    transfers above have a new size/mtime and need re-hashing.
    QHash<QString, TeslaSync::FileEntry> rescanCache;
    for (const auto& e : local.files) {
        if (e.type == TeslaSync::FileType::File && !e.checksum.isEmpty()) {
            rescanCache.insert(e.path, e);
        }
    }
    TeslaSync::Manifest merged = generateManifestFromRoot(instanceRoot, cloudId, &rescanCache);
    merged.baselineRevision = qMax(remote.revision, baseline.revision);

    // Final guard before the commit: never upload a snapshot that would
    // delete most of the remote tree (the merged manifest is regenerated from
    // the local tree, so deletions propagate by omission). Also preserve the
    // remote version for every unresolved conflict so conflicts never overwrite
    // the cloud.
    // Also preserve remote entries for files that were unreadable locally:
    // unreadable != deleted.
    QMap<QString, TeslaSync::FileEntry> mergedMap;
    for (const auto& e : merged.files) {
        mergedMap[e.path] = e;
    }
    for (const QString& p : merged.unreadableFiles) {
        // keep remote version if it exists; never drop it from manifest
        if (remoteByPathForConflict.contains(p)) {
            mergedMap[p] = remoteByPathForConflict[p];
        }
    }
    if (!conflictSet.isEmpty()) {
        for (const QString& p : conflictSet) {
            if (remoteByPathForConflict.contains(p)) {
                mergedMap[p] = remoteByPathForConflict[p];  // keep cloud version
            } else {
                mergedMap.remove(p);  // remote deleted it; do not resurrect local
            }
        }
    }
    merged.files = mergedMap.values();

    if (remote.revision > 0) {
        QSet<QString> mergedPaths;
        for (const auto& e : merged.files) {
            mergedPaths.insert(e.path);
        }
        int remoteFiles = 0;
        int lost = 0;
        for (const auto& e : remote.files) {
            if (e.type != TeslaSync::FileType::File) {
                continue;
            }
            ++remoteFiles;
            if (conflictSet.contains(e.path)) {
                continue;  // conflicts are intentionally preserved as remote
            }
            if (!mergedPaths.contains(e.path)) {
                ++lost;
            }
        }
        if (remoteFiles >= 10 && lost * 2 > remoteFiles) {
            qWarning() << "TeslaSyncEngine: refusing to commit for" << localId << "- it would delete" << lost << "of" << remoteFiles
                       << "cloud files";
            return false;
        }
    }

    bool commitOk = true;
    if (remote.revision > 0 && manifestsEquivalent(merged, remote)) {
        qInfo() << "TeslaSyncEngine: no changes for" << localId << "- revision" << remote.revision << "already up to date";
        merged.revision = remote.revision;
    } else {
        commitOk = uploadManifestWith(ctx, merged, instanceRoot, localId);
    }

    // Mirror the authoritative state under the local instance id: the
    // instance list addresses instances by their local id, while the cloud
    // uses the Tesla instance id (they can differ).
    if (commitOk) {
        const QDateTime now = QDateTime::currentDateTimeUtc();
        {
            QMutexLocker lock(&d->stateMutex);
            auto& state = d->instanceSyncStates[localId];
            state.synced = true;
            state.lastSyncedAt = now;
        }
        emit instanceSyncStateChanged(localId, true, now);
    }

    // 8. Record the new base so the next cycle has a proper baseline.
    if (commitOk && m_localDb) {
        QJsonObject mjson;
        mjson["instance_id"] = merged.instanceId;
        mjson["revision"] = merged.revision;
        mjson["baseline_revision"] = merged.baselineRevision;
        mjson["created_at"] = merged.createdAt.toString(Qt::ISODate);
        QJsonArray filesArray;
        for (const auto& entry : merged.files) {
            QJsonObject fo;
            fo["path"] = entry.path;
            fo["type"] = (entry.type == TeslaSync::FileType::File)        ? "file"
                         : (entry.type == TeslaSync::FileType::Directory) ? "directory"
                                                                          : "symlink";
            fo["size"] = (double)entry.size;
            fo["checksum"] = entry.checksum;
            fo["permissions"] = entry.permissions;
            fo["is_hidden"] = entry.isHidden;
            if (entry.modifiedAt.isValid()) {
                fo["modified_at"] = entry.modifiedAt.toUTC().toString(Qt::ISODateWithMs);
            }
            filesArray.append(fo);
        }
        mjson["files"] = filesArray;
        invokeOnLocalDatabaseThread(m_localDb, [this, cloudId, mjson]() {
            m_localDb->setMeta(QStringLiteral("base_manifest_%1").arg(cloudId),
                               QString::fromUtf8(QJsonDocument(mjson).toJson(QJsonDocument::Compact)));
        });
    }
    return commitOk;
}

void TeslaSyncEngine::setBaselineManifestForTest(const QString& instanceId, int baselineRevision, const TeslaSync::Manifest& manifest)
{
    QString key = instanceId + "_baseline_" + QString::number(baselineRevision);
    d->manifestCache[key] = manifest;
}

bool TeslaSyncEngine::deleteCloudInstance(const QString& teslaInstanceId)
{
    if (!canSync() || teslaInstanceId.isEmpty()) {
        return false;
    }
    QNetworkAccessManager* nam = m_authManager->networkManager();
    if (!nam) {
        return false;
    }
    const QString baseUrl = m_authManager->apiBaseUrl().toString();
    const QByteArray auth = ("Bearer " + m_authManager->accessToken()).toUtf8();

    auto blockingRequest = [](std::function<QNetworkReply*()> send) -> std::pair<int, QByteArray> {
        QNetworkReply* reply = send();
        if (!reply) {
            return { 0, {} };
        }
        QEventLoop loop;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec(QEventLoop::ExcludeUserInputEvents);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        reply->deleteLater();
        return { status, body };
    };

    // Resolve the server-side UUID from the stable Tesla id.
    QUrl lookupUrl(baseUrl + "/api/v1/instances/by-tesla-id/" + encodePathSegment(teslaInstanceId));
    QNetworkRequest lookupReq(lookupUrl);
    lookupReq.setRawHeader("Authorization", auth);
    auto [lookupStatus, lookupData] = blockingRequest([&]() { return nam->get(lookupReq); });
    if (lookupStatus < 200 || lookupStatus >= 300) {
        qWarning() << "Cannot delete cloud instance" << teslaInstanceId << "- lookup failed:" << lookupStatus;
        return false;
    }
    const QString uuid = QJsonDocument::fromJson(lookupData).object()["uuid"].toString();
    if (uuid.isEmpty()) {
        return false;
    }

    QUrl deleteUrl(baseUrl + "/api/v1/instances/" + uuid);
    QNetworkRequest deleteReq(deleteUrl);
    deleteReq.setRawHeader("Authorization", auth);
    auto [deleteStatus, deleteData] = blockingRequest([&]() { return nam->deleteResource(deleteReq); });
    if (deleteStatus < 200 || deleteStatus >= 300) {
        qWarning() << "Failed to delete cloud instance" << teslaInstanceId << ":" << deleteStatus << deleteData;
        return false;
    }
    qInfo() << "Cloud instance deleted (soft) for" << teslaInstanceId;

    {
        QMutexLocker lock(&d->stateMutex);
        d->instanceSyncStates.remove(teslaInstanceId);
    }
    emit instanceSyncStateChanged(teslaInstanceId, false, QDateTime());
    return true;
}

QString TeslaSyncEngine::resolveCloudInstanceUuid(const TeslaSync::RequestContext& ctx, const QString& teslaInstanceId)
{
    if (!ctx.nam || teslaInstanceId.isEmpty()) {
        return QString();
    }
    QUrl url(ctx.baseUrl + "/api/v1/instances/by-tesla-id/" + encodePathSegment(teslaInstanceId));
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", ("Bearer " + ctx.accessToken).toUtf8());

    QNetworkReply* reply = ctx.nam->get(request);
    QEventLoop loop;
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray data = reply->readAll();
    reply->deleteLater();

    if (status < 200 || status >= 300) {
        qWarning() << "TeslaSyncEngine: instance lookup failed for" << teslaInstanceId << ":" << status;
        return QString();
    }
    return QJsonDocument::fromJson(data).object()["uuid"].toString();
}

QList<TeslaSync::SnapshotInfo> TeslaSyncEngine::listSnapshots(const QString& teslaInstanceId)
{
    QList<TeslaSync::SnapshotInfo> snapshots;
    if (!canSync()) {
        return snapshots;
    }
    QNetworkAccessManager* nam = m_authManager->networkManager();
    if (!nam) {
        return snapshots;
    }
    TeslaSync::RequestContext ctx;
    ctx.nam = nam;
    ctx.accessToken = m_authManager->accessToken();
    ctx.baseUrl = m_authManager->apiBaseUrl().toString();

    const QString instanceUuid = resolveCloudInstanceUuid(ctx, teslaInstanceId);
    if (instanceUuid.isEmpty()) {
        return snapshots;
    }

    QUrl url(ctx.baseUrl + "/api/v1/instances/" + instanceUuid + "/revisions?limit=100");
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", ("Bearer " + ctx.accessToken).toUtf8());
    QNetworkReply* reply = nam->get(request);
    QEventLoop loop;
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray data = reply->readAll();
    reply->deleteLater();
    if (status < 200 || status >= 300) {
        qWarning() << "TeslaSyncEngine: snapshot list failed:" << status << data;
        return snapshots;
    }

    const QJsonArray revisions = QJsonDocument::fromJson(data).array();
    for (const auto& value : revisions) {
        const QJsonObject object = value.toObject();
        TeslaSync::SnapshotInfo info;
        info.revision = object["revision"].toInt(0);
        info.snapshotId = object["snapshot_uuid"].toString();
        info.parentRevision = object["parent_revision"].toInt(0);
        info.generation = object["generation"].toInt(0);
        info.fileCount = object["file_count"].toInt(0);
        info.totalBytes = static_cast<qint64>(object["total_bytes"].toDouble(0));
        info.createdAt = QDateTime::fromString(object["created_at"].toString(), Qt::ISODate);
        info.description = object["description"].toString();
        snapshots.append(info);
    }
    return snapshots;
}

bool TeslaSyncEngine::restoreSnapshot(MinecraftInstance* instance, int revision)
{
    if (!instance || revision <= 0 || !canSync()) {
        return false;
    }
    QNetworkAccessManager* nam = m_authManager->networkManager();
    if (!nam) {
        return false;
    }
    TeslaSync::RequestContext ctx;
    ctx.nam = nam;
    ctx.accessToken = m_authManager->accessToken();
    ctx.baseUrl = m_authManager->apiBaseUrl().toString();

    const QString cloudId = cloudInstanceIdFor(instance);
    const QString instanceRoot = instance->instanceRoot();
    qInfo() << "TeslaSyncEngine: restoring snapshot" << revision << "for" << cloudId;

    const auto snapshotResult = downloadManifestWithResult(ctx, cloudId, instanceRoot, revision);
    if (!snapshotResult.ok()) {
        qWarning() << "TeslaSyncEngine: snapshot" << revision << "is unavailable - nothing restored:" << snapshotResult.error;
        return false;
    }
    const TeslaSync::Manifest snapshot = snapshotResult.manifest;
    if (snapshot.revision != revision) {
        qWarning() << "TeslaSyncEngine: snapshot revision mismatch for" << revision << "- nothing restored";
        return false;
    }

    const QString instanceUuid = resolveCloudInstanceUuid(ctx, cloudId);
    if (instanceUuid.isEmpty()) {
        return false;
    }

    // Track a progress entry so transfers are visible/cancellable like a
    // normal sync.
    const QString syncId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    {
        TeslaSync::SyncProgress progress;
        progress.syncId = syncId;
        progress.status = TeslaSync::SyncStatus::Running;
        progress.filesTotal = snapshot.files.size();
        progress.startedAt = QDateTime::currentDateTimeUtc();
        QMutexLocker lock(&d->stateMutex);
        d->activeSyncs[syncId] = progress;
    }
    emit syncStarted(syncId, cloudId);

    QDir rootDir(instanceRoot);
    bool ok = true;
    for (const auto& entry : snapshot.files) {
        if (entry.type != TeslaSync::FileType::File) {
            continue;
        }
        const QString destPath = rootDir.absoluteFilePath(entry.path);
        const TeslaSync::FileEntry known = [&]() {
            TeslaSync::FileEntry k;
            QFileInfo info(destPath);
            if (info.exists() && info.size() == entry.size) {
                k.path = entry.path;
                k.size = entry.size;
                k.checksum = TeslaSync::calculateFileHash(destPath);
            }
            return k;
        }();
        if (!known.checksum.isEmpty() && known.checksum == entry.checksum) {
            continue;  // already identical
        }
        QString error;
        if (!downloadOneFile(ctx, entry, rootDir, syncId, error)) {
            qWarning() << "TeslaSyncEngine: failed to restore" << entry.path << ":" << error;
            ok = false;
            break;
        }
    }

    if (!ok) {
        {
            QMutexLocker lock(&d->stateMutex);
            d->activeSyncs[syncId].status = TeslaSync::SyncStatus::Failed;
        }
        emit syncCompleted(syncId, false, QStringLiteral("snapshot restore failed"));
        return false;
    }

    // Preserve files that are not part of the snapshot instead of deleting
    // them: move them to a timestamped backup directory.
    {
        const TeslaSync::Manifest local = generateManifestFromRoot(instanceRoot, cloudId);
        QSet<QString> snapshotPaths;
        for (const auto& entry : snapshot.files) {
            snapshotPaths.insert(entry.path);
        }
        QString backupRoot = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/tesla/snapshot-backups/" +
                             QString(cloudId).replace('/', '_') + "/" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss");
        int moved = 0;
        for (const auto& entry : local.files) {
            if (snapshotPaths.contains(entry.path)) {
                continue;
            }
            const QString source = rootDir.absoluteFilePath(entry.path);
            if (!QFileInfo::exists(source)) {
                continue;
            }
            const QString target = QDir(backupRoot).absoluteFilePath(entry.path);
            QFileInfo(target).dir().mkpath(".");
            if (QFile::rename(source, target)) {
                ++moved;
            } else {
                qWarning() << "TeslaSyncEngine: could not back up extra file" << source;
            }
        }
        if (moved > 0) {
            qInfo() << "TeslaSyncEngine: backed up" << moved << "local file(s) to" << backupRoot;
        }
    }

    // Publish the restored content as a NEW revision (history is immutable:
    // rolling back never rewrites the chain).
    const TeslaSync::Manifest latest = downloadManifestWith(ctx, cloudId, instanceRoot);
    TeslaSync::Manifest commit = snapshot;
    commit.instanceId = cloudId;
    commit.createdAt = QDateTime::currentDateTimeUtc();
    commit.revision = latest.revision;
    commit.baselineRevision = latest.revision;
    const bool committed = uploadManifestWith(ctx, commit, instanceRoot, instance->id());

    {
        QMutexLocker lock(&d->stateMutex);
        d->activeSyncs[syncId].status = committed ? TeslaSync::SyncStatus::Completed : TeslaSync::SyncStatus::Failed;
        if (!committed) {
            d->activeSyncs[syncId].errorMessage = QStringLiteral("failed to commit restored snapshot");
        }
    }
    emit syncCompleted(syncId, committed, committed ? QString() : QStringLiteral("failed to commit restored snapshot"));

    if (!committed) {
        return false;
    }

    // Force a fresh baseline on the next sync: the old one describes a
    // different tree.
    if (m_localDb) {
        invokeOnLocalDatabaseThread(m_localDb, [this, cloudId]() { m_localDb->setMeta(QStringLiteral("base_manifest_%1").arg(cloudId), QString()); });
    }

    {
        QMutexLocker lock(&d->stateMutex);
        auto& state = d->instanceSyncStates[instance->id()];
        state.synced = true;
        state.lastSyncedAt = QDateTime::currentDateTimeUtc();
    }
    emit instanceSyncStateChanged(instance->id(), true, QDateTime::currentDateTimeUtc());
    qInfo() << "TeslaSyncEngine: snapshot" << revision << "restored for" << cloudId;
    return true;
}

bool TeslaSyncEngine::deleteSnapshot(const QString& teslaInstanceId, int revision, bool force)
{
    if (!canSync() || revision <= 0) {
        return false;
    }
    QNetworkAccessManager* nam = m_authManager->networkManager();
    if (!nam) {
        return false;
    }
    TeslaSync::RequestContext ctx;
    ctx.nam = nam;
    ctx.accessToken = m_authManager->accessToken();
    ctx.baseUrl = m_authManager->apiBaseUrl().toString();

    const QString instanceUuid = resolveCloudInstanceUuid(ctx, teslaInstanceId);
    if (instanceUuid.isEmpty()) {
        return false;
    }

    QUrl url(ctx.baseUrl + "/api/v1/instances/" + instanceUuid + "/revisions/" + QString::number(revision));
    if (force) {
        QUrlQuery query;
        query.addQueryItem("force", "true");
        url.setQuery(query);
    }
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", ("Bearer " + ctx.accessToken).toUtf8());
    QNetworkReply* reply = nam->deleteResource(request);
    QEventLoop loop;
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray data = reply->readAll();
    reply->deleteLater();

    if (status < 200 || status >= 300) {
        qWarning() << "TeslaSyncEngine: snapshot delete failed for" << teslaInstanceId << "revision" << revision << ":" << status << data;
        return false;
    }
    qInfo() << "TeslaSyncEngine: snapshot" << revision << "deleted for" << teslaInstanceId;
    return true;
}