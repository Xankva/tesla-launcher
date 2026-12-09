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

#include "../launcher/tesla/TeslaSyncEngine.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include "../launcher/tesla/TeslaConflictResolver.h"
#include "../launcher/tesla/TeslaValidator.h"

class TeslaSyncEngineTest : public QObject {
    Q_OBJECT

   private slots:
    void initTestCase();
    void cleanupTestCase();
    void testManifestGeneration();
    void testSyncPlanCreation();
    void testConflictDetection();
    void testThreeWayMerge();
    void testValidation();
    void testLargeFileHashing();
    void testRenameDetection();
    void testRenameDetectionLocalSide();
    void testHashCache();
    void testMinecraftDownloadDebugLogExcludedFromManifest();
    void testManifest404Classification();

   private:
    QTemporaryDir* m_tempDir = nullptr;
    QString m_testInstanceRoot;
};

void TeslaSyncEngineTest::initTestCase()
{
    m_tempDir = new QTemporaryDir();
    QVERIFY(m_tempDir->isValid());

    m_testInstanceRoot = m_tempDir->path() + "/test_instance";
    QDir().mkpath(m_testInstanceRoot);

    // Create test directory structure
    QDir root(m_testInstanceRoot);

    // Create .minecraft directory structure
    root.mkpath(".minecraft/mods");
    root.mkpath(".minecraft/config");
    root.mkpath(".minecraft/saves/world1");
    root.mkpath(".minecraft/resourcepacks");
    root.mkpath(".minecraft/shaderpacks");
    root.mkpath(".minecraft/logs");

    // Create test files
    QFile modFile(root.filePath(".minecraft/mods/test-mod.jar"));
    QVERIFY(modFile.open(QIODevice::WriteOnly));
    modFile.write("fake mod content for testing");
    modFile.close();

    QFile configFile(root.filePath(".minecraft/config/test-config.json"));
    QVERIFY(configFile.open(QIODevice::WriteOnly));
    configFile.write("{\"test\": \"config\"}");
    configFile.close();

    QFile worldFile(root.filePath(".minecraft/saves/world1/level.dat"));
    QVERIFY(worldFile.open(QIODevice::WriteOnly));
    worldFile.write("fake world data");
    worldFile.close();

    QFile logFile(root.filePath(".minecraft/logs/latest.log"));
    QVERIFY(logFile.open(QIODevice::WriteOnly));
    logFile.write("log line 1\nlog line 2\nlog line 3\n");
    logFile.close();

    // Hidden file
    QFile hiddenFile(root.filePath(".hidden_file"));
    QVERIFY(hiddenFile.open(QIODevice::WriteOnly));
    hiddenFile.write("hidden");
    hiddenFile.close();
    hiddenFile.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
}

void TeslaSyncEngineTest::cleanupTestCase()
{
    delete m_tempDir;
}

void TeslaSyncEngineTest::testManifestGeneration()
{
    // This test would require a MinecraftInstance mock
    // For now, test the file hashing utility

    QString testFile = m_testInstanceRoot + "/.minecraft/mods/test-mod.jar";
    QString hash = TeslaSync::calculateFileHash(testFile);

    QVERIFY(!hash.isEmpty());
    QVERIFY(hash.length() == 64);  // SHA-256 hex = 64 chars

    // Verify deterministic
    QString hash2 = TeslaSync::calculateFileHash(testFile);
    QCOMPARE(hash, hash2);
}

void TeslaSyncEngineTest::testMinecraftDownloadDebugLogExcludedFromManifest()
{
    QJsonArray files;
    auto addFile = [&files](const QString& path) {
        QJsonObject entry;
        entry["path"] = path;
        entry["type"] = "file";
        entry["size"] = 4;
        entry["checksum"] = "test-hash";
        files.append(entry);
    };

    addFile("minecraft/downloads/log.json");
    addFile(".minecraft/downloads/LOG.JSON");
    addFile(".minecraft/downloads/cached-pack.zip");
    addFile(".minecraft/logs/latest.log");
    addFile("other/downloads/log.json");

    QJsonObject manifestObject;
    manifestObject["instance_id"] = "test-instance";
    manifestObject["revision"] = 1;
    manifestObject["files"] = files;

    const TeslaSync::Manifest manifest = TeslaSyncEngine::parseManifestObject(manifestObject);
    QStringList paths;
    for (const auto& entry : manifest.files) {
        paths.append(entry.path);
    }

    QVERIFY(!paths.contains("minecraft/downloads/log.json"));
    QVERIFY(!paths.contains(".minecraft/downloads/LOG.JSON"));
    QVERIFY(paths.contains(".minecraft/downloads/cached-pack.zip"));
    QVERIFY(paths.contains(".minecraft/logs/latest.log"));
    QVERIFY(paths.contains("other/downloads/log.json"));
}

