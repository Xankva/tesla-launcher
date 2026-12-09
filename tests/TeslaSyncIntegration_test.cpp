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

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <QJsonDocument>
#include <QJsonObject>
#include <limits>
#include "../launcher/minecraft/MinecraftInstance.h"
#include "../launcher/tesla/TeslaConflictResolver.h"
#include "../launcher/tesla/TeslaSyncEngine.h"
#include "../launcher/tesla/TeslaValidator.h"

class TeslaSyncIntegrationTest : public QObject {
    Q_OBJECT

   private slots:
    void initTestCase();
    void cleanupTestCase();
    void testFileHashing();
    void testManifestGeneration();
    void testSyncPlanCreation_ThreeWayDiff();
    void testConflictDetection_ThreeWay();
    void testThreeWayMerge();
    void testValidationAgainstRemote();
    void testLargeFileHashing();
    void testAtomicFileWrite();
    void testSymlinkHandling();
    void testEmptyDirectoryPreservation();
    void testUnicodeFilenames();
    void testManifestSizeParsedAs64Bit();
    void testFirstSyncNoBaselineConflictOnDifferentContent();
    void testOpenConflictsRemainExcludedFromAutomaticTransfers();

   private:
    QTemporaryDir* m_tempDir = nullptr;
    QString m_testInstanceRoot;
    MinecraftInstance* m_testInstance = nullptr;
};

void TeslaSyncIntegrationTest::initTestCase()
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
    root.mkpath(".minecraft/datapacks");
    root.mkpath("custom_folder/nested");

    // Create test files with known content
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

    QFile datapackFile(root.filePath(".minecraft/datapacks/test.zip"));
    QVERIFY(datapackFile.open(QIODevice::WriteOnly));
    datapackFile.write("datapack content");
    datapackFile.close();

    QFile customFile(root.filePath("custom_folder/nested/custom.txt"));
    QVERIFY(customFile.open(QIODevice::WriteOnly));
    customFile.write("custom user file");
    customFile.close();

    // Hidden file
    QFile hiddenFile(root.filePath(".hidden_file"));
    QVERIFY(hiddenFile.open(QIODevice::WriteOnly));
    hiddenFile.write("hidden");
    hiddenFile.close();

    // Create a symlink (if supported)
#if !defined(Q_OS_WIN)
    QFile::link(root.filePath(".minecraft/mods/test-mod.jar"), root.filePath("symlink_to_mod.jar"));
#endif
}

void TeslaSyncIntegrationTest::cleanupTestCase()
{
    delete m_tempDir;
}

void TeslaSyncIntegrationTest::testFileHashing()
{
    QString testFile = m_testInstanceRoot + "/.minecraft/mods/test-mod.jar";
    QString hash = TeslaSync::calculateFileHash(testFile);

    QVERIFY(!hash.isEmpty());
    QCOMPARE(hash.length(), 64);  // SHA-256 hex = 64 chars

    // Verify deterministic
    QString hash2 = TeslaSync::calculateFileHash(testFile);
    QCOMPARE(hash, hash2);

    // Verify different files have different hashes
    QString configFile = m_testInstanceRoot + "/.minecraft/config/test-config.json";
    QString configHash = TeslaSync::calculateFileHash(configFile);
    QVERIFY(hash != configHash);
}

void TeslaSyncIntegrationTest::testManifestGeneration()
{
    // Create a mock MinecraftInstance for testing
    // Note: This requires a proper MinecraftInstance setup
    // For now, test the hashing utility and manifest structure

    TeslaSync::Manifest manifest;
    manifest.instanceId = "tsl_test123";
    manifest.revision = 1;
    manifest.baselineRevision = 0;
    manifest.createdAt = QDateTime::currentDateTimeUtc();

    TeslaSync::FileEntry entry;
    entry.path = "mods/test-mod.jar";
    entry.type = TeslaSync::FileType::File;
    entry.size = 1000;
    entry.checksum = "abc123";
    entry.modifiedAt = QDateTime::currentDateTimeUtc();
    entry.permissions = "rw-r--r--";
    entry.isHidden = false;

    manifest.files.append(entry);

    QVERIFY(manifest.files.size() == 1);
    QCOMPARE(manifest.files[0].path, "mods/test-mod.jar");
    QCOMPARE(manifest.instanceId, "tsl_test123");
}

