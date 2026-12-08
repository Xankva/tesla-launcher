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

#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest/QtTest>

#include "../launcher/tesla/LocalSyncDatabase.h"
#include "../launcher/tesla/TeslaSyncEngine.h"

using namespace TeslaSync;

class TeslaLocalSyncDatabaseTest : public QObject {
    Q_OBJECT

   private slots:
    void init();
    void cleanup();

    // The mandatory scenario coverage for the durable sync database.
    void testOpenCreateAndSchema();
    void testDeviceIdentity();
    void testInstanceMapping();
    void testCloudIdentityResolution();
    void testMappingUniqueness();
    void testBaseSnapshot();
    void testPendingTransferQueue();
    void testConflictLifecycle();
    void testPlaytimeEvents();
    void testMeta();
    void testReopenPersistsState();  // crash recovery: close + reopen keeps everything

   private:
    QTemporaryDir m_dir;
    QString m_dbPath;
};

void TeslaLocalSyncDatabaseTest::init()
{
    QVERIFY(m_dir.isValid());
    // Fresh database per test: a unique subdirectory per test function.
    m_dbPath = QDir(m_dir.path()).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + "/state.sqlite3");
    QDir().mkpath(QFileInfo(m_dbPath).absolutePath());
}

void TeslaLocalSyncDatabaseTest::cleanup() {}

void TeslaLocalSyncDatabaseTest::testOpenCreateAndSchema()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));
    QVERIFY(QFile::exists(m_dbPath));
    QVERIFY2(db.lastError().isEmpty(), qPrintable(db.lastError()));
    db.close();
}

void TeslaLocalSyncDatabaseTest::testDeviceIdentity()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));
    QVERIFY(db.deviceId().isEmpty());
    db.setDeviceIdentity("dev-1", "Test Laptop", "linux");
    QCOMPARE(db.deviceId(), QString("dev-1"));
    QCOMPARE(db.deviceName(), QString("Test Laptop"));
    QCOMPARE(db.platform(), QString("linux"));
    db.close();
}

void TeslaLocalSyncDatabaseTest::testInstanceMapping()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));
    QVERIFY(!db.cloudInstanceIdFor("local-A").has_value());

    QVERIFY(db.linkInstance("local-A", "cloud-1"));
    QCOMPARE(db.cloudInstanceIdFor("local-A").value(), QString("cloud-1"));
    QCOMPARE(db.localInstanceIdFor("cloud-1").value(), QString("local-A"));
    QCOMPARE(db.mappedLocalInstances().size(), 1);

    // Rename-safe relink: same local instance to a new cloud id.
    QVERIFY(db.linkInstance("local-A", "cloud-2"));
    QCOMPARE(db.cloudInstanceIdFor("local-A").value(), QString("cloud-2"));

    db.unlinkInstance("local-A");
    QVERIFY(!db.cloudInstanceIdFor("local-A").has_value());
    db.close();
}

void TeslaLocalSyncDatabaseTest::testCloudIdentityResolution()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));

    // Legacy instance: the local id is adopted and persisted.
    QCOMPARE(TeslaSync::resolveCloudInstanceId(QString(), "local-A", &db), QString("local-A"));
    QVERIFY(db.cloudInstanceIdFor("local-A").has_value());

    // Explicit override wins over the mapping.
    QVERIFY(db.linkInstance("local-A", "cloud-1"));
    QCOMPARE(TeslaSync::resolveCloudInstanceId(QString(), "local-A", &db), QString("cloud-1"));
    QCOMPARE(TeslaSync::resolveCloudInstanceId("explicit-id", "local-A", &db), QString("explicit-id"));

    // Folder rename: the local id changes, the cloud identity is stable.
    db.unlinkInstance("local-A");
    QVERIFY(db.linkInstance("local-B", "cloud-1"));
    QCOMPARE(TeslaSync::resolveCloudInstanceId(QString(), "local-B", &db), QString("cloud-1"));

    // No database: the local id is the best available identity.
    QCOMPARE(TeslaSync::resolveCloudInstanceId(QString(), "local-C", nullptr), QString("local-C"));

    db.close();
}

