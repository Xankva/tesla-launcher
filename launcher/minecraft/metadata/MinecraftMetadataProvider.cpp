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

#include "MinecraftMetadataProvider.h"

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

namespace Meta {

MinecraftMetadataProvider::MinecraftMetadataProvider(QObject* parent)
    : MetadataProvider(parent)
{
}

bool MinecraftMetadataProvider::canProvide(const QString& uid) const
{
    return uid == "net.minecraft";
}

Task::Ptr MinecraftMetadataProvider::resolve(const QString& uid,
                                              const QString& version,
                                              Net::Mode mode)
{
    Q_UNUSED(mode)
    m_network = APPLICATION->network();
    m_uid = uid;
    m_version = version;

    auto seqTask = makeShared<SequentialTask>(tr("MinecraftMetadataProvider %1:%2").arg(uid, version));

    downloadManifest(seqTask.get());
    return seqTask;
}

void MinecraftMetadataProvider::downloadManifest(SequentialTask* seqTask)
{
    const QUrl manifestUrl("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
    auto [req, data] = Net::ApiRequest::makeByteArray(manifestUrl);

    auto job = makeShared<NetJob>("MinecraftMetadataProvider manifest", m_network);
    job->addNetAction(req);

    connect(req.get(), &Net::Request::succeeded, this, [this, data, seqTask]() {
        onManifestSucceeded(data, seqTask);
    });
    connect(req.get(), &Net::Request::failed, this, [this, seqTask](const QString& error) {
        onManifestFailed(error, seqTask);
    });

    seqTask->addTask(job);
}

void MinecraftMetadataProvider::onManifestSucceeded(QByteArray* data, SequentialTask* seqTask)
{
    auto doc = QJsonDocument::fromJson(*data);
    if (doc.isNull() || !doc.isObject()) {
        emit failed(m_uid, m_version, "Invalid version manifest JSON");
        return;
    }

    QJsonObject root = doc.object();
    if (!root.contains("versions") || !root["versions"].isArray()) {
        emit failed(m_uid, m_version, "Version manifest missing 'versions' array");
        return;
    }

    QJsonArray versions = root["versions"].toArray();
    QString versionUrl;
    bool found = false;

    for (const auto& v : versions) {
        if (v.isObject()) {
            QJsonObject versionObj = v.toObject();
            QString id = versionObj["id"].toString();
            if (id == m_version) {
                versionUrl = versionObj["url"].toString();
                found = true;
                break;
            }
        }
    }

    if (!found) {
        emit failed(m_uid, m_version,
                    QString("Minecraft version %1 not found in version manifest").arg(m_version));
        return;
    }

    if (versionUrl.isEmpty()) {
        emit failed(m_uid, m_version,
                    QString("Version manifest entry for %1 has no URL").arg(m_version));
        return;
    }

    downloadVersionJson(versionUrl, seqTask);
}

void MinecraftMetadataProvider::onManifestFailed(const QString& error, SequentialTask* seqTask)
{
    Q_UNUSED(seqTask)
    emit failed(m_uid, m_version,
                QString("Failed to download version manifest: %1").arg(error));
}

void MinecraftMetadataProvider::downloadVersionJson(const QString& versionUrl, SequentialTask* seqTask)
{
    QUrl url(versionUrl);
    auto [req, data] = Net::ApiRequest::makeByteArray(url);

    auto job = makeShared<NetJob>("MinecraftMetadataProvider version json", m_network);
    job->addNetAction(req);

    connect(req.get(), &Net::Request::succeeded, this, [this, data, seqTask]() {
        onVersionJsonSucceeded(data, seqTask);
    });
    connect(req.get(), &Net::Request::failed, this, [this, seqTask](const QString& error) {
        onVersionJsonFailed(error, seqTask);
    });

    seqTask->addTask(job);
}

void MinecraftMetadataProvider::onVersionJsonSucceeded(QByteArray* data, SequentialTask* seqTask)
{
    Q_UNUSED(seqTask)

    auto doc = QJsonDocument::fromJson(*data);
    if (doc.isNull() || !doc.isObject()) {
        emit failed(m_uid, m_version, "Invalid version JSON");
        return;
    }

    QJsonObject root = doc.object();

    if (root["id"].toString().isEmpty()) {
        emit failed(m_uid, m_version, "Version JSON missing 'id'");
        return;
    }
    if (root["type"].toString().isEmpty()) {
        emit failed(m_uid, m_version, "Version JSON missing 'type'");
        return;
    }

    auto result = MojangVersionFormat::versionFileFromJson(doc, m_version + ".json");
    if (!result) {
        emit failed(m_uid, m_version,
                    QString("Failed to parse version JSON: %1").arg(result.error()));
        return;
    }

    auto vfile = result.value();
    vfile->uid = m_uid;
    vfile->version = m_version;

    qCDebug(instanceProfileResolveC)
        << "Resolved Minecraft metadata for" << m_uid << m_version
        << "libraries:" << vfile->libraries.size()
        << "mainJar:" << (vfile->mainJar ? vfile->mainJar->rawName().serialize() : "none");

    emit resolved(m_uid, m_version, vfile);
}

void MinecraftMetadataProvider::onVersionJsonFailed(const QString& error, SequentialTask* seqTask)
{
    Q_UNUSED(seqTask)
    emit failed(m_uid, m_version,
                QString("Failed to download version JSON: %1").arg(error));
}

}  // namespace Meta