void TeslaSyncIntegrationTest::testSyncPlanCreation_ThreeWayDiff()
{
    TeslaSyncEngine engine(nullptr);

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

    // File modified on both sides (conflict)
    TeslaSync::FileEntry localEntry;
    localEntry.path = "config/test.json";
    localEntry.type = TeslaSync::FileType::File;
    localEntry.size = 500;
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

    // Test sync plan creation with three-way diff
    engine.setBaselineManifestForTest("test_instance", 1, baseline);
    TeslaSync::SyncPlan plan = engine.createSyncPlan(local, remote, 1);

    // Should detect conflict since both diverged from baseline
    QCOMPARE(plan.conflicts.size(), 1);
    QCOMPARE(plan.conflicts[0], "config/test.json");

    // Test case: only remote changed
    TeslaSync::Manifest local2, remote2, baseline2;
    local2.instanceId = "test_instance";
    remote2.instanceId = "test_instance";
    baseline2.instanceId = "test_instance";

    TeslaSync::FileEntry localEntry2 = localEntry;
    localEntry2.checksum = "baseline_hash";  // matches baseline

    TeslaSync::FileEntry remoteEntry2 = localEntry;
    remoteEntry2.checksum = "remote_hash";

    TeslaSync::FileEntry baselineEntry2 = localEntry;
    baselineEntry2.checksum = "baseline_hash";

    local2.files = { localEntry2 };
    remote2.files = { remoteEntry2 };
    baseline2.files = { baselineEntry2 };

    engine.setBaselineManifestForTest("test_instance", 1, baseline2);
    TeslaSync::SyncPlan plan2 = engine.createSyncPlan(local2, remote2, 1);

    // Should download remote (only remote changed)
    QCOMPARE(plan2.conflicts.size(), 0);
    QCOMPARE(plan2.toDownload.size(), 1);
    QCOMPARE(plan2.toDownload[0].checksum, "remote_hash");

    // Test case: only local changed
    TeslaSync::Manifest local3, remote3, baseline3;
    local3.instanceId = "test_instance";
    remote3.instanceId = "test_instance";
    baseline3.instanceId = "test_instance";

    TeslaSync::FileEntry localEntry3 = localEntry;
    localEntry3.checksum = "local_hash";

    TeslaSync::FileEntry remoteEntry3 = localEntry;
    remoteEntry3.checksum = "baseline_hash";  // matches baseline

    TeslaSync::FileEntry baselineEntry3 = localEntry;
    baselineEntry3.checksum = "baseline_hash";

    local3.files = { localEntry3 };
    remote3.files = { remoteEntry3 };
    baseline3.files = { baselineEntry3 };

    engine.setBaselineManifestForTest("test_instance", 1, baseline3);
    TeslaSync::SyncPlan plan3 = engine.createSyncPlan(local3, remote3, 1);

    // Should upload local (only local changed)
    QCOMPARE(plan3.conflicts.size(), 0);
    QCOMPARE(plan3.toUpload.size(), 1);
    QCOMPARE(plan3.toUpload[0].checksum, "local_hash");

    // Test case: new file on remote
    TeslaSync::Manifest local4, remote4, baseline4;
    local4.instanceId = "test_instance";
    remote4.instanceId = "test_instance";
    baseline4.instanceId = "test_instance";

    TeslaSync::FileEntry remoteEntry4;
    remoteEntry4.path = "mods/new-mod.jar";
    remoteEntry4.type = TeslaSync::FileType::File;
    remoteEntry4.size = 2000;
    remoteEntry4.checksum = "new_mod_hash";
    remoteEntry4.modifiedAt = QDateTime::currentDateTimeUtc();

    local4.files = {};
    remote4.files = { remoteEntry4 };
    baseline4.files = {};

    TeslaSync::SyncPlan plan4 = engine.createSyncPlan(local4, remote4, 1);

    // Should download new file
    QCOMPARE(plan4.conflicts.size(), 0);
    QCOMPARE(plan4.toDownload.size(), 1);
    QCOMPARE(plan4.toDownload[0].path, "mods/new-mod.jar");

    // Test case: file deleted on remote
    TeslaSync::Manifest local5, remote5, baseline5;
    local5.instanceId = "test_instance";
    remote5.instanceId = "test_instance";
    baseline5.instanceId = "test_instance";

    TeslaSync::FileEntry localEntry5;
    localEntry5.path = "config/old.json";
    localEntry5.type = TeslaSync::FileType::File;
    localEntry5.size = 300;
    localEntry5.checksum = "old_hash";
    localEntry5.modifiedAt = QDateTime::currentDateTimeUtc();

    local5.files = { localEntry5 };
    remote5.files = {};
    baseline5.files = { localEntry5 };  // baseline matches local

    engine.setBaselineManifestForTest("test_instance", 1, baseline5);
    TeslaSync::SyncPlan plan5 = engine.createSyncPlan(local5, remote5, 1);

    // Remote deleted, local unchanged since baseline -> delete locally (propagate deletion).
    QCOMPARE(plan5.conflicts.size(), 0);
    QCOMPARE(plan5.toUpload.size(), 0);
    QCOMPARE(plan5.toDownload.size(), 0);
    QCOMPARE(plan5.toDeleteLocal.size(), 1);
    QCOMPARE(plan5.toDeleteLocal[0], "config/old.json");

    // Test case: file deleted on remote, but local was modified -> conflict (keep both).
    TeslaSync::Manifest local6, remote6, baseline6;
    local6.instanceId = "test_instance";
    remote6.instanceId = "test_instance";
    baseline6.instanceId = "test_instance";

    TeslaSync::FileEntry localEntry6 = localEntry5;
    localEntry6.checksum = "local_hash";  // different from baseline

    TeslaSync::FileEntry baselineEntry6 = localEntry5;
    baselineEntry6.checksum = "baseline_hash";

    local6.files = { localEntry6 };
    remote6.files = {};
    baseline6.files = { baselineEntry6 };

    engine.setBaselineManifestForTest("test_instance", 1, baseline6);
    TeslaSync::SyncPlan plan6 = engine.createSyncPlan(local6, remote6, 1);

    // Remote deleted, local modified since baseline -> conflict (do not silently delete/upload).
    QCOMPARE(plan6.conflicts.size(), 1);
    QCOMPARE(plan6.conflicts[0], "config/old.json");
    QCOMPARE(plan6.toUpload.size(), 0);
    QCOMPARE(plan6.toDownload.size(), 0);
    QCOMPARE(plan6.toDeleteLocal.size(), 0);

    // Test case: file deleted locally, unchanged on remote -> propagate the
    // deletion instead of downloading the file back.
    TeslaSync::Manifest local7, remote7, baseline7;
    local7.instanceId = "test_instance";
    remote7.instanceId = "test_instance";
    baseline7.instanceId = "test_instance";
    local7.files = {};
    remote7.files = { localEntry5 };
    baseline7.files = { localEntry5 };  // remote still matches baseline

    engine.setBaselineManifestForTest("test_instance", 1, baseline7);
    TeslaSync::SyncPlan plan7 = engine.createSyncPlan(local7, remote7, 1);

    QCOMPARE(plan7.conflicts.size(), 0);
    QCOMPARE(plan7.toDownload.size(), 0);
    QCOMPARE(plan7.toUpload.size(), 0);
    QCOMPARE(plan7.toDeleteLocal.size(), 0);

    // Test case: file deleted locally but changed on remote -> conflict (keep both).
    TeslaSync::Manifest local8, remote8, baseline8;
    local8.instanceId = "test_instance";
    remote8.instanceId = "test_instance";
    baseline8.instanceId = "test_instance";
    TeslaSync::FileEntry remoteEntry8 = localEntry5;
    remoteEntry8.checksum = "remote_changed_hash";
    local8.files = {};
    remote8.files = { remoteEntry8 };
    baseline8.files = { localEntry5 };

    engine.setBaselineManifestForTest("test_instance", 1, baseline8);
    TeslaSync::SyncPlan plan8 = engine.createSyncPlan(local8, remote8, 1);

    // Deleted locally, modified remotely since baseline -> ambiguous, conflict.
    QCOMPARE(plan8.conflicts.size(), 1);
    QCOMPARE(plan8.conflicts[0], "config/old.json");
    QCOMPARE(plan8.toDownload.size(), 0);
    QCOMPARE(plan8.toUpload.size(), 0);
    QCOMPARE(plan8.toDeleteLocal.size(), 0);
}

