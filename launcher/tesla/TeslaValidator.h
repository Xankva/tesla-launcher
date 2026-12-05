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

class MinecraftInstance;

class TeslaValidator : public QObject
{
    Q_OBJECT
public:
    enum class ValidationMode {
        Quick,      // Size + mtime only
        Standard,   // Size + mtime + sample checksums
        Full        // Full SHA-256 of all files
    };
    Q_ENUM(ValidationMode)

    enum RepairMode {
        DownloadMissing,      // Download files missing locally
        ReplaceCorrupted,     // Replace files with checksum mismatch
        RemoveExtra,          // Remove files not in manifest
        FullRepair            // All of the above
    };
    Q_DECLARE_FLAGS(RepairModes, RepairMode)
    Q_FLAGS(RepairModes)

    explicit TeslaValidator(QObject* parent = nullptr);
    virtual ~TeslaValidator() override;

    // Validate local instance against cloud manifest
    TeslaSync::ValidationResult validateInstance(
        const QString& teslaInstanceId,
        MinecraftInstance* localInstance,
        ValidationMode mode = ValidationMode::Standard);

    // Repair instance based on validation result
    bool repairInstance(
        const QString& teslaInstanceId,
        MinecraftInstance* localInstance,
        const TeslaSync::ValidationResult& validation,
        RepairModes modes = RepairMode::FullRepair);

    // Verify a single file against expected checksum
    bool verifyFile(const QString& filePath, const QString& expectedChecksum);

    // Generate checksum for a file
    QString generateChecksum(const QString& filePath);

    // Scan for orphaned files (in instance dir but not in manifest)
    QStringList findOrphanedFiles(MinecraftInstance* instance, const TeslaSync::Manifest& manifest);

    // Scan for missing files (in manifest but not on disk)
    QStringList findMissingFiles(MinecraftInstance* instance, const TeslaSync::Manifest& manifest);

    // Calculate total size of files needing repair
    qint64 calculateRepairSize(const TeslaSync::ValidationResult& validation);

signals:
    void validationStarted(const QString& instanceId, ValidationMode mode);
    void validationProgress(const QString& instanceId, int filesChecked, int totalFiles, const QString& currentFile);
    void validationCompleted(const QString& instanceId, const TeslaSync::ValidationResult& result);
    void repairStarted(const QString& instanceId);
    void repairProgress(const QString& instanceId, int filesRepaired, int totalFiles, const QString& currentFile);
    void repairCompleted(const QString& instanceId, bool success, const QString& errorMessage);

private:
    class Private;
    std::unique_ptr<Private> d;

    // Sample verification for quick/standard modes
    bool verifySample(const QStringList& files, int sampleCount, QList<QString>& mismatched);
};

using TeslaValidatorPtr = std::shared_ptr<TeslaValidator>;

Q_DECLARE_METATYPE(TeslaValidator::ValidationMode)
Q_DECLARE_METATYPE(TeslaValidator::RepairModes)
Q_DECLARE_OPERATORS_FOR_FLAGS(TeslaValidator::RepairModes)