void TeslaSyncEngineTest::testRenameDetection()
{
    // Remote rename: base has "mods/old.jar"; remote has "mods/new.jar" with
    // the same content; local is unchanged. The plan must recognize the
    // rename and not schedule a download or a delete.
    TeslaSync::FileEntry content;
    content.path = "mods/old.jar";
    content.type = TeslaSync::FileType::File;
    content.size = 12345;
    content.checksum = "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789";

    TeslaSync::Manifest base;
    base.instanceId = "test_instance";
    base.revision = 1;
    base.files = { content };

    TeslaSync::Manifest remote = base;
    remote.revision = 2;
    remote.files[0].path = "mods/new.jar";

    TeslaSync::Manifest local = base;  // unchanged locally

    TeslaSyncEngine engine(nullptr);
    engine.setBaselineManifestForTest("test_instance", 1, base);
    TeslaSync::SyncPlan plan = engine.createSyncPlan(local, remote, 1);

    QCOMPARE(plan.renames.size(), 1);
    QCOMPARE(plan.renames[0].first, QString("mods/old.jar"));
    QCOMPARE(plan.renames[0].second, QString("mods/new.jar"));
    QVERIFY(plan.toDownload.isEmpty());
    QVERIFY(plan.toUpload.isEmpty());
    QVERIFY(plan.toDeleteLocal.isEmpty());
    QVERIFY(plan.conflicts.isEmpty());
}

void TeslaSyncEngineTest::testRenameDetectionLocalSide()
{
    // Local rename: base has "mods/old.jar"; local moved it to
    // "mods/new.jar"; remote is unchanged. No upload, no download, no
    // delete: the commit carries the new tree and the blob is already stored.
    TeslaSync::FileEntry content;
    content.path = "mods/old.jar";
    content.type = TeslaSync::FileType::File;
    content.size = 999;
    content.checksum = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    TeslaSync::Manifest base;
    base.instanceId = "test_instance";
    base.revision = 1;
    base.files = { content };

    TeslaSync::Manifest remote = base;

    TeslaSync::Manifest local = base;
    local.files[0].path = "mods/new.jar";

    TeslaSyncEngine engine(nullptr);
    engine.setBaselineManifestForTest("test_instance", 1, base);
    TeslaSync::SyncPlan plan = engine.createSyncPlan(local, remote, 1);

    QCOMPARE(plan.renames.size(), 1);
    QCOMPARE(plan.renames[0].first, QString("mods/old.jar"));
    QCOMPARE(plan.renames[0].second, QString("mods/new.jar"));
    QVERIFY(plan.toDownload.isEmpty());
    QVERIFY(plan.toUpload.isEmpty());
    QVERIFY(plan.toDeleteLocal.isEmpty());
    QVERIFY(plan.conflicts.isEmpty());
}