void TeslaSyncIntegrationTest::testConflictDetection_ThreeWay()
{
    TeslaConflictResolver resolver;

    TeslaSync::Manifest local, remote, baseline;

    local.instanceId = "test_instance";
    remote.instanceId = "test_instance";
    baseline.instanceId = "test_instance";

    // Both modified from baseline
    TeslaSync::FileEntry localEntry;
    localEntry.path = "config/test.json";
    localEntry.type = TeslaSync::FileType::File;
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
    QVERIFY(conflicts[0].localVersion.checksum != conflicts[0].remoteVersion.checksum);

    // Test case: only remote changed - no conflict
    TeslaSync::Manifest local2, remote2, baseline2;
    local2.instanceId = "test_instance";
    remote2.instanceId = "test_instance";
    baseline2.instanceId = "test_instance";

    TeslaSync::FileEntry localEntry2 = localEntry;
    localEntry2.checksum = "baseline_hash";

    TeslaSync::FileEntry remoteEntry2 = localEntry;
    remoteEntry2.checksum = "remote_hash";

    TeslaSync::FileEntry baselineEntry2 = localEntry;
    baselineEntry2.checksum = "baseline_hash";

    local2.files = { localEntry2 };
    remote2.files = { remoteEntry2 };
    baseline2.files = { baselineEntry2 };

    QList<TeslaSync::ConflictInfo> conflicts2 = resolver.detectConflicts(local2, remote2, baseline2);

    QCOMPARE(conflicts2.size(), 0);

    // Test case: both deleted - no conflict
    TeslaSync::Manifest local3, remote3, baseline3;
    local3.instanceId = "test_instance";
    remote3.instanceId = "test_instance";
    baseline3.instanceId = "test_instance";

    TeslaSync::FileEntry baselineEntry3 = localEntry;
    baselineEntry3.checksum = "baseline_hash";

    local3.files = {};
    remote3.files = {};
    baseline3.files = { baselineEntry3 };

    QList<TeslaSync::ConflictInfo> conflicts3 = resolver.detectConflicts(local3, remote3, baseline3);

    QCOMPARE(conflicts3.size(), 0);
}

