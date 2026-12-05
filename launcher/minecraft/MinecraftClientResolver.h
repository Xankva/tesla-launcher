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

#include <QObject>
#include <QNetworkAccessManager>
#include <memory>
#include <QString>

#include <minecraft/MojangDownloadInfo.h>

class NetJob;

namespace Meta {

/// Resolves the official Mojang Minecraft client download URL for a given version.
///
/// The resolver follows the official Mojang metadata flow:
/// 1. Fetch https://piston-meta.mojang.com/mc/game/version_manifest_v2.json
/// 2. Find the entry matching the requested version ID
/// 3. Download the version JSON from the manifest-provided URL
/// 4. Extract downloads.client.url, sha1, and size
///
/// The Minecraft client JAR is NOT a Maven artifact on libraries.minecraft.net.
/// It is only available via the URL provided in the official version metadata.
class MinecraftClientResolver : public QObject {
    Q_OBJECT

   public:
    explicit MinecraftClientResolver(QObject* parent = nullptr);
    ~MinecraftClientResolver() override = default;

    /// Start resolving the client download URL for @p mcVersion.
    /// Emits resolved() on success or failed() on error.
    void resolve(const QString& mcVersion, QNetworkAccessManager* network);

   signals:
    /// Emitted when the client download info has been resolved.
    void resolved(MojangLibraryDownloadInfo::Ptr info);

    /// Emitted when resolution fails.
    void failed(QString error);

   private:
    QNetworkAccessManager* m_network = nullptr;
    QString m_mcVersion;
    std::shared_ptr<NetJob> m_currentJob;

    void downloadManifest();
    void onManifestSucceeded(QByteArray* data);
    void onManifestFailed(const QString& error);
    void downloadVersionJson(const QString& versionUrl);
    void onVersionJsonSucceeded(QByteArray* data);
    void onVersionJsonFailed(const QString& error);
};

}  // namespace Meta
