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

#include "FabricLoaderMetadataProvider.h"

#include "minecraft/Logging.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDebug>

#include "net/ApiRequest.h"
#include "net/NetJob.h"
#include "net/Request.h"
#include "tasks/SequentialTask.h"

#include "Application.h"
#include "minecraft/Library.h"
#include "minecraft/GradleSpecifier.h"
#include "minecraft/VersionFile.h"

namespace Meta {

FabricLoaderMetadataProvider::FabricLoaderMetadataProvider(QObject* parent)
    : MetadataProvider(parent)
{
}

bool FabricLoaderMetadataProvider::canProvide(const QString& uid) const
{
    return uid == "net.fabricmc.fabric-loader";
}

Task::Ptr FabricLoaderMetadataProvider::resolve(const QString& uid,
                                                 const QString& loaderVersion,
                                                 Net::Mode mode)
{
    Q_UNUSED(mode)
    m_network = APPLICATION->network();
    m_uid = uid;
    m_loaderVersion = loaderVersion;

    if (m_minecraftVersion.isEmpty()) {
        auto seqTask = makeShared<SequentialTask>(tr("FabricLoaderMetadataProvider %1:%2").arg(uid, m_loaderVersion));
        emit failed(uid, loaderVersion,
                    "No Minecraft version context for Fabric Loader resolution");
        return seqTask;
    }

    auto seqTask = makeShared<SequentialTask>(tr("FabricLoaderMetadataProvider %1:%2").arg(uid, m_loaderVersion));

    downloadLoaderList(m_minecraftVersion, seqTask.get());
    return seqTask;
}

void FabricLoaderMetadataProvider::setMinecraftVersion(const QString& version)
{
    m_minecraftVersion = version;
}

void FabricLoaderMetadataProvider::downloadLoaderList(const QString& mcVersion, SequentialTask* seqTask)
{
    QUrl url(QString("https://meta.fabricmc.net/v2/versions/loader/%1").arg(mcVersion));
    auto [req, data] = Net::ApiRequest::makeByteArray(url);

    auto job = makeShared<NetJob>("FabricLoaderMetadataProvider loader list", m_network);
    job->addNetAction(req);

    connect(req.get(), &Net::Request::succeeded, this, [this, data, seqTask]() {
        onLoaderListSucceeded(data, seqTask);
    });
    connect(req.get(), &Net::Request::failed, this, [this, seqTask](const QString& error) {
        onLoaderListFailed(error, seqTask);
    });

    seqTask->addTask(job);
}

void FabricLoaderMetadataProvider::onLoaderListSucceeded(QByteArray* data, SequentialTask* seqTask)
{
    auto doc = QJsonDocument::fromJson(*data);
    if (doc.isNull() || !doc.isArray()) {
        emit failed(m_uid, m_loaderVersion, "Invalid Fabric loader list JSON");
        return;
    }

    QJsonArray loaders = doc.array();
    bool found = false;

    for (const auto& entry : loaders) {
        if (!entry.isObject()) continue;
        QJsonObject obj = entry.toObject();
        QJsonObject loader = obj["loader"].toObject();
        QString version = loader["version"].toString();

        if (version == m_loaderVersion) {
            found = true;
            break;
        }
    }

    if (!found) {
        emit failed(m_uid, m_loaderVersion,
                    QString("Fabric Loader version %1 not found for Minecraft %2")
                        .arg(m_loaderVersion, m_minecraftVersion));
        return;
    }

    downloadLoaderProfile(m_minecraftVersion, m_loaderVersion, seqTask);
}

void FabricLoaderMetadataProvider::onLoaderListFailed(const QString& error, SequentialTask* seqTask)
{
    Q_UNUSED(seqTask)
    emit failed(m_uid, m_loaderVersion,
                QString("Failed to download Fabric loader list: %1").arg(error));
}

void FabricLoaderMetadataProvider::downloadLoaderProfile(const QString& mcVersion,
                                                          const QString& loaderVersion,
                                                          SequentialTask* seqTask)
{
    QUrl url(QString("https://meta.fabricmc.net/v2/versions/loader/%1/%2/profile/json")
                 .arg(mcVersion, loaderVersion));
    auto [req, data] = Net::ApiRequest::makeByteArray(url);

    auto job = makeShared<NetJob>("FabricLoaderMetadataProvider loader profile", m_network);
    job->addNetAction(req);

    connect(req.get(), &Net::Request::succeeded, this, [this, data, seqTask]() {
        onLoaderProfileSucceeded(data, seqTask);
    });
    connect(req.get(), &Net::Request::failed, this, [this, seqTask](const QString& error) {
        onLoaderProfileFailed(error, seqTask);
    });

    seqTask->addTask(job);
}

void FabricLoaderMetadataProvider::onLoaderProfileSucceeded(QByteArray* data, SequentialTask* seqTask)
{
    Q_UNUSED(seqTask)

    auto doc = QJsonDocument::fromJson(*data);
    if (doc.isNull() || !doc.isObject()) {
        emit failed(m_uid, m_loaderVersion, "Invalid Fabric loader profile JSON");
        return;
    }

    QJsonObject root = doc.object();

    if (root["id"].toString().isEmpty()) {
        emit failed(m_uid, m_loaderVersion, "Loader profile missing 'id'");
        return;
    }
    if (root["mainClass"].toString().isEmpty()) {
        emit failed(m_uid, m_loaderVersion, "Loader profile missing 'mainClass'");
        return;
    }

    auto vfile = std::make_shared<VersionFile>();
    vfile->uid = m_uid;
    vfile->version = m_loaderVersion;
    vfile->name = "Fabric Loader";
    vfile->minecraftVersion = m_minecraftVersion;
    vfile->mainClass = root["mainClass"].toString();
    vfile->type = root["type"].toString();
    if (root["type"].toString() == "release") {
        vfile->type = "release";
    }

    if (root.contains("releaseTime")) {
        vfile->releaseTime = QDateTime::fromString(root["releaseTime"].toString(), Qt::ISODate);
    }
    if (root.contains("time")) {
        vfile->updateTime = QDateTime::fromString(root["time"].toString(), Qt::ISODate);
    }

    if (root.contains("libraries") && root["libraries"].isArray()) {
        QJsonArray libs = root["libraries"].toArray();
        for (const auto& libVal : libs) {
            if (!libVal.isObject()) continue;
            QJsonObject libObj = libVal.toObject();
            QString name = libObj["name"].toString();
            if (name.isEmpty()) continue;

            auto lib = std::make_shared<Library>();
            lib->setRawName(GradleSpecifier(name));

            QString url = libObj["url"].toString();
            if (!url.isEmpty()) {
                lib->setRepositoryURL(url);
            }

            QString sha1 = libObj["sha1"].toString();
            if (!sha1.isEmpty()) {
                auto dlInfo = std::make_shared<MojangDownloadInfo>();
                dlInfo->sha1 = sha1;
                dlInfo->size = libObj["size"].toInt();
                if (!url.isEmpty()) {
                    QString fileName = lib->rawName().getFileName();
                    dlInfo->url = url + "/" + lib->rawName().toPath(fileName);
                }
                auto dlContainer = std::make_shared<MojangLibraryDownloadInfo>();
                dlContainer->artifact = dlInfo;
                lib->setMojangDownloadInfo(dlContainer);
            }

            vfile->libraries.append(lib);
        }
    }

    Meta::Require mcReq;
    mcReq.uid = "net.minecraft";
    mcReq.equalsVersion = m_minecraftVersion;
    vfile->m_requires.insert(mcReq);

    qCDebug(instanceProfileResolveC)
        << "Resolved Fabric Loader metadata for" << m_uid << m_loaderVersion
        << "for Minecraft" << m_minecraftVersion
        << "libraries:" << vfile->libraries.size();

    emit resolved(m_uid, m_loaderVersion, vfile);
}

void FabricLoaderMetadataProvider::onLoaderProfileFailed(const QString& error, SequentialTask* seqTask)
{
    Q_UNUSED(seqTask)
    emit failed(m_uid, m_loaderVersion,
                QString("Failed to download Fabric loader profile: %1").arg(error));
}

}  // namespace Meta
