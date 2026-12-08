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

#include "TeslaConflictResolver.h"
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTextStream>
#include "TeslaAuthManager.h"
#include "TeslaSyncEngine.h"

class TeslaConflictResolver::Private {
   public:
    explicit Private(TeslaConflictResolver* resolver) : q(resolver) {}

    TeslaConflictResolver* q;

    // Simple line-based three-way merge
    MergeResult mergeTextFiles(const QString& base,
                               const QString& local,
                               const QString& remote,
                               QString& result,
                               QList<QPair<int, QString>>& conflicts)
    {
        QStringList baseLines = base.split('\n');
        QStringList localLines = local.split('\n');
        QStringList remoteLines = remote.split('\n');

        // Simple algorithm: find common prefix and suffix
        int prefixLen = 0;
        while (prefixLen < baseLines.size() && prefixLen < localLines.size() && prefixLen < remoteLines.size() &&
               baseLines[prefixLen] == localLines[prefixLen] && baseLines[prefixLen] == remoteLines[prefixLen]) {
            prefixLen++;
        }

        int baseSuffixStart = baseLines.size();
        int localSuffixStart = localLines.size();
        int remoteSuffixStart = remoteLines.size();

        while (baseSuffixStart > prefixLen && localSuffixStart > prefixLen && remoteSuffixStart > prefixLen &&
               baseLines[baseSuffixStart - 1] == localLines[localSuffixStart - 1] &&
               baseLines[baseSuffixStart - 1] == remoteLines[remoteSuffixStart - 1]) {
            baseSuffixStart--;
            localSuffixStart--;
            remoteSuffixStart--;
        }

        // Check if changes are in different regions
        bool localChanged = (localSuffixStart - prefixLen) != (baseSuffixStart - prefixLen) ||
                            !equalRange(baseLines, prefixLen, baseSuffixStart, localLines, prefixLen, localSuffixStart);
        bool remoteChanged = (remoteSuffixStart - prefixLen) != (baseSuffixStart - prefixLen) ||
                             !equalRange(baseLines, prefixLen, baseSuffixStart, remoteLines, prefixLen, remoteSuffixStart);

        if (!localChanged && !remoteChanged) {
            result = base;
            return MergeResult::CleanMerge;
        }

        if (!localChanged) {
            result = remote;
            return MergeResult::CleanMerge;
        }

        if (!remoteChanged) {
            result = local;
            return MergeResult::CleanMerge;
        }

        // Both changed - check if changes are compatible (non-overlapping)
        // For simplicity, we'll mark as conflict if both changed
        // A more sophisticated implementation would do line-by-line diff

        result = local;  // Default to local
        conflicts.append({ prefixLen + 1, QString("Conflict: both local and remote modified this region") });
        return MergeResult::Conflict;
    }

    bool equalRange(const QStringList& a, int aStart, int aEnd, const QStringList& b, int bStart, int bEnd)
    {
        if ((aEnd - aStart) != (bEnd - bStart))
            return false;
        for (int i = 0; i < aEnd - aStart; ++i) {
            if (a[aStart + i] != b[bStart + i])
                return false;
        }
        return true;
    }
};

TeslaConflictResolver::TeslaConflictResolver(QObject* parent) : QObject(parent), d(std::make_unique<Private>(this)) {}

TeslaConflictResolver::~TeslaConflictResolver() = default;

