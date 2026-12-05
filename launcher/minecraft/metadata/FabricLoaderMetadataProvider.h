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

class SequentialTask;

namespace Meta {

/// Resolves Fabric Loader component metadata from the official Fabric Meta API.
///
/// Flow:
/// 1. Fetch https://meta.fabricmc.net/v2/versions/loader/{minecraft_version}
/// 2. Find the entry matching @p version (the loader version)
/// 3. Download the loader profile JSON from meta.fabricmc.net
/// 4. Convert to VersionFile with libraries, mainClass, dependencies
/// 5. Emit resolved() with the VersionFile
///
/// Fabric Loader metadata never overwrites the Minecraft main JAR.
/// It only provides the loader itself and its dependencies.
class FabricLoaderMetadataProvider : public MetadataProvider {
    Q_OBJECT

   public:
    explicit FabricLoaderMetadataProvider(QObject* parent = nullptr);
    ~FabricLoaderMetadataProvider() override = default;

    bool canProvide(const QString& uid) const override;
    Task::Ptr resolve(const QString& uid,
                       const QString& version,
                       Net::Mode mode) override;

    /// Set the Minecraft version context required for Fabric Loader resolution.
    void setMinecraftVersion(const QString& version);
    QString minecraftVersion() const { return m_minecraftVersion; }

   private:
    void downloadLoaderList(const QString& mcVersion, SequentialTask* seqTask);
    void onLoaderListSucceeded(QByteArray* data, SequentialTask* seqTask);
    void onLoaderListFailed(const QString& error, SequentialTask* seqTask);
    void downloadLoaderProfile(const QString& mcVersion, const QString& loaderVersion, SequentialTask* seqTask);
    void onLoaderProfileSucceeded(QByteArray* data, SequentialTask* seqTask);
    void onLoaderProfileFailed(const QString& error, SequentialTask* seqTask);

    QNetworkAccessManager* m_network = nullptr;
    QString m_uid;
    QString m_loaderVersion;
    QString m_minecraftVersion;
};

}  // namespace Meta
