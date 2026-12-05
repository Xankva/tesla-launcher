// SPDX-License-Identifier: GPL-3.0-only
/*
 *  TeslaLauncher - Minecraft Launcher with Cloud Synchronization
 *  Copyright (C) 2026 TeslaLauncher Contributors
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

#include "TeslaDevice.h"
#include <QJsonObject>
#include <QDateTime>

TeslaDevice::TeslaDevice(QObject* parent)
    : QObject(parent)
{
}

QJsonObject TeslaDevice::toJson() const
{
    QJsonObject json;
    json["id"] = m_id;
    json["uuid"] = m_uuid;
    json["name"] = m_name;
    json["platform"] = m_platform;
    json["launcherVersion"] = m_launcherVersion;
    json["status"] = statusToString(m_status);
    json["lastSync"] = m_lastSync.toString(Qt::ISODate);
    json["lastActive"] = m_lastActive.toString(Qt::ISODate);
    json["pushToken"] = m_pushToken;
    json["createdAt"] = m_createdAt.toString(Qt::ISODate);
    json["updatedAt"] = m_updatedAt.toString(Qt::ISODate);
    return json;
}

std::shared_ptr<TeslaDevice> TeslaDevice::fromJson(const QJsonObject& json)
{
    // The API returns snake_case keys while local serialization uses camelCase.
    // Accept both so devices coming from /devices/ or cached settings parse.
    auto stringValue = [&json](const char* camel, const char* snake) {
        if (json.contains(camel)) {
            return json[camel].toString();
        }
        return json[snake].toString();
    };
    auto dateValue = [&](const char* camel, const char* snake) {
        return QDateTime::fromString(stringValue(camel, snake), Qt::ISODate);
    };

    auto device = std::make_shared<TeslaDevice>();
    device->setId(json["id"].toVariant().toString());
    device->setUuid(json["uuid"].toString());
    device->setName(json["name"].toString());
    device->setPlatform(json["platform"].toString());
    device->setLauncherVersion(stringValue("launcherVersion", "launcher_version"));
    device->setStatus(statusFromString(json["status"].toString()));

    QDateTime lastSync = dateValue("lastSync", "last_sync");
    if (lastSync.isValid()) {
        device->setLastSync(lastSync);
    }

    QDateTime lastActive = dateValue("lastActive", "last_active");
    if (lastActive.isValid()) {
        device->setLastActive(lastActive);
    }

    device->setPushToken(stringValue("pushToken", "push_token"));

    QDateTime createdAt = dateValue("createdAt", "created_at");
    if (createdAt.isValid()) {
        device->setCreatedAt(createdAt);
    }

    QDateTime updatedAt = dateValue("updatedAt", "updated_at");
    if (updatedAt.isValid()) {
        device->setUpdatedAt(updatedAt);
    }

    return device;
}

QString TeslaDevice::statusToString(Status status)
{
    switch (status) {
        case Status::Online: return "online";
        case Status::Offline: return "offline";
        case Status::Revoked: return "revoked";
    }
    return "offline";
}

TeslaDevice::Status TeslaDevice::statusFromString(const QString& str)
{
    QString lower = str.toLower();
    if (lower == "online") return Status::Online;
    if (lower == "offline") return Status::Offline;
    if (lower == "revoked") return Status::Revoked;
    return Status::Offline;
}