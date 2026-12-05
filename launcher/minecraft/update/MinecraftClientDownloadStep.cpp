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

#include "MinecraftClientDownloadStep.h"

#include "minecraft/Logging.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/Component.h"
#include "minecraft/VersionFile.h"
#include "minecraft/Library.h"

#include "Application.h"

MinecraftClientDownloadStep::MinecraftClientDownloadStep(MinecraftInstance* inst)
    : Task()
    , m_inst(inst)
{
}

void MinecraftClientDownloadStep::executeTask()
{
    setStatus(tr("Resolving Minecraft client download URL"));

    auto packProfile = m_inst->getPackProfile();
    QString mcVersion = packProfile->getComponentVersion("net.minecraft");

    if (mcVersion.isEmpty()) {
        emitFailed(tr("No Minecraft version found in pack profile"));
        return;
    }

    m_resolver = std::make_unique<Meta::MinecraftClientResolver>();
    connect(m_resolver.get(), &Meta::MinecraftClientResolver::resolved, this,
            &MinecraftClientDownloadStep::onResolved);
    connect(m_resolver.get(), &Meta::MinecraftClientResolver::failed, this,
            &MinecraftClientDownloadStep::onFailed);

    m_resolver->resolve(mcVersion, APPLICATION->network());
}

bool MinecraftClientDownloadStep::canAbort() const
{
    return true;
}

bool MinecraftClientDownloadStep::abort()
{
    if (m_resolver) {
        // The resolver uses NetJob internally which handles abort
        m_resolver.reset();
    }
    Task::abort();
    return true;
}

void MinecraftClientDownloadStep::onResolved(MojangLibraryDownloadInfo::Ptr info)
{
    m_resolver.reset();

    auto packProfile = m_inst->getPackProfile();
    auto component = packProfile->getComponent("net.minecraft");

    if (!component) {
        emitFailed(tr("Minecraft component not found in pack profile"));
        return;
    }

    auto versionFile = component->getVersionFile();
    if (!versionFile) {
        emitFailed(tr("Minecraft component has no version file"));
        return;
    }

    if (!versionFile->mainJar) {
        emitFailed(tr("Minecraft component has no main JAR"));
        return;
    }

    versionFile->mainJar->setMojangDownloadInfo(info);
    packProfile->invalidateLaunchProfile();

    qCDebug(instanceProfileResolveC) << "Set Mojang client download info on mainJar for"
                                     << versionFile->mainJar->rawName().serialize();

    emitSucceeded();
}

void MinecraftClientDownloadStep::onFailed(const QString& error)
{
    m_resolver.reset();
    emitFailed(tr("Failed to resolve Minecraft client download URL: %1").arg(error));
}
