#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include "Json.h"

#include <minecraft/MojangVersionFormat.h>

class MojangVersionFormatTest : public QObject {
    Q_OBJECT

   private slots:
    void test_Through_Simple()
    {
        auto doc = Json::requireDocument(QFINDTESTDATA("testdata/Libraries/1.9-simple.json"));
        QVERIFY2(doc, doc.has_value() ? "" : qPrintable(doc.error()));

        auto vfile = MojangVersionFormat::versionFileFromJson(doc.value(), "1.9-simple.json");
        QVERIFY2(vfile, vfile.has_value() ? "" : qPrintable(vfile.error()));

        auto doc2 = MojangVersionFormat::versionFileToJson(vfile.value());
        auto wr = Json::write(doc2, "1.9-simple-passthorugh.json");
        QVERIFY2(wr, wr.has_value() ? "" : qPrintable(wr.error()));

        QCOMPARE(doc->toJson(), doc2.toJson());
    }

    void test_Through()
    {
        auto doc = Json::requireDocument(QFINDTESTDATA("testdata/Libraries/1.9.json"));
        QVERIFY2(doc, doc.has_value() ? "" : qPrintable(doc.error()));

        auto vfile = MojangVersionFormat::versionFileFromJson(doc.value(), "1.9.json");
        QVERIFY2(vfile, vfile.has_value() ? "" : qPrintable(vfile.error()));

        auto doc2 = MojangVersionFormat::versionFileToJson(vfile.value());
        auto wr = Json::write(doc2, "1.9-passthorugh.json");
        QVERIFY2(wr, wr.has_value() ? "" : qPrintable(wr.error()));

        QCOMPARE(doc->toJson(), doc2.toJson());
    }

    void test_ModernArgumentsProduceAuthPlaceholders()
    {
        // Mirrors the shape of 1.13+ Mojang version JSON: auth arguments live
        // in `arguments.game` instead of the legacy `minecraftArguments` string.
        const QByteArray json = R"({
            "id": "26.3",
            "type": "release",
            "mainClass": "net.minecraft.client.main.Main",
            "arguments": {
                "game": [
                    "--username", "${auth_player_name}",
                    "--version", "${version_name}",
                    "--gameDir", "${game_directory}",
                    "--uuid", "${auth_uuid}",
                    "--accessToken", "${auth_access_token}",
                    "--clientId", "${clientid}",
                    "--xuid", "${auth_xuid}",
                    "--userType", "${user_type}",
                    "--versionType", "${version_type}",
                    { "rules": [ { "action": "allow", "features": { "is_demo_user": true } } ], "value": "--demo" },
                    { "rules": [ { "action": "allow", "features": { "has_custom_resolution": true } } ],
                      "value": [ "--width", "${resolution_width}", "--height", "${resolution_height}" ] }
                ]
            }
        })";

        auto doc = QJsonDocument::fromJson(json);
        QVERIFY(!doc.isNull());

        auto vfile = MojangVersionFormat::versionFileFromJson(doc, "26.3.json");
        QVERIFY2(vfile, vfile.has_value() ? "" : qPrintable(vfile.error()));

        const QString args = vfile.value()->minecraftArguments;
        QVERIFY2(args.contains("--username ${auth_player_name}"), qPrintable(args));
        QVERIFY2(args.contains("--uuid ${auth_uuid}"), qPrintable(args));
        QVERIFY2(args.contains("--accessToken ${auth_access_token}"), qPrintable(args));
        QVERIFY2(args.contains("--userType ${user_type}"), qPrintable(args));

        // Feature-gated entries are handled by the launcher, not baked in here.
        QVERIFY2(!args.contains("--demo"), qPrintable(args));
        QVERIFY2(!args.contains("--width"), qPrintable(args));

        // The launcher cannot fill these tokens, so they must not leak through.
        QVERIFY2(!args.contains("${clientid}"), qPrintable(args));
        QVERIFY2(!args.contains("${auth_xuid}"), qPrintable(args));
    }

    void test_LegacyMinecraftArgumentsStillUsed()
    {
        const QByteArray json = R"({
            "id": "1.6.4",
            "type": "release",
            "mainClass": "net.minecraft.client.main.Main",
            "minecraftArguments": "--username ${auth_player_name} --uuid ${auth_uuid}"
        })";

        auto doc = QJsonDocument::fromJson(json);
        QVERIFY(!doc.isNull());

        auto vfile = MojangVersionFormat::versionFileFromJson(doc, "1.6.4.json");
        QVERIFY2(vfile, vfile.has_value() ? "" : qPrintable(vfile.error()));
        QCOMPARE(vfile.value()->minecraftArguments, QString("--username ${auth_player_name} --uuid ${auth_uuid}"));
    }
};

QTEST_GUILESS_MAIN(MojangVersionFormatTest)

#include "MojangVersionFormat_test.moc"
