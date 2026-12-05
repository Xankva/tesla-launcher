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
#include "TeslaSyncEngine.h"

class TeslaConflictResolver : public QObject
{
    Q_OBJECT
public:
    enum class ResolutionStrategy {
        KeepLocal,
        KeepRemote,
        KeepBoth,
        ManualMerge,
        DownloadAsSeparate
    };
    Q_ENUM(ResolutionStrategy)

    explicit TeslaConflictResolver(QObject* parent = nullptr);
    virtual ~TeslaConflictResolver() override;

    // Detect conflicts between local and remote manifests using baseline
    QList<TeslaSync::ConflictInfo> detectConflicts(
        const TeslaSync::Manifest& local,
        const TeslaSync::Manifest& remote,
        const TeslaSync::Manifest& baseline);

    // Apply a resolution to a specific conflict
    bool applyResolution(
        const QString& teslaInstanceId,
        const QString& filePath,
        ResolutionStrategy strategy,
        const TeslaSync::ConflictInfo& conflict);

    // Create a merged file from local and remote (for text files)
    bool createMergedFile(
        const QString& localPath,
        const QString& remotePath,
        const QString& outputPath,
        QString& errorMessage);

    // Check if a file is mergeable (text-based)
    bool isMergeable(const QString& filePath) const;

    // Get conflict summary for UI display
    struct ConflictSummary {
        QString filePath;
        QString displayName;
        qint64 localSize;
        qint64 remoteSize;
        QDateTime localModified;
        QDateTime remoteModified;
        QString localChecksum;
        QString remoteChecksum;
        bool isBinary;
        bool canMerge;
        QString suggestedAction;
    };

    QList<ConflictSummary> summarizeConflicts(
        const QList<TeslaSync::ConflictInfo>& conflicts);

    // Snapshot management
    struct SnapshotInfo {
        int revision;
        QDateTime createdAt;
        QString description;
        int fileCount;
        qint64 totalBytes;
        QString createdByDevice;
        bool isCurrent;
    };

    // Restore a snapshot to a local directory
    bool restoreSnapshot(
        const QString& teslaInstanceId,
        int revision,
        const QString& targetDirectory,
        QString& errorMessage);

    // List available snapshots
    QList<SnapshotInfo> listSnapshots(const QString& teslaInstanceId);

    // Delete a snapshot (with retention policy check)
    bool deleteSnapshot(const QString& teslaInstanceId, int revision);

    // Retention policy
    struct RetentionPolicy {
        int maxSnapshots = 50;
        int maxAgeDays = 90;
        int maxTotalSizeGB = 10;
        bool keepFirstSnapshot = true;
        bool keepLastSnapshot = true;
    };

    void setRetentionPolicy(const RetentionPolicy& policy);
    RetentionPolicy retentionPolicy() const;

    // Cleanup old snapshots based on retention policy
    int cleanupSnapshots(const QString& teslaInstanceId);

signals:
    void conflictResolved(const QString& filePath, ResolutionStrategy strategy);
    void snapshotRestored(int revision, bool success);
    void snapshotDeleted(int revision);
    void cleanupCompleted(int removedCount);

public:
    // Three-way merge implementation
    enum class MergeResult {
        CleanMerge,
        Conflict,
        Error
    };

    MergeResult threeWayMerge(
        const QString& baseContent,
        const QString& localContent,
        const QString& remoteContent,
        QString& mergedContent,
        QList<QPair<int, QString>>& conflicts); // line number, conflict marker

private:
    class Private;
    std::unique_ptr<Private> d;
};

using TeslaConflictResolverPtr = std::shared_ptr<TeslaConflictResolver>;

Q_DECLARE_METATYPE(TeslaConflictResolver::ResolutionStrategy)
Q_DECLARE_METATYPE(TeslaConflictResolver::ConflictSummary)
Q_DECLARE_METATYPE(TeslaConflictResolver::SnapshotInfo)
Q_DECLARE_METATYPE(TeslaConflictResolver::RetentionPolicy)
Q_DECLARE_METATYPE(TeslaConflictResolver::MergeResult)