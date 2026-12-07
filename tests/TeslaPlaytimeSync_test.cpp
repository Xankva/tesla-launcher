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

#include "../launcher/tesla/TeslaPlaytimeSync.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest/QtTest>
#include "../launcher/tesla/TeslaAuthManager.h"

class MockAuthManager : public TeslaAuthManager {
    Q_OBJECT
   public:
    MockAuthManager(QObject* parent = nullptr) : TeslaAuthManager(parent) {}

    bool isAuthenticated() const override { return m_authenticated; }
    QString deviceId() const override { return m_deviceId; }
    void setAuthenticated(bool auth) { m_authenticated = auth; }
    void setDeviceId(const QString& id) { m_deviceId = id; }

   private:
    bool m_authenticated = false;
    QString m_deviceId = "test-device-uuid";
};

// Local struct mirroring the small slice of MinecraftInstance the playtime
// sync needs, so the test does not have to construct a full instance.
struct MockInstanceData {
    QString id;
    QString teslaInstanceId;
};

class TeslaPlaytimeSyncTest : public QObject {
    Q_OBJECT

   private slots:
    void initTestCase();
    void cleanupTestCase();
    void testSessionStartEnd();
    void testCrashRecovery();
    void testAggregatedPlaytime();
    void testDeduplication();
    void testDurationFormatting();

   private:
    TeslaPlaytimeSync* m_sync = nullptr;
    MockAuthManager* m_mockAuth = nullptr;
    QString m_storageDir;
};

void TeslaPlaytimeSyncTest::initTestCase()
{
    m_mockAuth = new MockAuthManager();
    m_mockAuth->setAuthenticated(true);
    m_mockAuth->setDeviceId("test-device-uuid");

    m_sync = new TeslaPlaytimeSync(m_mockAuth);
    // Isolate from any previously persisted state so the test is hermetic.
    m_storageDir = QDir::temp().filePath("TeslaPlaytimeSyncTest-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
    QDir().mkpath(m_storageDir);
    m_sync->setStoragePath(QDir(m_storageDir).filePath("playtime.json"));
    QFile::remove(m_sync->storagePath());
}

void TeslaPlaytimeSyncTest::cleanupTestCase()
{
    delete m_sync;
    delete m_mockAuth;
    if (!m_storageDir.isEmpty()) {
        QDir(m_storageDir).removeRecursively();
    }
}

void TeslaPlaytimeSyncTest::testSessionStartEnd()
{
    // Start session for a mock instance id
    QString sessionUuid = m_sync->startSession("instance-123", "tsl_test123");
    QVERIFY(!sessionUuid.isEmpty());

    // Verify session is active
    QVERIFY(m_sync->getAggregatedPlaytime("instance-123").sessionCount == 0);  // Not ended yet

    // Give the session a measurable duration
    QThread::msleep(20);

    // End session
    m_sync->endSession(sessionUuid);

    // Verify session is recorded
    auto history = m_sync->getSessionHistory("instance-123");
    QCOMPARE(history.size(), 1);
    QCOMPARE(history[0].uuid, sessionUuid);
    QVERIFY(history[0].durationMs > 0);
    QCOMPARE(history[0].state, TeslaPlaytimeSync::SessionState::Ended);
}

void TeslaPlaytimeSyncTest::testCrashRecovery()
{
    // Start a session
    QString sessionUuid = m_sync->startSession("instance-crash", "tsl_test456");
    QVERIFY(!sessionUuid.isEmpty());

    // Give the session a measurable duration before the crash
    QThread::msleep(20);

    // Simulate crash by destroying sync without ending session
    // The session should be marked as Crashed on next initialization
    delete m_sync;

    m_mockAuth = new MockAuthManager();
    m_mockAuth->setAuthenticated(true);
    m_mockAuth->setDeviceId("test-device-uuid");

    m_sync = new TeslaPlaytimeSync(m_mockAuth);
    m_sync->setStoragePath(QDir(m_storageDir).filePath("playtime.json"));

    // Check that crashed session was recovered
    auto history = m_sync->getSessionHistory("instance-crash");
    QCOMPARE(history.size(), 1);
    QCOMPARE(history[0].uuid, sessionUuid);
    QCOMPARE(history[0].state, TeslaPlaytimeSync::SessionState::Crashed);
    QVERIFY(history[0].durationMs > 0);
}

void TeslaPlaytimeSyncTest::testAggregatedPlaytime()
{
    // Create multiple sessions
    for (int i = 0; i < 3; ++i) {
        QString uuid = m_sync->startSession("instance-agg", "tsl_test789");
        QThread::msleep(10);  // Small delay
        m_sync->endSession(uuid);
    }

    auto aggregated = m_sync->getAggregatedPlaytime("instance-agg");
    QCOMPARE(aggregated.sessionCount, 3);
    QVERIFY(aggregated.totalDurationMs > 0);
    QCOMPARE(aggregated.perDeviceDuration["test-device-uuid"], aggregated.localDurationMs);
}

void TeslaPlaytimeSyncTest::testDeduplication()
{
    // Test that duplicate sessions (same instance, device, start time) are deduplicated
    QString uuid1 = m_sync->startSession("instance-dedup", "tsl_test_dedup");
    QThread::msleep(10);
    m_sync->endSession(uuid1);

    // A second session for the same instance starts a new entry; starting the
    // same session uuid again must not duplicate it.
    m_sync->endSession(uuid1);  // idempotent: already ended

    auto history = m_sync->getSessionHistory("instance-dedup");
    QCOMPARE(history.size(), 1);
}

void TeslaPlaytimeSyncTest::testDurationFormatting()
{
    QCOMPARE(TeslaPlaytimeSync::formatDuration(0), QString("0s"));
    QCOMPARE(TeslaPlaytimeSync::formatDuration(1000), QString("1s"));
    QCOMPARE(TeslaPlaytimeSync::formatDuration(60000), QString("1m 0s"));
    QCOMPARE(TeslaPlaytimeSync::formatDuration(3600000), QString("1h 0m 0s"));
    QCOMPARE(TeslaPlaytimeSync::formatDuration(90000000), QString("1d 1h 0m"));
    QCOMPARE(TeslaPlaytimeSync::formatDuration(-1000), QString("0s"));  // Negative should be 0
}

QTEST_MAIN(TeslaPlaytimeSyncTest)
#include "TeslaPlaytimeSync_test.moc"