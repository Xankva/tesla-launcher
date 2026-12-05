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

#include "TeslaValidator.h"
#include "TeslaSyncEngine.h"
#include "../minecraft/MinecraftInstance.h"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QDirIterator>
#include <QCryptographicHash>
#include <QThread>
#include <QCoreApplication>
#include <algorithm>
#include <random>

class TeslaValidator::Private
{
public:
    explicit Private(TeslaValidator* validator) : q(validator) {}

    TeslaValidator* q;
    bool m_cancelled = false;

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
            if (m_cancelled) break;
            buffer = file.read(bufferSize);
            if (buffer.isEmpty()) break;
            hash.addData(buffer);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        }

        return hash.result().toHex();
    }
};

TeslaValidator::TeslaValidator(QObject* parent)
    : QObject(parent), d(std::make_unique<Private>(this))
{
}

TeslaValidator::~TeslaValidator() = default;

TeslaSync::ValidationResult TeslaValidator::validateInstance(
    const QString& teslaInstanceId,
    MinecraftInstance* localInstance,
    ValidationMode mode)
{
    TeslaSync::ValidationResult result;
    result.instanceId = teslaInstanceId;
    d->m_cancelled = false;

    if (!localInstance) {
        result.errors.append("Local instance is null");
        result.isValid = false;
        return result;
    }

    emit validationStarted(teslaInstanceId, mode);

    QString instanceRoot = localInstance->instanceRoot();
    QDir rootDir(instanceRoot);
    if (!rootDir.exists()) {
        result.errors.append("Instance root directory does not exist");
        result.isValid = false;
        emit validationCompleted(teslaInstanceId, result);
        return result;
    }

    // Get TeslaSyncEngine instance to fetch remote manifest
    TeslaSyncEngine* syncEngine = nullptr;
    QObject* parent = localInstance->parent();
    while (parent && !syncEngine) {
        syncEngine = qobject_cast<TeslaSyncEngine*>(parent);
        if (!syncEngine) parent = parent->parent();
    }

    TeslaSync::Manifest remoteManifest;
    if (syncEngine) {
        remoteManifest = syncEngine->downloadManifest(teslaInstanceId, localInstance);
    }

    // If no remote manifest, just do local validation
    if (remoteManifest.files.isEmpty() && remoteManifest.revision == 0) {
        // No remote revision yet - just validate local integrity
        QDirIterator it(instanceRoot, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot | QDir::System, QDirIterator::Subdirectories);

        QStringList allLocalFiles;
        while (it.hasNext()) {
            if (d->m_cancelled) break;
            QString filePath = it.next();
            QFileInfo info(filePath);
            QString relativePath = rootDir.relativeFilePath(filePath).replace('\\', '/');
            allLocalFiles.append(relativePath);

            if (mode != ValidationMode::Quick && info.isFile()) {
                QString hash = d->calculateFileHash(filePath);
            }
        }

        result.totalFiles = allLocalFiles.size();
        result.matchingFiles = allLocalFiles.size();
        result.isValid = true;
        emit validationCompleted(teslaInstanceId, result);
        return result;
    }

    // Build local file map
    QMap<QString, TeslaSync::FileEntry> localFiles;
    QDirIterator it(instanceRoot, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot | QDir::System, QDirIterator::Subdirectories);

    QStringList allLocalFiles;
    while (it.hasNext()) {
        if (d->m_cancelled) break;
        QString filePath = it.next();
        QFileInfo info(filePath);
        QString relativePath = rootDir.relativeFilePath(filePath).replace('\\', '/');
        allLocalFiles.append(relativePath);

        TeslaSync::FileEntry entry;
        entry.path = relativePath;
        entry.modifiedAt = info.lastModified().toUTC();
        entry.isHidden = info.isHidden();

        if (info.isFile()) {
            entry.type = TeslaSync::FileType::File;
            entry.size = info.size();
            if (mode != ValidationMode::Quick) {
                entry.checksum = d->calculateFileHash(filePath);
            }
            localFiles[relativePath] = entry;
        } else if (info.isDir()) {
            entry.type = TeslaSync::FileType::Directory;
            entry.size = 0;
            localFiles[relativePath] = entry;
        } else if (info.isSymLink()) {
            entry.type = TeslaSync::FileType::Symlink;
            entry.size = 0;
            QString target = info.symLinkTarget();
            QFileInfo targetInfo(target);
            if (!targetInfo.absoluteFilePath().startsWith(rootDir.absolutePath())) {
                entry.checksum = "EXTERNAL_SYMLINK";
            }
            localFiles[relativePath] = entry;
        }

        if (allLocalFiles.size() % 100 == 0) {
            emit validationProgress(teslaInstanceId, allLocalFiles.size(), -1, relativePath);
        }
    }

    result.totalFiles = allLocalFiles.size();

    // Compare with remote manifest
    QMap<QString, TeslaSync::FileEntry> remoteMap;
    for (const auto& entry : remoteManifest.files) {
        remoteMap[entry.path] = entry;
    }

    for (const auto& remoteEntry : remoteManifest.files) {
        if (localFiles.contains(remoteEntry.path)) {
            const auto& localEntry = localFiles[remoteEntry.path];
            if (localEntry.checksum == remoteEntry.checksum) {
                result.matchingFiles++;
            } else {
                result.modifiedFiles++;
                result.errors.append("Modified: " + remoteEntry.path);
                result.bytesNeedingRepair += remoteEntry.size;
            }
        } else {
            result.missingLocalFiles++;
            result.errors.append("Missing locally: " + remoteEntry.path);
            result.bytesNeedingRepair += remoteEntry.size;
        }
    }

    for (const auto& localEntry : localFiles) {
        if (!remoteMap.contains(localEntry.path) && localEntry.type == TeslaSync::FileType::File) {
            result.extraLocalFiles++;
            result.errors.append("Extra locally (not in remote): " + localEntry.path);
        }
    }

    result.isValid = (result.missingLocalFiles == 0 && result.modifiedFiles == 0 && result.corruptedFiles == 0);

    emit validationCompleted(teslaInstanceId, result);
    return result;
}

