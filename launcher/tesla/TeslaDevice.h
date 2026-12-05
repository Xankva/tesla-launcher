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

class TeslaDevice : public QObject
{
    Q_OBJECT
public:
    enum class Status {
        Online,
        Offline,
        Revoked
    };
    Q_ENUM(Status)

    explicit TeslaDevice(QObject* parent = nullptr);
    virtual ~TeslaDevice() override = default;

    // Device identification
    QString id() const { return m_id; }
    void setId(const QString& id) { m_id = id; }

    QString uuid() const { return m_uuid; }
    void setUuid(const QString& uuid) { m_uuid = uuid; }

    QString name() const { return m_name; }
    void setName(const QString& name) { m_name = name; }

    QString platform() const { return m_platform; }
    void setPlatform(const QString& platform) { m_platform = platform; }

    QString launcherVersion() const { return m_launcherVersion; }
    void setLauncherVersion(const QString& version) { m_launcherVersion = version; }

    Status status() const { return m_status; }
    void setStatus(Status status) { m_status = status; }

    QDateTime lastSync() const { return m_lastSync; }
    void setLastSync(const QDateTime& dt) { m_lastSync = dt; }

    QDateTime lastActive() const { return m_lastActive; }
    void setLastActive(const QDateTime& dt) { m_lastActive = dt; }

    QString pushToken() const { return m_pushToken; }
    void setPushToken(const QString& token) { m_pushToken = token; }

    QDateTime createdAt() const { return m_createdAt; }
    void setCreatedAt(const QDateTime& dt) { m_createdAt = dt; }

    QDateTime updatedAt() const { return m_updatedAt; }
    void setUpdatedAt(const QDateTime& dt) { m_updatedAt = dt; }

    // Status helpers
    bool isOnline() const { return m_status == Status::Online; }
    bool isRevoked() const { return m_status == Status::Revoked; }

    // Serialization
    QJsonObject toJson() const;
    static std::shared_ptr<TeslaDevice> fromJson(const QJsonObject& json);

    static QString statusToString(Status status);
    static Status statusFromString(const QString& str);

signals:
    void deviceChanged();

private:
    QString m_id;
    QString m_uuid;
    QString m_name;
    QString m_platform;
    QString m_launcherVersion;
    Status m_status = Status::Offline;
    QDateTime m_lastSync;
    QDateTime m_lastActive;
    QString m_pushToken;
    QDateTime m_createdAt;
    QDateTime m_updatedAt;
};

using TeslaDevicePtr = std::shared_ptr<TeslaDevice>;