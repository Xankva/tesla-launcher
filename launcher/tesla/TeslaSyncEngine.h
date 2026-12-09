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

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QHash>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <functional>
#include <memory>

#include "LocalSyncDatabase.h"

class TeslaAuthManager;
class MinecraftInstance;
class QNetworkAccessManager;
namespace TeslaSync {
class LocalSyncDatabase;

//! Everything a network call needs. When work runs on a worker thread, the
//! context carries a QNetworkAccessManager that *lives in that thread*
//! (QNetworkAccessManager must be used from its own thread) plus the captured
//! credentials, so the worker never touches main-thread objects.
struct RequestContext {
    QNetworkAccessManager* nam = nullptr;
    QString accessToken;
    QString baseUrl;
};
}  // namespace TeslaSync

namespace TeslaSync {

// Calculate SHA-256 hash of a file
QString calculateFileHash(const QString& filePath);

enum class SyncOperation { Upload, Download, Delete, Validate };

enum class SyncStatus { Pending, Running, Paused, Completed, Failed, Cancelled };

enum class FileType { File, Directory, Symlink };

enum class ConflictResolution { KeepLocal, KeepRemote, KeepBoth, ManualMerge };

struct FileEntry {
    QString path;
    FileType type = FileType::File;
    qint64 size = 0;
    QDateTime modifiedAt;
    QString checksum;     // SHA-256 hex
    QString permissions;  // Normalized mode bits
    bool isHidden = false;
};

struct Manifest {
    QString instanceId;
    int revision = 0;
    int baselineRevision = 0;
    QDateTime createdAt;
    QList<FileEntry> files;
    QMap<QString, QString> directoryChecksums;  // For empty directory tracking
    // Files that could not be read/hashed during scan. These must NOT be
    // committed as deletions.
    QStringList unreadableFiles;
};

struct ManifestDownloadResult {
    enum class Status { Ok, NotFound, Error };
    Status status = Status::Error;
    Manifest manifest;
    int httpStatus = 0;
    QString error;

    bool ok() const { return status == Status::Ok; }
    bool notFound() const { return status == Status::NotFound; }
    bool networkError() const { return status == Status::Error; }
};

/**
 * Return true only when a manifest GET 404 means the cloud instance itself
 * does not exist. A missing revision or stored manifest blob is a sync error,
 * not an empty/new instance.
 */
bool isUnregisteredCloudInstance404(int httpStatus, const QByteArray& responseBody, int requestedRevision);

struct SyncPlan {
    QString instanceId;
    int baselineRevision = 0;
    int targetRevision = 0;
    QList<FileEntry> toUpload;
    QList<FileEntry> toDownload;
    QList<QString> toDeleteLocal;
    QList<QString> toDeleteRemote;
    QList<QString> conflicts;
    //! Detected renames: {fromPath (old), toPath (new)}. Local renames cost
    //! no transfer (content blob already in cloud); remote renames are
    //! applied as local file moves instead of download+delete.
    QList<QPair<QString, QString>> renames;
    qint64 totalBytesUp = 0;
    qint64 totalBytesDown = 0;
};

//! Remove automatic transfers for paths with unresolved persisted conflicts.
void protectOpenConflictPaths(SyncPlan& plan, const QList<ConflictRecord>& openConflicts);

//! SHA-256 of a file, reusing knownEntry.checksum when size and modification
//! time are unchanged (avoids re-reading unchanged modpack files on every sync).
QString calculateFileHashCached(const QString& filePath, const FileEntry& knownEntry);

struct SyncProgress {
    QString syncId;
    SyncStatus status = SyncStatus::Pending;
    int filesTotal = 0;
    int filesCompleted = 0;
    qint64 bytesTotal = 0;
    qint64 bytesCompleted = 0;
    qint64 uploadSpeed = 0;    // bytes/sec
    qint64 downloadSpeed = 0;  // bytes/sec
    QString currentFile;
    QString errorMessage;
    QDateTime startedAt;
    QDateTime estimatedCompletion;
};

struct ConflictInfo {
    QString filePath;
    FileEntry localVersion;
    FileEntry remoteVersion;
    FileEntry baselineVersion;  // Empty if no baseline
    QDateTime localModified;
    QDateTime remoteModified;
    QString suggestedResolution;
};

struct ValidationResult {
    QString instanceId;
    int totalFiles = 0;
    int matchingFiles = 0;
    int modifiedFiles = 0;
    int missingLocalFiles = 0;
    int extraLocalFiles = 0;
    int corruptedFiles = 0;
    int missingRemoteFiles = 0;
    int conflictFiles = 0;
    qint64 bytesNeedingRepair = 0;
    QList<QString> errors;
    bool isValid = false;
};

//! Resolve a local instance's cloud identity: explicit override, durable
//! LocalSyncDatabase mapping, then the legacy local id (persisted as an
//! identity mapping so a later folder rename no longer changes the identity).
QString resolveCloudInstanceId(const QString& explicitId, const QString& localInstanceId, LocalSyncDatabase* db);

//! One immutable cloud snapshot as listed by the backend.
struct SnapshotInfo {
    int revision = 0;
    QString snapshotId;
    int parentRevision = 0;
    int generation = 0;
    int fileCount = 0;
    qint64 totalBytes = 0;
    QDateTime createdAt;
    QString description;
};

}  // namespace TeslaSync

