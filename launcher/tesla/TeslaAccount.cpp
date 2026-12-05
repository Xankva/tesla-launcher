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

#include "TeslaAccount.h"
#include "TeslaDevice.h"
#include <QJsonArray>
#include <QDateTime>

TeslaAccount::TeslaAccount(QObject* parent)
    : QObject(parent)
{
}

void TeslaAccount::addDevice(std::shared_ptr<TeslaDevice> device)
{
    if (!device)
        return;

    // Check if device already exists
    for (const auto& existing : m_devices) {
        if (existing->uuid() == device->uuid()) {
            return;
        }
    }

    m_devices.append(device);
    emit devicesChanged();
}

void TeslaAccount::removeDevice(const QString& deviceUuid)
{
    for (int i = 0; i < m_devices.size(); ++i) {
        if (m_devices[i]->uuid() == deviceUuid) {
            m_devices.removeAt(i);
            emit devicesChanged();
            return;
        }
    }
}

void TeslaAccount::clearDevices()
{
    if (m_devices.isEmpty()) {
        return;
    }
    m_devices.clear();
    emit devicesChanged();
}

std::shared_ptr<TeslaDevice> TeslaAccount::getDevice(const QString& deviceUuid) const
{
    for (const auto& device : m_devices) {
        if (device->uuid() == deviceUuid) {
            return device;
        }
    }
    return nullptr;
}

QJsonObject TeslaAccount::toJson() const
{
    QJsonObject json;
    json["id"] = m_id;
    json["uuid"] = m_uuid;
    json["email"] = m_email;
    json["authProvider"] = m_authProvider;
    json["msaUuid"] = m_msaUuid;
    json["playerName"] = m_playerName;
    json["emailVerified"] = m_emailVerified;
    json["createdAt"] = m_createdAt.toString(Qt::ISODate);
    json["lastLogin"] = m_lastLogin.toString(Qt::ISODate);
    // Note: tokens are not serialized to JSON for security

    QJsonArray devicesArray;
    for (const auto& device : m_devices) {
        devicesArray.append(device->toJson());
    }
    json["devices"] = devicesArray;

    return json;
}

std::shared_ptr<TeslaAccount> TeslaAccount::fromJson(const QJsonObject& json)
{
    auto account = std::make_shared<TeslaAccount>();
    account->setId(json["id"].toString());
    account->setUuid(json["uuid"].toString());
    account->setEmail(json["email"].toString());
    account->setAuthProvider(json["authProvider"].toString());
    account->setMsaUuid(json["msaUuid"].toString());
    account->setPlayerName(json["playerName"].toString());
    account->setEmailVerified(json["emailVerified"].toBool());

    QDateTime createdAt = QDateTime::fromString(json["createdAt"].toString(), Qt::ISODate);
    if (createdAt.isValid()) {
        account->setCreatedAt(createdAt);
    }

    QDateTime lastLogin = QDateTime::fromString(json["lastLogin"].toString(), Qt::ISODate);
    if (lastLogin.isValid()) {
        account->setLastLogin(lastLogin);
    }

    // Load devices
    QJsonArray devicesArray = json["devices"].toArray();
    for (const auto& deviceValue : devicesArray) {
        auto device = TeslaDevice::fromJson(deviceValue.toObject());
        if (device) {
            account->addDevice(device);
        }
    }

    return account;
}

bool TeslaAccount::isAccessTokenValid() const
{
    if (m_accessToken.isEmpty() || !m_accessTokenExpiresAt.isValid()) {
        return false;
    }
    // Consider token valid if it expires in more than 5 minutes
    return QDateTime::currentDateTime().addSecs(300) < m_accessTokenExpiresAt;
}

bool TeslaAccount::isRefreshTokenValid() const
{
    return !m_refreshToken.isEmpty();
}