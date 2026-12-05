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
#include <QString>

#include <minecraft/MinecraftClientResolver.h>
#include <minecraft/PackProfile.h>

class MinecraftInstance;

/// A launch/update step that resolves the official Mojang Minecraft client
/// download URL before LibrariesTask runs.
///
/// The Minecraft client JAR is not a Maven artifact on libraries.minecraft.net.
/// It is only available via the URL provided in the official Mojang version
/// metadata (downloads.client.url from the version JSON fetched through
/// piston-meta.mojang.com).
///
/// This step resolves that URL and installs it on the Minecraft component's
/// mainJar Library, so that LibrariesTask can download it using the existing
/// download infrastructure (with checksum verification, caching, retries, etc.).
class MinecraftClientDownloadStep : public Task {
    Q_OBJECT

   public:
    explicit MinecraftClientDownloadStep(MinecraftInstance* inst);
    ~MinecraftClientDownloadStep() override = default;

    void executeTask() override;

    bool canAbort() const override;

   public slots:
    bool abort() override;

   private slots:
    void onResolved(MojangLibraryDownloadInfo::Ptr info);
    void onFailed(const QString& error);

   private:
    MinecraftInstance* m_inst;
    std::unique_ptr<Meta::MinecraftClientResolver> m_resolver;
};