class TeslaSyncEngine : public QObject {
    Q_OBJECT
   public:
    explicit TeslaSyncEngine(TeslaAuthManager* authManager, QObject* parent = nullptr);
    virtual ~TeslaSyncEngine() override;

    // Initialize the sync engine
    void initialize();

    //! Attach the durable local sync database (optional but recommended).
    void setLocalDatabase(TeslaSync::LocalSyncDatabase* db) { m_localDb = db; }

    //! Full push+pull cycle for one instance: pull remote manifest, plan
    //! against the local baseline, apply safe changes, upload local changes
    //! and commit a new snapshot. The heavy work runs on a worker thread;
    //! this returns true when the job was queued. Completion (and the real
    //! result) arrives through instanceSyncCompleted().
    bool syncInstanceIncremental(MinecraftInstance* instance, const QString& reason = QString());

    //! Synchronous variant for callers that must have the result immediately
    //! (tests, launch gate). Runs on the calling thread with the shared
    //! network manager.
    bool syncInstanceIncrementalBlocking(MinecraftInstance* instance, const QString& reason = QString());

    // Parse a manifest JSON object (used by download and tests).
    static TeslaSync::Manifest parseManifestObject(const QJsonObject& obj);

    // Generate manifest for a local instance
    TeslaSync::Manifest generateManifest(MinecraftInstance* instance);

    // Upload manifest to cloud
    bool uploadManifest(const TeslaSync::Manifest& manifest, MinecraftInstance* instance);

    // Download manifest from cloud
    TeslaSync::Manifest downloadManifest(const QString& teslaInstanceId, MinecraftInstance* instance);

    // Compare local and remote manifests to create sync plan
    TeslaSync::SyncPlan createSyncPlan(const TeslaSync::Manifest& local, const TeslaSync::Manifest& remote, int baselineRevision);

    // Execute synchronization
    QString startSync(const QString& teslaInstanceId, const TeslaSync::SyncPlan& plan, MinecraftInstance* instance);

    // Validate instance integrity
    TeslaSync::ValidationResult validateInstance(const QString& teslaInstanceId, MinecraftInstance* instance);

    // Repair instance from cloud
    bool repairInstance(const QString& teslaInstanceId, MinecraftInstance* instance, const TeslaSync::ValidationResult& validation);

    // Pause/resume/cancel sync
    bool pauseSync(const QString& syncId);
    bool resumeSync(const QString& syncId);
    bool cancelSync(const QString& syncId);

    // Get sync progress
    TeslaSync::SyncProgress getProgress(const QString& syncId) const;

    // Validate instance integrity
    TeslaSync::ValidationResult validateInstance(const QString& teslaInstanceId);

    // Repair instance from cloud
    bool repairInstance(const QString& teslaInstanceId, const TeslaSync::ValidationResult& validation);

    // Conflict detection
    QList<TeslaSync::ConflictInfo> detectConflicts(const TeslaSync::Manifest& local,
                                                   const TeslaSync::Manifest& remote,
                                                   int baselineRevision);