void TeslaLocalSyncDatabaseTest::testMappingUniqueness()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));
    QVERIFY(db.linkInstance("local-A", "cloud-1"));
    // A second local instance cannot claim the same cloud instance.
    QVERIFY(!db.linkInstance("local-B", "cloud-1"));
    db.close();
}

void TeslaLocalSyncDatabaseTest::testBaseSnapshot()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));
    QVERIFY(!db.baseSnapshot("cloud-1").has_value());

    BaseSnapshotRef ref;
    ref.cloudInstanceId = "cloud-1";
    ref.snapshotId = "snap-9";
    ref.generation = 12;
    ref.manifestSha256 = "abc123";
    db.setBaseSnapshot(ref);

    auto loaded = db.baseSnapshot("cloud-1");
    QVERIFY(loaded.has_value());
    QCOMPARE(loaded->snapshotId, QString("snap-9"));
    QCOMPARE(loaded->generation, qint64(12));
    QCOMPARE(loaded->manifestSha256, QString("abc123"));

    // Update replaces.
    ref.snapshotId = "snap-10";
    ref.generation = 13;
    db.setBaseSnapshot(ref);
    loaded = db.baseSnapshot("cloud-1");
    QCOMPARE(loaded->snapshotId, QString("snap-10"));
    QCOMPARE(loaded->generation, qint64(13));
    db.close();
}

void TeslaLocalSyncDatabaseTest::testPendingTransferQueue()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));

    PendingTransfer t;
    t.kind = "upload";
    t.cloudInstanceId = "cloud-1";
    t.localInstanceId = "local-A";
    t.relativePath = "saves/world/level.dat";
    t.sha256 = "deadbeef";
    t.size = 1000;
    t.state = "pending";
    qint64 id = db.upsertPendingTransfer(t);
    QVERIFY(id > 0);

    QCOMPARE(db.pendingTransferCount("upload"), 1);
    QCOMPARE(db.pendingTransferBytes("upload"), qint64(1000));

    auto rows = db.pendingTransfers("upload");
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows[0].relativePath, QString("saves/world/level.dat"));

    // Upsert (same key) updates instead of duplicating.
    t.size = 1500;
    db.upsertPendingTransfer(t);
    QCOMPARE(db.pendingTransferCount("upload"), 1);

    // Progress update.
    QVERIFY(db.updatePendingTransferProgress(id, 750, "running"));
    rows = db.pendingTransfers("upload");
    QCOMPARE(rows[0].bytesDone, qint64(750));
    QCOMPARE(rows[0].state, QString("running"));
    QCOMPARE(db.pendingTransferBytes("upload"), qint64(750));

    // Downloads are tracked independently.
    PendingTransfer d = t;
    d.kind = "download";
    d.relativePath = "options.txt";
    d.size = 40;
    QVERIFY(db.upsertPendingTransfer(d) > 0);
    QCOMPARE(db.pendingTransferCount("download"), 1);
    QCOMPARE(db.pendingTransferCount(), 2);

    QVERIFY(db.removePendingTransfer(id));
    QCOMPARE(db.pendingTransferCount("upload"), 0);
    db.close();
}

void TeslaLocalSyncDatabaseTest::testConflictLifecycle()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));

    ConflictRecord c;
    c.conflictId = "cf-1";
    c.cloudInstanceId = "cloud-1";
    c.relativePath = "config/settings.json";
    c.localSha256 = "aaa";
    c.remoteSha256 = "bbb";
    c.baseSha256 = "ccc";
    c.state = "open";
    c.localCopyPath = "/tmp/local-copy.json";
    c.remoteCopyPath = "/tmp/remote-copy.json";
    c.baseCopyPath = "/tmp/base-copy.json";
    QVERIFY(db.upsertConflict(c));

    QCOMPARE(db.openConflictCount(), 1);
    auto open = db.conflicts(QString(), true);
    QCOMPARE(open.size(), 1);
    QCOMPARE(open[0].localSha256, QString("aaa"));
    QVERIFY(open[0].localCopyPath == "/tmp/local-copy.json");

    // Resolution keeps the record but marks it resolved.
    QVERIFY(db.resolveConflict("cf-1", "keep_both"));
    QCOMPARE(db.openConflictCount(), 0);
    auto all = db.conflicts();
    QCOMPARE(all.size(), 1);
    QCOMPARE(all[0].state, QString("resolved"));
    QCOMPARE(all[0].resolution, QString("keep_both"));
    QVERIFY(all[0].resolvedAt.isValid());
    db.close();
}