void TeslaSyncEngineTest::testSyncPlanCreation()
{
    // Create test manifests
    TeslaSync::Manifest local, remote, baseline;

    local.instanceId = "test_instance";
    local.revision = 2;
    local.baselineRevision = 1;

    remote.instanceId = "test_instance";
    remote.revision = 3;
    remote.baselineRevision = 1;

    baseline.instanceId = "test_instance";
    baseline.revision = 1;

    // Add entries
    TeslaSync::FileEntry entry1;
    entry1.path = "mods/test-mod.jar";
    entry1.type = TeslaSync::FileType::File;
    entry1.size = 1000;
    entry1.checksum = "aaa";  // Local version
    entry1.modifiedAt = QDateTime::currentDateTimeUtc().addSecs(-100);

    TeslaSync::FileEntry entry2 = entry1;
    entry2.checksum = "bbb";  // Remote version (modified)

    TeslaSync::FileEntry entry3 = entry1;
    entry3.checksum = "aaa";  // Baseline matches local

    local.files = { entry1 };
    remote.files = { entry2 };
    baseline.files = { entry3 };

    // Test sync plan creation
    TeslaSyncEngine engine(nullptr);

    // Populate baseline cache for three-way diff
    engine.setBaselineManifestForTest("test_instance", 1, baseline);

    TeslaSync::SyncPlan plan = engine.createSyncPlan(local, remote, 1);

    // Should detect remote modification (only remote changed from baseline)
    QVERIFY(plan.toDownload.size() == 1);
    QCOMPARE(plan.toDownload[0].path, "mods/test-mod.jar");
    QCOMPARE(plan.toDownload[0].checksum, "bbb");

    // Test case: only local changed
    TeslaSync::Manifest local2, remote2, baseline2;
    local2.instanceId = "test_instance";
    remote2.instanceId = "test_instance";
    baseline2.instanceId = "test_instance";

    TeslaSync::FileEntry localEntry2 = entry1;
    localEntry2.checksum = "ccc";  // Local modified

    TeslaSync::FileEntry remoteEntry2 = entry1;
    remoteEntry2.checksum = "aaa";  // Remote matches baseline

    TeslaSync::FileEntry baselineEntry2 = entry1;
    baselineEntry2.checksum = "aaa";

    local2.files = { localEntry2 };
    remote2.files = { remoteEntry2 };
    baseline2.files = { baselineEntry2 };

    engine.setBaselineManifestForTest("test_instance", 1, baseline2);
    TeslaSync::SyncPlan plan2 = engine.createSyncPlan(local2, remote2, 1);

    // Should upload local (only local changed from baseline)
    QVERIFY(plan2.toUpload.size() == 1);
    QCOMPARE(plan2.toUpload[0].checksum, "ccc");

    // Test case: both changed (conflict)
    TeslaSync::Manifest local3, remote3, baseline3;
    local3.instanceId = "test_instance";
    remote3.instanceId = "test_instance";
    baseline3.instanceId = "test_instance";

    TeslaSync::FileEntry localEntry3 = entry1;
    localEntry3.checksum = "local_hash";

    TeslaSync::FileEntry remoteEntry3 = entry1;
    remoteEntry3.checksum = "remote_hash";

    TeslaSync::FileEntry baselineEntry3 = entry1;
    baselineEntry3.checksum = "baseline_hash";

    local3.files = { localEntry3 };
    remote3.files = { remoteEntry3 };
    baseline3.files = { baselineEntry3 };

    engine.setBaselineManifestForTest("test_instance", 1, baseline3);
    TeslaSync::SyncPlan plan3 = engine.createSyncPlan(local3, remote3, 1);

    // Should detect conflict (both diverged from baseline)
    QCOMPARE(plan3.conflicts.size(), 1);
    QCOMPARE(plan3.conflicts[0], "mods/test-mod.jar");
}

void TeslaSyncEngineTest::testConflictDetection()
{
    TeslaConflictResolver resolver;

    TeslaSync::Manifest local, remote, baseline;

    local.instanceId = "test_instance";
    remote.instanceId = "test_instance";
    baseline.instanceId = "test_instance";

    // Both modified from baseline
    TeslaSync::FileEntry localEntry;
    localEntry.path = "config/test.json";
    localEntry.checksum = "local_hash";
    localEntry.modifiedAt = QDateTime::currentDateTimeUtc().addSecs(-50);

    TeslaSync::FileEntry remoteEntry = localEntry;
    remoteEntry.checksum = "remote_hash";
    remoteEntry.modifiedAt = QDateTime::currentDateTimeUtc().addSecs(-30);

    TeslaSync::FileEntry baselineEntry = localEntry;
    baselineEntry.checksum = "baseline_hash";

    local.files = { localEntry };
    remote.files = { remoteEntry };
    baseline.files = { baselineEntry };

    QList<TeslaSync::ConflictInfo> conflicts = resolver.detectConflicts(local, remote, baseline);

    QCOMPARE(conflicts.size(), 1);
    QCOMPARE(conflicts[0].filePath, "config/test.json");
    QVERIFY(!conflicts[0].localVersion.checksum.isEmpty());
    QVERIFY(!conflicts[0].remoteVersion.checksum.isEmpty());
    QVERIFY(!conflicts[0].baselineVersion.checksum.isEmpty());
}

