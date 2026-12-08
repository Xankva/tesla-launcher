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

#include <QDateTime>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <memory>
#include "TeslaSyncEngine.h"

class TeslaConflictResolver : public QObject {
    Q_OBJECT
   public:
    enum class ResolutionStrategy { KeepLocal, KeepRemote, KeepBoth, ManualMerge, DownloadAsSeparate };
    Q_ENUM(ResolutionStrategy)

    explicit TeslaConflictResolver(QObject* parent = nullptr);
    virtual ~TeslaConflictResolver() override;

    // Detect conflicts between local and remote manifests using baseline
    QList<TeslaSync::ConflictInfo> detectConflicts(const TeslaSync::Manifest& local,
                                                   const TeslaSync::Manifest& remote,
                                                   const TeslaSync::Manifest& baseline);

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

    QList<ConflictSummary> summarizeConflicts(const QList<TeslaSync::ConflictInfo>& conflicts);

   signals:

   public:
    // Three-way merge implementation
    enum class MergeResult { CleanMerge, Conflict, Error };

    MergeResult threeWayMerge(const QString& baseContent,
                              const QString& localContent,
                              const QString& remoteContent,
                              QString& mergedContent,
                              QList<QPair<int, QString>>& conflicts);  // line number, conflict marker

   private:
    class Private;
    std::unique_ptr<Private> d;
};

using TeslaConflictResolverPtr = std::shared_ptr<TeslaConflictResolver>;

Q_DECLARE_METATYPE(TeslaConflictResolver::ResolutionStrategy)
Q_DECLARE_METATYPE(TeslaConflictResolver::ConflictSummary)
Q_DECLARE_METATYPE(TeslaConflictResolver::MergeResult)