void TeslaLocalSyncDatabaseTest::testPlaytimeEvents()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));

    PlaytimeEvent e;
    e.sessionUuid = "sess-1";
    e.cloudInstanceId = "cloud-1";
    e.deviceId = "dev-1";
    e.startTime = QDateTime::currentDateTimeUtc();
    e.status = "active";
    QVERIFY(db.upsertPlaytimeEvent(e));

    QCOMPARE(db.activePlaytimeEvents().size(), 1);
    QVERIFY(db.unsubmittedPlaytimeEvents().isEmpty());  // active sessions are not submittable

    // Finish and submit.
    e.endTime = e.startTime.addSecs(120);
    e.durationMs = 120000;
    e.status = "finished";
    QVERIFY(db.upsertPlaytimeEvent(e));
    QVERIFY(db.activePlaytimeEvents().isEmpty());
    QCOMPARE(db.unsubmittedPlaytimeEvents().size(), 1);

    // Duplicate submission prevention: markPlaytimeSubmitted is idempotent.
    QVERIFY(db.markPlaytimeSubmitted("sess-1"));
    QVERIFY(db.markPlaytimeSubmitted("sess-1"));
    QVERIFY(db.unsubmittedPlaytimeEvents().isEmpty());

    auto loaded = db.playtimeEvent("sess-1");
    QVERIFY(loaded.has_value());
    QVERIFY(loaded->submitted);
    QCOMPARE(loaded->durationMs, qint64(120000));
    db.close();
}

void TeslaLocalSyncDatabaseTest::testMeta()
{
    LocalSyncDatabase db;
    QVERIFY(db.open(m_dbPath));
    QCOMPARE(db.meta("missing", "fallback"), QString("fallback"));
    db.setMeta("base_manifest_cloud-1", "{\"revision\":3}");
    QCOMPARE(db.meta("base_manifest_cloud-1"), QString("{\"revision\":3}"));
    db.setMeta("base_manifest_cloud-1", "{\"revision\":4}");
    QCOMPARE(db.meta("base_manifest_cloud-1"), QString("{\"revision\":4}"));
    db.close();
}

void TeslaLocalSyncDatabaseTest::testReopenPersistsState()
{
    {
        LocalSyncDatabase db;
        QVERIFY(db.open(m_dbPath));
        db.setDeviceIdentity("dev-9", "Desktop", "linux");
        QVERIFY(db.linkInstance("local-X", "cloud-9"));
        BaseSnapshotRef ref;
        ref.cloudInstanceId = "cloud-9";
        ref.snapshotId = "snap-42";
        ref.generation = 7;
        db.setBaseSnapshot(ref);
        PendingTransfer t;
        t.kind = "upload";
        t.cloudInstanceId = "cloud-9";
        t.localInstanceId = "local-X";
        t.relativePath = "mods/optifine.jar";
        t.sha256 = "ff00";
        t.size = 2048;
        db.upsertPendingTransfer(t);
        db.flush();
    }  // db closed here (simulated restart/crash boundary)

    LocalSyncDatabase db2;
    QVERIFY(db2.open(m_dbPath));
    QCOMPARE(db2.deviceId(), QString("dev-9"));
    QCOMPARE(db2.cloudInstanceIdFor("local-X").value(), QString("cloud-9"));
    auto base = db2.baseSnapshot("cloud-9");
    QVERIFY(base.has_value());
    QCOMPARE(base->snapshotId, QString("snap-42"));
    QCOMPARE(base->generation, qint64(7));
    QCOMPARE(db2.pendingTransferCount("upload"), 1);
    QCOMPARE(db2.pendingTransfers("upload")[0].relativePath, QString("mods/optifine.jar"));
    db2.close();
}

QTEST_MAIN(TeslaLocalSyncDatabaseTest)
#include "TeslaLocalSyncDatabase_test.moc"
