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

#include "../launcher/tesla/TeslaAuthManager.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest/QtTest>
#include "../launcher/tesla/TeslaAccount.h"
#include "../launcher/tesla/TeslaDevice.h"

class TeslaAuthManagerTest : public QObject {
    Q_OBJECT

   private slots:
    void initTestCase();
    void cleanupTestCase();
    void testLoginSuccess();
    void testLoginFailure();
    void testTokenRefresh();
    void testDeviceRegistration();
    void testDeviceRevocation();
    void testDeviceFromApiJson();
    void testCredentialsPersistence();
    void testMicrosoftAccountIdentity();

   private:
    TeslaAuthManager* m_authManager = nullptr;
};

void TeslaAuthManagerTest::initTestCase()
{
    m_authManager = new TeslaAuthManager();

    // These tests cover the model classes directly. Network flows need a
    // QNetworkAccessManager test double, which TeslaAuthManager does not expose.
}

void TeslaAuthManagerTest::cleanupTestCase()
{
    delete m_authManager;
}

void TeslaAuthManagerTest::testLoginSuccess()
{
    // Test TeslaAccount model
    auto account = std::make_shared<TeslaAccount>();
    account->setId("1");
    account->setUuid("test-uuid-123");
    account->setEmail("test@example.com");
    account->setEmailVerified(true);
    account->setAccessToken("access_token_123");
    account->setRefreshToken("refresh_token_456");
    account->setAccessTokenExpiresAt(QDateTime::currentDateTimeUtc().addSecs(1800));

    QVERIFY(account->isAccessTokenValid());
    QVERIFY(account->isRefreshTokenValid());
    QCOMPARE(account->email(), QString("test@example.com"));
    QCOMPARE(account->id(), QString("1"));
}

void TeslaAuthManagerTest::testLoginFailure()
{
    auto account = std::make_shared<TeslaAccount>();
    account->setAccessToken("");
    account->setRefreshToken("");

    QVERIFY(!account->isAccessTokenValid());
    QVERIFY(!account->isRefreshTokenValid());
}

void TeslaAuthManagerTest::testTokenRefresh()
{
    auto account = std::make_shared<TeslaAccount>();
    account->setAccessToken("old_access_token");
    account->setRefreshToken("valid_refresh_token");
    account->setAccessTokenExpiresAt(QDateTime::currentDateTimeUtc().addSecs(-100));  // Expired

    QVERIFY(!account->isAccessTokenValid());
    QVERIFY(account->isRefreshTokenValid());

    // Simulate refresh
    account->setAccessToken("new_access_token");
    account->setAccessTokenExpiresAt(QDateTime::currentDateTimeUtc().addSecs(1800));

    QVERIFY(account->isAccessTokenValid());
}

void TeslaAuthManagerTest::testDeviceRegistration()
{
    auto account = std::make_shared<TeslaAccount>();

    auto device = std::make_shared<TeslaDevice>();
    device->setId("1");
    device->setUuid("device-uuid-123");
    device->setName("Test Device");
    device->setPlatform("linux");
    device->setLauncherVersion("1.0.0");
    device->setStatus(TeslaDevice::Status::Online);
    device->setLastActive(QDateTime::currentDateTimeUtc());

    account->addDevice(device);

    QCOMPARE(account->devices().size(), 1);
    QVERIFY(account->getDevice("device-uuid-123") != nullptr);

    // Test device removal
    account->removeDevice("device-uuid-123");
    QCOMPARE(account->devices().size(), 0);
}

void TeslaAuthManagerTest::testDeviceRevocation()
{
    auto device = std::make_shared<TeslaDevice>();
    device->setStatus(TeslaDevice::Status::Online);
    QVERIFY(device->isOnline());

    device->setStatus(TeslaDevice::Status::Revoked);
    QVERIFY(device->isRevoked());
    QVERIFY(!device->isOnline());

    // Test status serialization
    QString statusStr = TeslaDevice::statusToString(TeslaDevice::Status::Online);
    QCOMPARE(statusStr, QString("online"));

    TeslaDevice::Status parsed = TeslaDevice::statusFromString("revoked");
    QCOMPARE(parsed, TeslaDevice::Status::Revoked);
}