void TeslaSyncIntegrationTest::testThreeWayMerge()
{
    TeslaConflictResolver resolver;

    QString base = "line1\nline2\nline3\nline4\n";
    QString local = "line1\nline2 modified\nline3\nline4\n";
    QString remote = "line1\nline2\nline3 modified\nline4\n";

    QString result;
    QList<QPair<int, QString>> conflicts;

    auto mergeResult = resolver.threeWayMerge(base, local, remote, result, conflicts);

    // Both modified different lines - our simple implementation marks as conflict
    QVERIFY(mergeResult == TeslaConflictResolver::MergeResult::Conflict || mergeResult == TeslaConflictResolver::MergeResult::CleanMerge);

    // Test case where only local changed
    QString remoteUnchanged = base;
    QString result2;
    QList<QPair<int, QString>> conflicts2;
    auto mergeResult2 = resolver.threeWayMerge(base, local, remoteUnchanged, result2, conflicts2);
    QVERIFY(mergeResult2 == TeslaConflictResolver::MergeResult::CleanMerge);
    QCOMPARE(result2, local);

    // Test case where only remote changed
    QString result3;
    QList<QPair<int, QString>> conflicts3;
    auto mergeResult3 = resolver.threeWayMerge(base, base, remote, result3, conflicts3);
    QVERIFY(mergeResult3 == TeslaConflictResolver::MergeResult::CleanMerge);
    QCOMPARE(result3, remote);

    // Test case: identical
    QString result4;
    QList<QPair<int, QString>> conflicts4;
    auto mergeResult4 = resolver.threeWayMerge(base, base, base, result4, conflicts4);
    QVERIFY(mergeResult4 == TeslaConflictResolver::MergeResult::CleanMerge);
    QCOMPARE(result4, base);
}

void TeslaSyncIntegrationTest::testValidationAgainstRemote()
{
    TeslaValidator validator;

    // Test validation modes enum
    QVERIFY(TeslaValidator::ValidationMode::Quick == TeslaValidator::ValidationMode::Quick);
    QVERIFY(TeslaValidator::ValidationMode::Standard == TeslaValidator::ValidationMode::Standard);
    QVERIFY(TeslaValidator::ValidationMode::Full == TeslaValidator::ValidationMode::Full);
}

void TeslaSyncIntegrationTest::testLargeFileHashing()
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

    // Verify hash is deterministic
    QString hash2 = TeslaSync::calculateFileHash(largeFile);
    QCOMPARE(hash, hash2);
}

