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

#include "net/NetJob.h"
#include <minecraft/MojangDownloadInfo.h>
#include <minecraft/VersionFile.h>
#include <net/Mode.h>
#include <tasks/Task.h>

class NetJob;

namespace Meta {

/// Abstract base class for component metadata providers.
///
/// Providers resolve component metadata from official upstream sources
/// (e.g., Mojang's version manifest, Fabric Meta API) when the default
/// PrismLauncher metadata server is unavailable or returns 404.
class MetadataProvider : public QObject {
    Q_OBJECT

   public:
    explicit MetadataProvider(QObject* parent = nullptr);
    ~MetadataProvider() override = default;

    /// Returns true if this provider can resolve metadata for the given component UID.
    virtual bool canProvide(const QString& uid) const = 0;

    /// Resolve metadata for @p uid at @p version.
    /// Returns a Task that performs the resolution asynchronously.
    virtual Task::Ptr resolve(const QString& uid,
                               const QString& version,
                               Net::Mode mode) = 0;

   signals:
    /// Emitted when metadata has been successfully resolved.
    void resolved(const QString& uid, const QString& version, std::shared_ptr<VersionFile> data);

    /// Emitted when resolution fails.
    void failed(const QString& uid, const QString& version, const QString& error);
};

}  // namespace Meta