void TeslaAuthManagerTest::testDeviceFromApiJson()
{
    // Mirrors the JSON returned by GET /api/v1/devices/ (snake_case keys and a
    // numeric id), which previously produced empty version/last-active fields.
    QJsonObject json;
    json["id"] = 42;
    json["uuid"] = "api-device-uuid";
    json["name"] = "cachyos";
    json["platform"] = "linux";
    json["launcher_version"] = "1.0.0";
    json["status"] = "online";
    json["last_active"] = "2026-12-04T03:45:56.030434";
    json["created_at"] = "2026-12-04T03:45:56.021000";
    json["updated_at"] = "2026-12-04T03:45:56.021000";

    auto device = TeslaDevice::fromJson(json);
    QVERIFY(device != nullptr);
    QCOMPARE(device->id(), QString("42"));
    QCOMPARE(device->launcherVersion(), QString("1.0.0"));
    QCOMPARE(device->lastActive().toString(Qt::ISODateWithMs), QString("2026-12-04T03:45:56.030"));
    QCOMPARE(device->status(), TeslaDevice::Status::Online);
}

void TeslaAuthManagerTest::testCredentialsPersistence()
{
    auto account = std::make_shared<TeslaAccount>();
    account->setId("1");
    account->setUuid("test-uuid");
    account->setEmail("test@example.com");
    account->setEmailVerified(true);
    account->setAccessToken("access_token");
    account->setRefreshToken("refresh_token");
    account->setAccessTokenExpiresAt(QDateTime::currentDateTimeUtc().addSecs(1800));

    auto device = std::make_shared<TeslaDevice>();
    device->setId("1");
    device->setUuid("device-uuid");
    device->setName("Test Device");
    device->setPlatform("linux");
    device->setLauncherVersion("1.0.0");
    device->setStatus(TeslaDevice::Status::Online);
    account->addDevice(device);

    // Serialize to JSON
    QJsonObject json = account->toJson();
    QCOMPARE(json["id"].toString(), "1");
    QCOMPARE(json["email"].toString(), "test@example.com");
    QVERIFY(json["emailVerified"].toBool());
    QCOMPARE(json["devices"].toArray().size(), 1);

    // Deserialize from JSON
    auto restored = TeslaAccount::fromJson(json);
    QVERIFY(restored != nullptr);
    QCOMPARE(restored->id(), "1");
    QCOMPARE(restored->email(), "test@example.com");
    QCOMPARE(restored->devices().size(), 1);
    QCOMPARE(restored->devices()[0]->uuid(), "device-uuid");
}

void TeslaAuthManagerTest::testMicrosoftAccountIdentity()
{
    auto account = std::make_shared<TeslaAccount>();
    account->setId("7");
    account->setUuid("cloud-uuid");
    account->setEmail("0123456789abcdef0123456789abcdef@msa.teslalauncher.invalid");
    account->setAuthProvider("microsoft");
    account->setMsaUuid("0123456789abcdef0123456789abcdef");
    account->setPlayerName("Notch");
    account->setEmailVerified(true);

    QCOMPARE(account->authProvider(), QString("microsoft"));
    QCOMPARE(account->msaUuid(), QString("0123456789abcdef0123456789abcdef"));
    QCOMPARE(account->playerName(), QString("Notch"));

    // Microsoft identity must survive a settings/JSON round-trip so the launcher
    // still treats the restored session as a Minecraft account.
    QJsonObject json = account->toJson();
    QCOMPARE(json["authProvider"].toString(), QString("microsoft"));
    QCOMPARE(json["msaUuid"].toString(), QString("0123456789abcdef0123456789abcdef"));
    QCOMPARE(json["playerName"].toString(), QString("Notch"));

    auto restored = TeslaAccount::fromJson(json);
    QVERIFY(restored != nullptr);
    QCOMPARE(restored->authProvider(), QString("microsoft"));
    QCOMPARE(restored->msaUuid(), QString("0123456789abcdef0123456789abcdef"));
    QCOMPARE(restored->playerName(), QString("Notch"));
}

QTEST_MAIN(TeslaAuthManagerTest)
#include "TeslaAuthManager_test.moc"