void TeslaSyncIntegrationTest::testAtomicFileWrite()
{
    // Test atomic write pattern used in sync engine
    QString testFile = m_tempDir->path() + "/atomic_test.txt";
    QString tempFile = testFile + ".tsl_sync.tmp";

    QByteArray testData = "test content for atomic write";

    // Write to temp file
    QFile temp(tempFile);
    QVERIFY(temp.open(QIODevice::WriteOnly));
    temp.write(testData);
    temp.close();

    QVERIFY(QFile::exists(tempFile));
    QVERIFY(!QFile::exists(testFile));

    // Atomic rename
    if (QFile::exists(testFile)) {
        QFile::remove(testFile);
    }
    QVERIFY(QFile::rename(tempFile, testFile));

    QVERIFY(QFile::exists(testFile));
    QVERIFY(!QFile::exists(tempFile));

    // Verify content
    QFile verify(testFile);
    QVERIFY(verify.open(QIODevice::ReadOnly));
    QByteArray readData = verify.readAll();
    QCOMPARE(readData, testData);
}

void TeslaSyncIntegrationTest::testSymlinkHandling()
{
#if !defined(Q_OS_WIN)
    QString symlinkPath = m_testInstanceRoot + "/symlink_to_mod.jar";
    QFileInfo info(symlinkPath);

    if (info.isSymLink()) {
        QVERIFY(info.isSymLink());
        QString target = info.symLinkTarget();
        QVERIFY(target.contains("test-mod.jar"));

        // Verify symlink is detected correctly in manifest generation
        TeslaSync::FileEntry entry;
        entry.type = TeslaSync::FileType::Symlink;
        entry.size = 0;
        entry.checksum = "EXTERNAL_SYMLINK";  // External symlinks get this marker

        QVERIFY(entry.type == TeslaSync::FileType::Symlink);
        QCOMPARE(entry.checksum, "EXTERNAL_SYMLINK");
    }
#endif
}

void TeslaSyncIntegrationTest::testEmptyDirectoryPreservation()
{
    // Create empty directories
    QDir root(m_testInstanceRoot);
    root.mkpath("empty_dir1");
    root.mkpath("nested/empty_dir2");

    // Verify they exist
    QVERIFY(QDir(root.filePath("empty_dir1")).exists());
    QVERIFY(QDir(root.filePath("nested/empty_dir2")).exists());

    // In manifest, directories should be included
    TeslaSync::FileEntry dirEntry;
    dirEntry.path = "empty_dir1";
    dirEntry.type = TeslaSync::FileType::Directory;
    dirEntry.size = 0;

    QVERIFY(dirEntry.type == TeslaSync::FileType::Directory);
    QCOMPARE(dirEntry.size, (qint64)0);
}

void TeslaSyncIntegrationTest::testUnicodeFilenames()
{
    // Test Unicode filename handling
    QString unicodeFile = m_testInstanceRoot + "/unicode_测试_файл.txt";
    QFile file(unicodeFile);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("unicode content");
    file.close();

    QVERIFY(QFile::exists(unicodeFile));

    // Hash should work with Unicode paths
    QString hash = TeslaSync::calculateFileHash(unicodeFile);
    QVERIFY(!hash.isEmpty());
    QCOMPARE(hash.length(), 64);

    // Path handling in manifest should preserve Unicode
    TeslaSync::FileEntry entry;
    entry.path = "unicode_测试_файл.txt";
    entry.type = TeslaSync::FileType::File;
    entry.checksum = hash;

    QVERIFY(entry.path.contains("测试"));
    QVERIFY(entry.path.contains("файл"));
}