    // Test helper: populate baseline manifest cache
    void setBaselineManifestForTest(const QString& instanceId, int baselineRevision, const TeslaSync::Manifest& manifest);

    //! Apply a user-chosen resolution to a persisted conflict and queue the
    //! follow-up sync that publishes it. Returns false when there is no open
    //! conflict for the path (never claims success without doing the work).
    bool resolveConflict(MinecraftInstance* instance, const QString& filePath, TeslaSync::ConflictResolution resolution);

    //! Persisted unresolved conflicts for a cloud instance (survive restarts).
    QList<TeslaSync::ConflictRecord> openConflicts(const QString& teslaInstanceId) const;

    // List available snapshots
    QList<TeslaSync::SnapshotInfo> listSnapshots(const QString& teslaInstanceId);

    // Restore snapshot
    bool restoreSnapshot(MinecraftInstance* instance, int revision);

    //! Soft-delete the cloud copy of an instance (recoverable server-side).
    //! Called when the local instance is deleted so other devices do not
    //! re-download it.
    bool deleteCloudInstance(const QString& teslaInstanceId);

    // Delete snapshot. With force=false a revision that has children is
    // refused; force re-parents them (snapshots are complete, not deltas).
    bool deleteSnapshot(const QString& teslaInstanceId, int revision, bool force = false);

    // Per-instance cloud status (used by the instance list UI)
    void refreshInstanceSyncStates();
    //! Stable cloud identity of a local instance.
    //!
    //! Resolution order: an explicit `teslaInstanceId` instance property,
    //! then the durable LocalSyncDatabase mapping (survives folder renames),
    //! then the local id as a legacy fallback (which is persisted so the
    //! identity stops depending on the folder name from now on).
    QString cloudInstanceIdFor(MinecraftInstance* instance) const;
    bool isInstanceSynced(const QString& teslaInstanceId) const;
    //! Whether an incremental sync is currently running for this instance.
    bool isInstanceSyncInFlight(const QString& teslaInstanceId) const;
    //! Whether any cloud transfer (full or incremental) is currently active.
    bool isSyncing() const;
    QDateTime instanceLastSyncedAt(const QString& teslaInstanceId) const;
    //! Whether the backend knows about this instance at all.
    bool hasCloudInstance(const QString& teslaInstanceId) const;
    //! Latest cloud revision, or 0 when the instance is unknown.
    int instanceCloudRevision(const QString& teslaInstanceId) const;
    //! Total bytes stored in the cloud for this instance.
    qint64 instanceCloudStorageBytes(const QString& teslaInstanceId) const;

    //! Cloud sync is only available for accounts created via Microsoft login.
    bool canSync() const;

    struct CloudInstanceInfo {
        QString teslaInstanceId;
        QString name;
        int revision = 0;
        qint64 storageBytes = 0;
        QDateTime lastSyncedAt;
        bool synced = false;
    };
    QList<CloudInstanceInfo> cloudInstances() const;

   signals:
    void syncStarted(const QString& syncId, const QString& instanceId);
    //! One queued incremental sync finished (result of syncInstanceIncremental).
    void instanceSyncCompleted(const QString& localInstanceId, const QString& cloudInstanceId, bool success, const QString& error);
    //! A worker hit an authentication failure; the UI thread should refresh the token.
    void tokenRefreshNeeded();
    void syncProgress(const QString& syncId, const TeslaSync::SyncProgress& progress);
    void syncCompleted(const QString& syncId, bool success, const QString& errorMessage);
    void syncPaused(const QString& syncId);
    void syncResumed(const QString& syncId);
    void syncCancelled(const QString& syncId);
    void conflictDetected(const QString& syncId, const QList<TeslaSync::ConflictInfo>& conflicts);
    void validationCompleted(const QString& instanceId, const TeslaSync::ValidationResult& result);
    void repairCompleted(const QString& instanceId, bool success);
    void instanceSyncStateChanged(const QString& instanceId, bool synced, const QDateTime& lastSyncedAt);
    void instanceSyncStatesRefreshed();
    //! Emitted when a cloud instance this client knew about is no longer
    //! present in the server's instance list (remote deletion). The receiver
    //! should remove the local copy only after moving it to a backup.
    void cloudInstanceDeletedRemotely(const QString& cloudInstanceId);

