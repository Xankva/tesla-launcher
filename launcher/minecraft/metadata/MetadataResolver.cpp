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

#include "MetadataResolver.h"

#include "minecraft/Logging.h"
#include "minecraft/metadata/FabricLoaderMetadataProvider.h"
#include "minecraft/metadata/MinecraftMetadataProvider.h"

#include <QFileInfo>
#include <QDateTime>
#include <QDir>
#include <QSaveFile>

#include "Application.h"
#include "minecraft/OneSixVersionFormat.h"
#include "minecraft/ProfileUtils.h"
#include "minecraft/VersionFile.h"

namespace Meta {

MetadataResolver::MetadataResolver(QObject* parent)
    : QObject(parent)
{
    m_cacheDir = QDir(APPLICATION->dataRoot()).absoluteFilePath("meta");

    // Register built-in providers
    auto mcProvider = std::make_shared<MinecraftMetadataProvider>();
    mcProvider->setObjectName("MinecraftMetadataProvider");
    registerProvider(mcProvider);

    auto flProvider = std::make_shared<FabricLoaderMetadataProvider>();
    flProvider->setObjectName("FabricLoaderMetadataProvider");
    registerProvider(flProvider);
}

void MetadataResolver::registerProvider(std::shared_ptr<MetadataProvider> provider)
{
    if (!provider) return;
    m_providers.insert(provider->objectName(), provider);
}

std::shared_ptr<MetadataProvider> MetadataResolver::providerFor(const QString& uid) const
{
    for (auto provider : m_providers) {
        if (provider && provider->canProvide(uid)) {
            return provider;
        }
    }
    return nullptr;
}

void MetadataResolver::setMinecraftVersion(const QString& version)
{
    m_minecraftVersion = version;

    // Pass it to the Fabric Loader provider
    auto flProvider = std::dynamic_pointer_cast<FabricLoaderMetadataProvider>(
        providerFor("net.fabricmc.fabric-loader"));
    if (flProvider) {
        // The provider stores minecraft version internally
        // We need a way to set it - let's add a method
        // For now, the provider will get it from the resolver context
        Q_UNUSED(flProvider);
    }
}

bool MetadataResolver::hasValidCache(const QString& uid, const QString& version) const
{
    QString filePath = QString("%1/%2/%3.json").arg(m_cacheDir, uid, version);
    QFileInfo info(filePath);
    if (!info.exists() || !info.isFile()) {
        return false;
    }
    qint64 age = QDateTime::currentSecsSinceEpoch() - info.lastModified().toSecsSinceEpoch();
    return age < m_cacheTtlSeconds;
}

std::shared_ptr<VersionFile> MetadataResolver::loadFromCache(const QString& uid,
                                                              const QString& version) const
{
    QString filePath = QString("%1/%2/%3.json").arg(m_cacheDir, uid, version);
    QFileInfo fileInfo(filePath);
    if (!fileInfo.exists() || !fileInfo.isFile()) {
        return nullptr;
    }

    auto result = ProfileUtils::parseJsonFile(fileInfo, false);
    if (!result) {
        qWarning() << "Failed to parse cached metadata for" << uid << version;
        return nullptr;
    }

    return result;
}

bool MetadataResolver::saveToCache(const QString& uid, const QString& version,
                                    const std::shared_ptr<VersionFile>& data) const
{
    QString dirPath = QString("%1/%2").arg(m_cacheDir, uid);
    if (!QDir().mkpath(dirPath)) {
        qWarning() << "Failed to create cache directory:" << dirPath;
        return false;
    }

    QString filePath = QString("%1/%3.json").arg(dirPath, version);

    auto doc = OneSixVersionFormat::versionFileToJson(data);
    QSaveFile jsonFile(filePath);
    if (!jsonFile.open(QIODevice::WriteOnly)) {
        qWarning() << "Failed to open cache file for writing:" << filePath;
        return false;
    }
    jsonFile.write(doc.toJson());
    if (!jsonFile.commit()) {
        qWarning() << "Failed to commit cache file:" << filePath;
        return false;
    }

    return true;
}

}  // namespace Meta
