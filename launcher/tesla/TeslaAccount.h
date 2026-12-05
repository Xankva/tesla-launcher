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
 *
 * This file incorporates work covered by the following copyright and
 * permission notice:
 *
 *      Copyright 2022-2026 Prism Launcher Contributors
 *      Copyright 2021-2022 PolyMC Contributors
 *      Copyright 2013-2021 MultiMC Contributors
 *
 *      Licensed under the Apache License, Version 2.0 (the "License");
 *      you may not use this file except in compliance with the License.
 *      You may obtain a copy of the License at
 *
 *          http://www.apache.org/licenses/LICENSE-2.0
 *
 *      Unless required by applicable law or agreed to in writing, software
 *      distributed under the License is distributed on an "AS IS" BASIS,
 *      WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *      See the License for the specific language governing permissions and
 *      limitations under the License.
 */

#pragma once

#include <QObject>
#include <QString>
#include <QDateTime>
#include <QJsonObject>
#include <memory>

class TeslaDevice;

class TeslaAccount : public QObject
{
    Q_OBJECT
public:
    explicit TeslaAccount(QObject* parent = nullptr);
    virtual ~TeslaAccount() override = default;

    // Account identification
    QString id() const { return m_id; }
    void setId(const QString& id) { m_id = id; }

    QString uuid() const { return m_uuid; }
    void setUuid(const QString& uuid) { m_uuid = uuid; }

    QString email() const { return m_email; }
    void setEmail(const QString& email) { m_email = email; }

    //! Identity provider that owns this cloud account ("microsoft" or "email").
    QString authProvider() const { return m_authProvider; }
    void setAuthProvider(const QString& provider) { m_authProvider = provider; }

    //! Minecraft/Microsoft player UUID (only set for Microsoft accounts).
    QString msaUuid() const { return m_msaUuid; }
    void setMsaUuid(const QString& uuid) { m_msaUuid = uuid; }

    //! Minecraft player name (only set for Microsoft accounts).
    QString playerName() const { return m_playerName; }
    void setPlayerName(const QString& name) { m_playerName = name; }

    bool emailVerified() const { return m_emailVerified; }
    void setEmailVerified(bool verified) { m_emailVerified = verified; }

    QDateTime createdAt() const { return m_createdAt; }
    void setCreatedAt(const QDateTime& dt) { m_createdAt = dt; }

    QDateTime lastLogin() const { return m_lastLogin; }
    void setLastLogin(const QDateTime& dt) { m_lastLogin = dt; }

    // Authentication tokens (not stored persistently)
    QString accessToken() const { return m_accessToken; }
    void setAccessToken(const QString& token) { m_accessToken = token; }

    QString refreshToken() const { return m_refreshToken; }
    void setRefreshToken(const QString& token) { m_refreshToken = token; }

    QDateTime accessTokenExpiresAt() const { return m_accessTokenExpiresAt; }
    void setAccessTokenExpiresAt(const QDateTime& dt) { m_accessTokenExpiresAt = dt; }

    // Device management
    QList<std::shared_ptr<TeslaDevice>> devices() const { return m_devices; }
    void addDevice(std::shared_ptr<TeslaDevice> device);
    void removeDevice(const QString& deviceUuid);
    void clearDevices();
    std::shared_ptr<TeslaDevice> getDevice(const QString& deviceUuid) const;

    // Serialization
    QJsonObject toJson() const;
    static std::shared_ptr<TeslaAccount> fromJson(const QJsonObject& json);

    // Token validation
    bool isAccessTokenValid() const;
    bool isRefreshTokenValid() const;

signals:
    void devicesChanged();
    void accountChanged();

private:
    QString m_id;
    QString m_uuid;
    QString m_email;
    QString m_authProvider;
    QString m_msaUuid;
    QString m_playerName;
    bool m_emailVerified = false;
    QDateTime m_createdAt;
    QDateTime m_lastLogin;

    QString m_accessToken;
    QString m_refreshToken;
    QDateTime m_accessTokenExpiresAt;

    QList<std::shared_ptr<TeslaDevice>> m_devices;
};

using TeslaAccountPtr = std::shared_ptr<TeslaAccount>;