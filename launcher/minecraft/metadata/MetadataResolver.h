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
#include <QHash>
#include <QString>
#include <QDateTime>

#include "MetadataProvider.h"
#include <minecraft/VersionFile.h>

class Task;

namespace Meta {

/// Resolves component metadata using a prioritized chain:
///
/// 1. Local cache (meta/<uid>/<version>.json) - if valid and not expired
/// 2. Registered metadata providers (Minecraft, Fabric Loader, etc.)
///
/// The resolver handles:
/// - Cache expiration and revalidation (default 24h TTL)
/// - Atomic metadata writes using QSaveFile
/// - JSON schema validation before caching
/// - Detailed error diagnostics
/// - Independent Minecraft and Fabric metadata resolution
class MetadataResolver : public QObject {
    Q_OBJECT

   public:
    explicit MetadataResolver(QObject* parent = nullptr);
    ~MetadataResolver() override = default;

    /// Register a metadata provider.
    void registerProvider(std::shared_ptr<MetadataProvider> provider);

    /// Find a provider that can handle the given component UID.
    std::shared_ptr<MetadataProvider> providerFor(const QString& uid) const;

    /// Set the Minecraft version context (needed by Fabric Loader provider).
    void setMinecraftVersion(const QString& version);
    QString minecraftVersion() const { return m_minecraftVersion; }

    /// Check if a valid cached entry exists for uid/version.
    bool hasValidCache(const QString& uid, const QString& version) const;

    /// Load metadata from cache if available and valid.
    std::shared_ptr<VersionFile> loadFromCache(const QString& uid,
                                                const QString& version) const;

    /// Save resolved metadata to cache with atomic write.
    bool saveToCache(const QString& uid, const QString& version,
                     const std::shared_ptr<VersionFile>& data) const;

   signals:
    /// Emitted when metadata has been successfully resolved (from cache or provider).
    void resolved(const QString& uid, const QString& version, std::shared_ptr<VersionFile> data);

    /// Emitted when resolution fails.
    void failed(const QString& uid, const QString& version, const QString& error);

   private:
    QHash<QString, std::shared_ptr<MetadataProvider>> m_providers;
    QString m_cacheDir;
    QString m_minecraftVersion;
    qint64 m_cacheTtlSeconds = 86400; // 24 hours
};

}  // namespace Meta