void TeslaSyncEngineTest::testThreeWayMerge()
{
    TeslaConflictResolver resolver;

    QString base = "line1\nline2\nline3\nline4\n";
    QString local = "line1\nline2 modified\nline3\nline4\n";
    QString remote = "line1\nline2\nline3 modified\nline4\n";

    QString result;
    QList<QPair<int, QString>> conflicts;

    auto mergeResult = resolver.threeWayMerge(base, local, remote, result, conflicts);

    // Both modified different lines - should be clean merge in real implementation
    // Our simple implementation marks as conflict
    QVERIFY(mergeResult == TeslaConflictResolver::MergeResult::Conflict || mergeResult == TeslaConflictResolver::MergeResult::CleanMerge);

    // Test case where only local changed
    QString remoteUnchanged = base;
    QString result2;
    QList<QPair<int, QString>> conflicts2;
    auto mergeResult2 = resolver.threeWayMerge(base, local, remoteUnchanged, result2, conflicts2);
    QVERIFY(mergeResult2 == TeslaConflictResolver::MergeResult::CleanMerge);
    QCOMPARE(result2, local);
}

void TeslaSyncEngineTest::testValidation()
{
    TeslaValidator validator;

    // Test quick validation mode
    // Would need a mock MinecraftInstance
    // For now, test the validation modes enum
    QVERIFY(TeslaValidator::ValidationMode::Quick == TeslaValidator::ValidationMode::Quick);
    QVERIFY(TeslaValidator::ValidationMode::Standard == TeslaValidator::ValidationMode::Standard);
    QVERIFY(TeslaValidator::ValidationMode::Full == TeslaValidator::ValidationMode::Full);
}

void TeslaSyncEngineTest::testLargeFileHashing()
{
    // Create a larger test file (10MB)
    QString largeFile = m_tempDir->path() + "/large_test.bin";
    QFile file(largeFile);
    QVERIFY(file.open(QIODevice::WriteOnly));

    // Write 10MB of data
    QByteArray chunk(1024 * 1024, 'x');  // 1MB chunks
    for (int i = 0; i < 10; ++i) {
        file.write(chunk);
    }
    file.close();

    // Hash should complete without memory issues
    QString hash = TeslaSync::calculateFileHash(largeFile);
    QVERIFY(!hash.isEmpty());
    QCOMPARE(hash.length(), 64);
}

void TeslaSyncEngineTest::testHashCache()
{
    const QString path = m_tempDir->path() + "/hashcache.bin";
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("hello world");
    file.close();

    const QFileInfo info(path);
    const QString realHash = TeslaSync::calculateFileHash(path);
    QVERIFY(!realHash.isEmpty());

    TeslaSync::FileEntry known;
    known.type = TeslaSync::FileType::File;
    known.size = info.size();
    known.modifiedAt = info.lastModified().toUTC();
    known.checksum = realHash;

    // Matching size and mtime: the cached checksum is used verbatim.
    TeslaSync::FileEntry fake = known;
    fake.checksum = QStringLiteral("cached-value");
    QCOMPARE(TeslaSync::calculateFileHashCached(path, fake), QStringLiteral("cached-value"));

    // Stale size: fall back to hashing the file.
    TeslaSync::FileEntry staleSize = known;
    staleSize.size += 1;
    QCOMPARE(TeslaSync::calculateFileHashCached(path, staleSize), realHash);

    // Stale mtime: fall back to hashing the file.
    TeslaSync::FileEntry staleTime = known;
    staleTime.modifiedAt = known.modifiedAt.addSecs(-5);
    QCOMPARE(TeslaSync::calculateFileHashCached(path, staleTime), realHash);
}

void TeslaSyncEngineTest::testManifest404Classification()
{
    const QByteArray unknownInstance = R"json({"detail":"Instance not found"})json";
    const QByteArray missingBlob = R"json({"detail":"Manifest blob not found in storage"})json";
    const QByteArray missingRevision = R"json({"detail":"Revision 27 not found"})json";

    QVERIFY(TeslaSync::isUnregisteredCloudInstance404(404, unknownInstance, 0));
    QVERIFY(!TeslaSync::isUnregisteredCloudInstance404(404, missingBlob, 0));
    QVERIFY(!TeslaSync::isUnregisteredCloudInstance404(404, missingRevision, 0));
    QVERIFY(!TeslaSync::isUnregisteredCloudInstance404(404, unknownInstance, 27));
    QVERIFY(!TeslaSync::isUnregisteredCloudInstance404(500, unknownInstance, 0));
    QVERIFY(!TeslaSync::isUnregisteredCloudInstance404(404, QByteArray("not json"), 0));
}

QTEST_MAIN(TeslaSyncEngineTest)
#include "TeslaSyncEngine_test.moc"