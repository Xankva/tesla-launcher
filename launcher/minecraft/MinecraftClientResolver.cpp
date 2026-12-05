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

#include "MinecraftClientResolver.h"

#include "minecraft/Logging.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDebug>

#include "net/ApiRequest.h"
#include "net/NetJob.h"
#include "net/Request.h"

#include "Application.h"

namespace Meta {

MinecraftClientResolver::MinecraftClientResolver(QObject* parent)
    : QObject(parent)
{
}

void MinecraftClientResolver::resolve(const QString& mcVersion, QNetworkAccessManager* network)
{
    m_network = network;
    m_mcVersion = mcVersion;
    downloadManifest();
}

void MinecraftClientResolver::downloadManifest()
{
    const QUrl manifestUrl("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
    auto [req, data] = Net::ApiRequest::makeByteArray(manifestUrl);

    m_currentJob = std::make_shared<NetJob>("MinecraftClientResolver manifest", m_network);
    m_currentJob->addNetAction(req);

    connect(req.get(), &Net::Request::succeeded, this, [this, data]() {
        onManifestSucceeded(data);
    });
    connect(req.get(), &Net::Request::failed, this, [this, data](const QString& error) {
        onManifestFailed(error);
    });

    m_currentJob->start();
}

void MinecraftClientResolver::onManifestSucceeded(QByteArray* data)
{
    m_currentJob.reset();

    auto doc = QJsonDocument::fromJson(*data);
    if (doc.isNull() || !doc.isObject()) {
        emit failed("Invalid version manifest JSON");
        return;
    }

    QJsonObject root = doc.object();
    if (!root.contains("versions") || !root["versions"].isArray()) {
        emit failed("Version manifest missing 'versions' array");
        return;
    }

    QJsonArray versions = root["versions"].toArray();
    QString versionUrl;
    bool found = false;

    for (const auto& v : versions) {
        if (v.isObject()) {
            QJsonObject versionObj = v.toObject();
            QString id = versionObj["id"].toString();
            if (id == m_mcVersion) {
                versionUrl = versionObj["url"].toString();
                found = true;
                break;
            }
        }
    }

    if (!found) {
        emit failed(QString("Minecraft version %1 not found in version manifest").arg(m_mcVersion));
        return;
    }

    if (versionUrl.isEmpty()) {
        emit failed(QString("Version manifest entry for %1 has no URL").arg(m_mcVersion));
        return;
    }

    downloadVersionJson(versionUrl);
}

void MinecraftClientResolver::onManifestFailed(const QString& error)
{
    m_currentJob.reset();
    emit failed(QString("Failed to download version manifest: %1").arg(error));
}

void MinecraftClientResolver::downloadVersionJson(const QString& versionUrl)
{
    QUrl url(versionUrl);
    auto [req, data] = Net::ApiRequest::makeByteArray(url);

    m_currentJob = std::make_shared<NetJob>("MinecraftClientResolver version json", m_network);
    m_currentJob->addNetAction(req);

    connect(req.get(), &Net::Request::succeeded, this, [this, data]() {
        onVersionJsonSucceeded(data);
    });
    connect(req.get(), &Net::Request::failed, this, [this, data](const QString& error) {
        onVersionJsonFailed(error);
    });

    m_currentJob->start();
}

void MinecraftClientResolver::onVersionJsonSucceeded(QByteArray* data)
{
    m_currentJob.reset();

    auto doc = QJsonDocument::fromJson(*data);
    if (doc.isNull() || !doc.isObject()) {
        emit failed("Invalid version JSON");
        return;
    }

    QJsonObject root = doc.object();
    if (!root.contains("downloads") || !root["downloads"].isObject()) {
        emit failed("Version JSON missing 'downloads' object");
        return;
    }

    QJsonObject downloads = root["downloads"].toObject();
    if (!downloads.contains("client") || !downloads["client"].isObject()) {
        emit failed("Version JSON missing 'downloads.client'");
        return;
    }

    QJsonObject client = downloads["client"].toObject();
    QString url = client["url"].toString();
    QString sha1 = client["sha1"].toString();
    int size = client["size"].toInt();

    if (url.isEmpty()) {
        emit failed("Version JSON has empty 'downloads.client.url'");
        return;
    }

    auto artifact = std::make_shared<MojangDownloadInfo>();
    artifact->url = url;
    artifact->sha1 = sha1;
    artifact->size = size;

    auto info = std::make_shared<MojangLibraryDownloadInfo>();
    info->artifact = artifact;

    qCDebug(instanceProfileResolveC) << "Resolved Minecraft client download for" << m_mcVersion
                                     << "url:" << url << "sha1:" << sha1 << "size:" << size;

    emit resolved(info);
}

void MinecraftClientResolver::onVersionJsonFailed(const QString& error)
{
    m_currentJob.reset();
    emit failed(QString("Failed to download version JSON: %1").arg(error));
}

}  // namespace Meta