QList<TeslaSync::ConflictInfo> TeslaConflictResolver::detectConflicts(const TeslaSync::Manifest& local,
                                                                      const TeslaSync::Manifest& remote,
                                                                      const TeslaSync::Manifest& baseline)
{
    QList<TeslaSync::ConflictInfo> conflicts;

    // Build maps for quick lookup
    QMap<QString, TeslaSync::FileEntry> localMap;
    QMap<QString, TeslaSync::FileEntry> remoteMap;
    QMap<QString, TeslaSync::FileEntry> baselineMap;

    for (const auto& entry : local.files) {
        localMap[entry.path] = entry;
    }
    for (const auto& entry : remote.files) {
        remoteMap[entry.path] = entry;
    }
    for (const auto& entry : baseline.files) {
        baselineMap[entry.path] = entry;
    }

    // Collect all unique paths
    QSet<QString> allPaths;
    for (const auto& entry : local.files)
        allPaths.insert(entry.path);
    for (const auto& entry : remote.files)
        allPaths.insert(entry.path);
    for (const auto& entry : baseline.files)
        allPaths.insert(entry.path);

    for (const QString& path : allPaths) {
        bool hasLocal = localMap.contains(path);
        bool hasRemote = remoteMap.contains(path);
        bool hasBaseline = baselineMap.contains(path);

        TeslaSync::FileEntry localEntry = hasLocal ? localMap[path] : TeslaSync::FileEntry();
        TeslaSync::FileEntry remoteEntry = hasRemote ? remoteMap[path] : TeslaSync::FileEntry();
        TeslaSync::FileEntry baselineEntry = hasBaseline ? baselineMap[path] : TeslaSync::FileEntry();

        if (!hasLocal && hasRemote) {
            // New file on remote - not a conflict, just download
            continue;
        }
        if (hasLocal && !hasRemote) {
            // File deleted on remote - not a conflict if not in baseline or baseline matches local
            if (!hasBaseline || (hasBaseline && baselineEntry.checksum == localEntry.checksum)) {
                continue;
            }
        }
        if (hasLocal && hasRemote) {
            if (localEntry.checksum != remoteEntry.checksum) {
                // Both have file but different content - potential conflict
                bool baselineMatchesLocal = hasBaseline && baselineEntry.checksum == localEntry.checksum;
                bool baselineMatchesRemote = hasBaseline && baselineEntry.checksum == remoteEntry.checksum;

                if (!baselineMatchesLocal && !baselineMatchesRemote) {
                    // Both diverged from baseline - CONFLICT
                    TeslaSync::ConflictInfo conflict;
                    conflict.filePath = path;
                    conflict.localVersion = localEntry;
                    conflict.remoteVersion = remoteEntry;
                    conflict.baselineVersion = baselineEntry;
                    conflict.localModified = localEntry.modifiedAt;
                    conflict.remoteModified = remoteEntry.modifiedAt;
                    conflict.suggestedResolution = "Manual resolution required";

                    conflicts.append(conflict);
                } else if (baselineMatchesLocal && !baselineMatchesRemote) {
                    // Only remote changed - no conflict, take remote
                } else if (!baselineMatchesLocal && baselineMatchesRemote) {
                    // Only local changed - no conflict, take local
                }
                // If both match baseline but differ from each other (impossible with good checksums)
            }
        }
    }

    return conflicts;
}

bool TeslaConflictResolver::isMergeable(const QString& filePath) const
{
    QFileInfo info(filePath);
    QString suffix = info.suffix().toLower();

    // Text-based file extensions that are safe to merge
    static const QSet<QString> mergeableExtensions = { "txt",        "json", "yaml", "yml",    "toml",  "ini", "cfg",      "conf", "config",
                                                       "properties", "xml",  "html", "css",    "js",    "ts",  "py",       "java", "cpp",
                                                       "h",          "hpp",  "c",    "cc",     "cxx",   "md",  "markdown", "rst",  "tex",
                                                       "sh",         "bat",  "ps1",  "gradle", "maven", "pom", "lock" };

    // Also check for known text files without extension
    static const QSet<QString> mergeableNames = { "dockerfile",   "makefile", "cmake",   "readme", "license", "changelog",
                                                  "contributing", "authors",  "copying", "todo",   "news",    "changes" };

    QString fileName = info.fileName().toLower();

    if (mergeableExtensions.contains(suffix))
        return true;
    if (mergeableNames.contains(fileName))
        return true;

    // Check if file is actually text by reading first few KB
    QFile file(filePath);
    if (file.open(QIODevice::ReadOnly)) {
        QByteArray header = file.read(4096);
        file.close();

        // Check for null bytes (binary indicator)
        if (header.contains('\0'))
            return false;

        // Check if mostly printable ASCII/UTF-8
        int printable = 0;
        for (char c : header) {
            if ((c >= 32 && c <= 126) || c == '\n' || c == '\r' || c == '\t' || (uchar)c >= 128) {
                printable++;
            }
        }
        return (printable * 100 / header.size()) > 95;
    }

    return false;
}

QList<TeslaConflictResolver::ConflictSummary> TeslaConflictResolver::summarizeConflicts(const QList<TeslaSync::ConflictInfo>& conflicts)
{
    QList<ConflictSummary> summaries;

    for (const auto& conflict : conflicts) {
        ConflictSummary summary;
        summary.filePath = conflict.filePath;
        summary.displayName = QFileInfo(conflict.filePath).fileName();
        summary.localSize = conflict.localVersion.size;
        summary.remoteSize = conflict.remoteVersion.size;
        summary.localModified = conflict.localModified;
        summary.remoteModified = conflict.remoteModified;
        summary.localChecksum = conflict.localVersion.checksum.left(16) + "...";
        summary.remoteChecksum = conflict.remoteVersion.checksum.left(16) + "...";
        summary.isBinary = !isMergeable(conflict.filePath);
        summary.canMerge = !summary.isBinary;
        summary.suggestedAction = conflict.suggestedResolution;

        summaries.append(summary);
    }

    return summaries;
}

TeslaConflictResolver::MergeResult TeslaConflictResolver::threeWayMerge(const QString& baseContent,
                                                                        const QString& localContent,
                                                                        const QString& remoteContent,
                                                                        QString& mergedContent,
                                                                        QList<QPair<int, QString>>& conflicts)
{
    return d->mergeTextFiles(baseContent, localContent, remoteContent, mergedContent, conflicts);
}
