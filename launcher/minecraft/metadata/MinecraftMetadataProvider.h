// SPDX-License-Identifier: GPL-3.0-only
/*
 *  TeslaLauncher - Minecraft Launcher
 *  Copyright (c) 2026 TeslaLauncher Contributors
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

#include <memory>
#include <QObject>
#include <QNetworkAccessManager>
#include <QString>

#include "MetadataProvider.h"
#include <minecraft/MojangVersionFormat.h>
#include <minecraft/VersionFile.h>

class SequentialTask;

namespace Meta {

/// Resolves Minecraft component metadata from Mojang's official version manifest.
///
/// Flow:
/// 1. Fetch https://piston-meta.mojang.com/mc/game/version_manifest_v2.json
/// 2. Find the entry matching @p version
/// 3. Download the version JSON from the manifest-provided URL
/// 4. Parse with MojangVersionFormat::versionFileFromJson()
/// 5. Emit resolved() with the VersionFile
///
/// The Minecraft component must remain the authoritative source of the
/// vanilla Minecraft client JAR. This provider never fabricates metadata.
class MinecraftMetadataProvider : public MetadataProvider {
    Q_OBJECT

   public:
    explicit MinecraftMetadataProvider(QObject* parent = nullptr);
    ~MinecraftMetadataProvider() override = default;

    bool canProvide(const QString& uid) const override;
    Task::Ptr resolve(const QString& uid,
                       const QString& version,
                       Net::Mode mode) override;

   private:
    void downloadManifest(SequentialTask* seqTask);
    void onManifestSucceeded(QByteArray* data, SequentialTask* seqTask);
    void onManifestFailed(const QString& error, SequentialTask* seqTask);
    void downloadVersionJson(const QString& versionUrl, SequentialTask* seqTask);
    void onVersionJsonSucceeded(QByteArray* data, SequentialTask* seqTask);
    void onVersionJsonFailed(const QString& error, SequentialTask* seqTask);

    QNetworkAccessManager* m_network = nullptr;
    QString m_uid;
    QString m_version;
};

}  // namespace Meta