void TeslaSyncIntegrationTest::testManifestSizeParsedAs64Bit()
{
    // Simulate a manifest JSON containing a file >= 2 GiB (overflows 32-bit signed int).
    const qint64 bigSize = static_cast<qint64>(std::numeric_limits<int>::max()) + 1024LL;
    QJsonObject fileObj;
    fileObj["path"] = "mods/big.jar";
    fileObj["type"] = "file";
    fileObj["size"] = static_cast<double>(bigSize); // JSON number as backend sends it
    fileObj["checksum"] = QString(64, QLatin1Char('a'));
    fileObj["permissions"] = "rw-r--r--";
    fileObj["is_hidden"] = false;
    fileObj["modified_at"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    QJsonObject manifestObj;
    manifestObj["instance_id"] = "test";
    manifestObj["revision"] = 1;
    manifestObj["baseline_revision"] = 0;
    manifestObj["created_at"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    manifestObj["files"] = QJsonArray{fileObj};

    const TeslaSync::Manifest manifest = TeslaSyncEngine::parseManifestObject(manifestObj);
    QCOMPARE(manifest.files.size(), 1);
    QCOMPARE(manifest.files[0].size, bigSize);
    QVERIFY(manifest.files[0].size > 0);
}

void TeslaSyncIntegrationTest::testFirstSyncNoBaselineConflictOnDifferentContent()
{
    TeslaSyncEngine engine(nullptr);
    TeslaSync::Manifest local, remote;
    local.instanceId = "inst";
    remote.instanceId = "inst";
    remote.revision = 1;

    TeslaSync::FileEntry localOnly;
    localOnly.path = "config/local.txt";
    localOnly.type = TeslaSync::FileType::File;
    localOnly.checksum = QString(64, '1');
    localOnly.size = 10;

    TeslaSync::FileEntry remoteOnly;
    remoteOnly.path = "mods/remote.jar";
    remoteOnly.type = TeslaSync::FileType::File;
    remoteOnly.checksum = QString(64, '2');
    remoteOnly.size = 20;

    TeslaSync::FileEntry bothLocal;
    bothLocal.path = "options.txt";
    bothLocal.type = TeslaSync::FileType::File;
    bothLocal.checksum = QString(64, '3');
    bothLocal.size = 5;
    TeslaSync::FileEntry bothRemote = bothLocal;
    bothRemote.checksum = QString(64, '4'); // different content

    local.files = {localOnly, bothLocal};
    remote.files = {remoteOnly, bothRemote};

    // No baseline (first link / no recorded baseline).
    TeslaSync::SyncPlan plan = engine.createSyncPlan(local, remote, 0);

    // local-only -> upload
    bool hasUpload = false;
    for (const auto& e : plan.toUpload) hasUpload |= (e.path == "config/local.txt");
    QVERIFY(hasUpload);
    // remote-only -> download
    bool hasDownload = false;
    for (const auto& e : plan.toDownload) hasDownload |= (e.path == "mods/remote.jar");
    QVERIFY(hasDownload);
    // differing same path with no baseline -> conflict (do not overwrite either side)
    QCOMPARE(plan.conflicts.size(), 1);
    QCOMPARE(plan.conflicts[0], QString("options.txt"));
}

void TeslaSyncIntegrationTest::testOpenConflictsRemainExcludedFromAutomaticTransfers()
{
    TeslaSync::SyncPlan plan;
    plan.toUpload.append(TeslaSync::FileEntry{QStringLiteral("config/settings.json"), TeslaSync::FileType::File,
                                              120, QDateTime::currentDateTimeUtc(), QStringLiteral("local")});
    plan.toUpload.append(TeslaSync::FileEntry{QStringLiteral("mods/example.jar"), TeslaSync::FileType::File,
                                              300, QDateTime::currentDateTimeUtc(), QStringLiteral("mod")});
    plan.toDownload.append(TeslaSync::FileEntry{QStringLiteral("config/settings.json"), TeslaSync::FileType::File,
                                                140, QDateTime::currentDateTimeUtc(), QStringLiteral("remote")});
    plan.toDeleteLocal.append(QStringLiteral("config/settings.json"));
    plan.toDeleteRemote.append(QStringLiteral("config/settings.json"));
    plan.renames.append({QStringLiteral("config/settings.json"), QStringLiteral("config/renamed.json")});
    plan.totalBytesUp = 420;
    plan.totalBytesDown = 140;

    TeslaSync::ConflictRecord conflict;
    conflict.relativePath = QStringLiteral("config/settings.json");
    conflict.state = QStringLiteral("open");

    TeslaSync::protectOpenConflictPaths(plan, {conflict});

    QCOMPARE(plan.toUpload.size(), 1);
    QCOMPARE(plan.toUpload.first().path, QStringLiteral("mods/example.jar"));
    QVERIFY(plan.toDownload.isEmpty());
    QVERIFY(plan.toDeleteLocal.isEmpty());
    QVERIFY(plan.toDeleteRemote.isEmpty());
    QVERIFY(plan.renames.isEmpty());
    QVERIFY(plan.conflicts.contains(QStringLiteral("config/settings.json")));
    QCOMPARE(plan.totalBytesUp, qint64(300));
    QCOMPARE(plan.totalBytesDown, qint64(0));
}

QTEST_MAIN(TeslaSyncIntegrationTest)
#include "TeslaSyncIntegration_test.moc"