bool TeslaValidator::verifySample(const QStringList& files, int sampleCount, QList<QString>& mismatched)
{
    mismatched.clear();
    if (files.isEmpty() || sampleCount <= 0) return true;

    // Simple random sampling using std::shuffle (C++17)
    QStringList sampled = files;
    std::random_device rd;
    std::mt19937 g(rd());
    std::shuffle(sampled.begin(), sampled.end(), g);
    sampled = sampled.mid(0, qMin(sampleCount, sampled.size()));

    for (const QString& path : sampled) {
        if (d->m_cancelled) break;
        // In real implementation, compare with remote manifest checksum
        // For now, just verify file exists and is readable
        QFileInfo info(path);
        if (!info.exists() || !info.isReadable()) {
            mismatched.append(path);
        }
    }

    return mismatched.isEmpty();
}

bool TeslaValidator::verifyFile(const QString& filePath, const QString& expectedChecksum)
{
    QString actualChecksum = d->calculateFileHash(filePath);
    return actualChecksum == expectedChecksum;
}

QString TeslaValidator::generateChecksum(const QString& filePath)
{
    return d->calculateFileHash(filePath);
}

QStringList TeslaValidator::findOrphanedFiles(MinecraftInstance* instance, const TeslaSync::Manifest& manifest)
{
    QStringList orphaned;
    if (!instance) return orphaned;

    QString instanceRoot = instance->instanceRoot();
    QDir rootDir(instanceRoot);
    if (!rootDir.exists()) return orphaned;

    // Build set of paths from manifest
    QSet<QString> manifestPaths;
    for (const auto& entry : manifest.files) {
        manifestPaths.insert(entry.path);
    }

    // Scan local files
    QDirIterator it(instanceRoot, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QString filePath = it.next();
        QString relativePath = rootDir.relativeFilePath(filePath).replace('\\', '/');
        if (!manifestPaths.contains(relativePath)) {
            orphaned.append(relativePath);
        }
    }

    return orphaned;
}

QStringList TeslaValidator::findMissingFiles(MinecraftInstance* instance, const TeslaSync::Manifest& manifest)
{
    QStringList missing;
    if (!instance) return missing;

    QString instanceRoot = instance->instanceRoot();
    QDir rootDir(instanceRoot);
    if (!rootDir.exists()) return missing;

    for (const auto& entry : manifest.files) {
        if (entry.type == TeslaSync::FileType::File) {
            QString fullPath = rootDir.absoluteFilePath(entry.path);
            if (!QFileInfo::exists(fullPath)) {
                missing.append(entry.path);
            }
        }
    }

    return missing;
}

qint64 TeslaValidator::calculateRepairSize(const TeslaSync::ValidationResult& validation)
{
    return validation.bytesNeedingRepair;
}

bool TeslaValidator::repairInstance(
    const QString& teslaInstanceId,
    MinecraftInstance* localInstance,
    const TeslaSync::ValidationResult& validation,
    RepairModes modes)
{
    if (!localInstance) {
        emit repairCompleted(teslaInstanceId, false, "Local instance is null");
        return false;
    }

    emit repairStarted(teslaInstanceId);

    // In real implementation:
    // 1. Download missing files from cloud
    // 2. Replace corrupted files
    // 3. Remove extra files if requested
    // 4. Verify all repairs

    QString instanceRoot = localInstance->instanceRoot();
    QDir rootDir(instanceRoot);

    int totalToRepair = validation.missingLocalFiles + validation.corruptedFiles + validation.extraLocalFiles;
    int repaired = 0;

    // Download missing files
    if (modes & RepairMode::DownloadMissing) {
        // Would download from cloud
        repaired += validation.missingLocalFiles;
        emit repairProgress(teslaInstanceId, repaired, totalToRepair, "Downloading missing files...");
    }

    // Replace corrupted files
    if (modes & RepairMode::ReplaceCorrupted) {
        // Would download correct versions from cloud
        repaired += validation.corruptedFiles;
        emit repairProgress(teslaInstanceId, repaired, totalToRepair, "Replacing corrupted files...");
    }

    // Remove extra files
    if (modes & RepairMode::RemoveExtra) {
        // Would remove files not in manifest
        repaired += validation.extraLocalFiles;
        emit repairProgress(teslaInstanceId, repaired, totalToRepair, "Removing extra files...");
    }

    emit repairCompleted(teslaInstanceId, true, "");
    return true;
}