   private:
    void executeSync(const QString& syncId, const QString& teslaInstanceId, const TeslaSync::SyncPlan& plan, MinecraftInstance* instance);

    // Context-based implementations. The public methods build a context from
    // the shared (main-thread) network manager; worker threads build one with
    // their own manager. All of them only touch their arguments and the
    // mutex-protected Private state — never instance objects.
    //! Download a manifest. Never silently maps network/parse failures to an
    //! empty manifest: callers must abort on Error.
    TeslaSync::ManifestDownloadResult downloadManifestWithResult(const TeslaSync::RequestContext& ctx,
                                                                 const QString& teslaInstanceId,
                                                                 const QString& instanceRoot,
                                                                 int revision = 0);
    TeslaSync::Manifest downloadManifestWith(const TeslaSync::RequestContext& ctx,
                                             const QString& teslaInstanceId,
                                             const QString& instanceRoot,
                                             int revision = 0);
    //! Backend UUID of a cloud instance addressed by its stable Tesla ID.
    QString resolveCloudInstanceUuid(const TeslaSync::RequestContext& ctx, const QString& teslaInstanceId);
    bool uploadManifestWith(const TeslaSync::RequestContext& ctx,
                            const TeslaSync::Manifest& manifest,
                            const QString& instanceRoot,
                            const QString& localInstanceId);
    void executeSyncWith(const TeslaSync::RequestContext& ctx,
                         const QString& syncId,
                         const QString& teslaInstanceId,
                         const QString& instanceRoot,
                         const TeslaSync::SyncPlan& plan);
    bool runIncrementalSyncWith(const TeslaSync::RequestContext& ctx,
                                const QString& cloudInstanceId,
                                const QString& localInstanceId,
                                const QString& instanceRoot,
                                const QString& reason);
    //! Transfer one file; safe to run on parallel worker threads (each passes
    //! its own context with a thread-local network manager).
    bool downloadOneFile(const TeslaSync::RequestContext& ctx,
                         const TeslaSync::FileEntry& entry,
                         const QDir& rootDir,
                         const QString& syncId,
                         QString& errorOut);
    bool uploadOneFile(const TeslaSync::RequestContext& ctx, const TeslaSync::FileEntry& entry, const QDir& rootDir, const QString& syncId);
    //! Pure filesystem scan (no instance object access; worker-safe).
    //! `known` optionally maps relative paths to previously scanned entries:
    //! unchanged files (same size and mtime) reuse their checksum.
    TeslaSync::Manifest generateManifestFromRoot(const QString& instanceRoot,
                                                 const QString& cloudInstanceId,
                                                 const QHash<QString, TeslaSync::FileEntry>* known = nullptr);
    //! Resumable multipart upload of one large file; returns true when the
    //! backend verified and registered the blob.
    bool uploadBlobMultipart(const TeslaSync::RequestContext& ctx, const QString& filePath, const TeslaSync::FileEntry& entry);

    TeslaAuthManager* m_authManager = nullptr;
    TeslaSync::LocalSyncDatabase* m_localDb = nullptr;
    class Private;
    std::unique_ptr<Private> d;
};

using TeslaSyncEnginePtr = std::shared_ptr<TeslaSyncEngine>;

Q_DECLARE_METATYPE(TeslaSync::SyncOperation)
Q_DECLARE_METATYPE(TeslaSync::SyncStatus)
Q_DECLARE_METATYPE(TeslaSync::FileType)
Q_DECLARE_METATYPE(TeslaSync::ConflictResolution)
Q_DECLARE_METATYPE(TeslaSync::FileEntry)
Q_DECLARE_METATYPE(TeslaSync::Manifest)
Q_DECLARE_METATYPE(TeslaSync::SyncPlan)
Q_DECLARE_METATYPE(TeslaSync::SyncProgress)
Q_DECLARE_METATYPE(TeslaSync::ConflictInfo)
Q_DECLARE_METATYPE(TeslaSync::ValidationResult)