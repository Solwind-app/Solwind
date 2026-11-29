// JSON plugins (core/JsonPlugin): what parse() refuses (unknown fields, paths instead of file names, no lower limit,
// an id that isn't its place), the keyboard description matching lights, and the fan interpreter against a fake hwmon
// folder: one mode file for all fans and one per fan, the lower limit, the hand-back, a manual mode left behind, the
// firmware taking the fans back, a DMI match, the driver found again.
#include "TestEnv.h"
#include "TestHost.h"
#include "core/JsonPlugin.h"

#include <QDir>
#include <QDirIterator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

using namespace Qt::StringLiterals;

namespace {
// An HP Victus-like driver (one mode file for both fans), as a JSON plugin
const QByteArray sharedFan = R"({
  "solwind": 1, "id": "Test/shared", "kind": "fan", "version": "1.0.0", "description": "test",
  "fan": {
    "trust": "writeTested", "testedBoards": ["8BBD", "8A44"],
    "match": { "dmi": { "board_name": ["8BBD", "8A44"] } },
    "hwmon": { "name": "hp" },
    "mode": { "file": "pwm1_enable", "manual": 1, "auto": 2 },
    "fans": [ { "name": "CPU Fan", "pwm": "pwm1" }, { "name": "GPU Fan", "pwm": "pwm2" } ],
    "pwmMax": 255, "minPercent": 42, "configId": "HP {board_name}", "conflicts": ["nbfc"],
    "firmwareTakesOver": true
  }
})";
// One mode file per fan
const QByteArray perFan = R"({
  "solwind": 1, "id": "Test/perfan", "kind": "fan", "version": "1.0.0",
  "fan": {
    "trust": "untested", "hwmon": { "name": "it87" },
    "mode": { "file": "pwm{n}_enable", "manual": 1, "auto": 2 },
    "fans": [ { "name": "Fan 1", "pwm": "pwm1" }, { "name": "Fan 2", "pwm": "pwm2" } ],
    "minPercent": 0, "temperature": "temp1_input"
  }
})";
}

class TstJsonPlugin : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> d;
    std::unique_ptr<TestHost> host;
    std::unique_ptr<JsonPlugin> spec;
    std::unique_ptr<FanPlugin> p;
    QString hw;

    QString root() const { return d->path(); }
    static QByteArray read(const QString &path)
    {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
    }
    int file(const QString &n) const { return read(hw + u'/' + n).toInt(); }
    static void put(const QString &path, const QByteArray &v) { FakeWorld::writeAt(path, v + "\n"); }
    void world(const QByteArray &name = "hp", const QByteArray &board = "8BBD")
    {
        d = std::make_unique<QTemporaryDir>();
        hw = root() + u"/sys/class/hwmon/hwmon5"_s;
        put(hw + u"/name"_s, name);
        for (const char *f : { "pwm1_enable", "pwm2_enable" }) put(hw + u'/' + QLatin1String(f), "2");
        put(hw + u"/pwm1"_s, "0");
        put(hw + u"/pwm2"_s, "0");
        put(hw + u"/temp1_input"_s, "47000");
        put(root() + u"/sys/class/hwmon/hwmon4/name"_s, "coretemp");
        put(root() + u"/sys/class/hwmon/hwmon4/temp1_input"_s, "51000");
        put(root() + u"/sys/class/dmi/id/board_name"_s, board);
        host = std::make_unique<TestHost>();
        host->p.sysRoot = root();
        host->p.nbfcRoot = root();
    }
    void load(const QByteArray &json, const QString &id)
    {
        QString why;
        spec = JsonPlugin::parse(json, id, &why);
        QVERIFY2(spec, qPrintable(why));
        p.reset(spec->createFan(*host, nullptr));
        QVERIFY(p);
        p->start();
    }
    QString wait(const std::function<void(FanPlugin::Done)> &call)
    {
        bool got = false;
        QString error;
        call([&](bool ok, const QString &e) { got = true; error = ok ? QString() : e; });
        for (int i = 0; i < 200 && !got; ++i) QTest::qWait(10);
        return got ? error : u"no answer"_s;
    }
    void percent(int fan, int pct, const QString &wanted = QString())
    {
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(fan, pct, dn); }), wanted);
    }
    static QString refused(const QByteArray &json, const QString &id = u"Test/x"_s)
    {
        QString why;
        auto j = JsonPlugin::parse(json, id, &why);
        return j ? u"accepted"_s : why;
    }

private slots:
    // ---------- what a file must say ----------
    void refusals()
    {
        QCOMPARE(refused("[1]"), u"not valid JSON (not an object)"_s);
        QCOMPARE(refused(R"({"solwind": 2, "id": "Test/x", "kind": "fan", "version": "1"})"),
                 u"\"solwind\" must be 1 (the schema this Solwind reads)"_s);
        QCOMPARE(refused(sharedFan, u"Other/name"_s), u"its id \"Test/shared\" isn't its place in the plugin folder (Other/name)"_s);
        QByteArray typo = sharedFan;
        typo.replace("\"pwmMax\"", "\"pwmMx\"");
        QCOMPARE(refused(typo, u"Test/shared"_s), u"fan: unknown field \"pwmMx\""_s);
        QByteArray path = sharedFan;
        path.replace("\"pwm\": \"pwm2\"", "\"pwm\": \"../../../dmi/id/x\"");
        QCOMPARE(refused(path, u"Test/shared"_s), u"fan.fans.pwm: \"../../../dmi/id/x\" is not a plain file name"_s);
        QByteArray notFan = sharedFan;
        notFan.replace("\"pwm\": \"pwm2\"", "\"pwm\": \"power1_cap\"");
        QCOMPARE(refused(notFan, u"Test/shared"_s), u"fan.fans: \"power1_cap\" is not a speed file (pwm<N> or fan<N>_target)"_s);
        QByteArray noFloor = sharedFan;
        noFloor.replace("\"minPercent\": 42, ", "");
        QCOMPARE(refused(noFloor, u"Test/shared"_s), u"fan: \"minPercent\" is missing"_s);
        QByteArray noTrust = sharedFan;
        noTrust.replace("\"trust\": \"writeTested\", \"testedBoards\": [\"8BBD\", \"8A44\"],", "");
        QCOMPARE(refused(noTrust, u"Test/shared"_s), u"fan: \"trust\" is missing"_s);
        QByteArray modeAsSpeed = sharedFan;
        modeAsSpeed.replace("\"pwm\": \"pwm2\"", "\"pwm\": \"pwm1_enable\"");
        QCOMPARE(refused(modeAsSpeed, u"Test/shared"_s), u"fan.fans: \"pwm1_enable\" is not a speed file (pwm<N> or fan<N>_target)"_s);
        // writeTested says on which boards; only writeTested does
        QByteArray noBoards = sharedFan;
        noBoards.replace(" \"testedBoards\": [\"8BBD\", \"8A44\"],", "");
        QCOMPARE(refused(noBoards, u"Test/shared"_s), u"fan: \"writeTested\" needs \"testedBoards\", the boards (board_name) it was tested on"_s);
        QByteArray boardsUntested = sharedFan;
        boardsUntested.replace("\"writeTested\"", "\"untested\"");
        QCOMPARE(refused(boardsUntested, u"Test/shared"_s), u"fan: \"testedBoards\" only goes with \"writeTested\""_s);
        QByteArray same = sharedFan;
        same.replace("\"auto\": 2", "\"auto\": 1");
        QCOMPARE(refused(same, u"Test/shared"_s), u"fan.mode: \"manual\" and \"auto\" must differ"_s);
        QCOMPARE(refused(R"({"solwind": 1, "id": "Test/x", "kind": "keyboard", "version": "1",
                            "keyboard": {"backend": "led-rgb", "lights": "named"}})"),
                 u"keyboard: \"name\" is missing"_s);
    }

    // The examples in docs/examples/plugins are valid (docs/PLUGINS.md shows them)
    void theDocsExamples()
    {
        QDirIterator it(QStringLiteral(EXAMPLES_DIR), { u"*.plugin.json"_s }, QDir::Files, QDirIterator::Subdirectories);
        int n = 0;
        while (it.hasNext()) {
            const QString f = it.next();
            QFile file(f);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QString why;
            const QString id = QDir(QStringLiteral(EXAMPLES_DIR)).relativeFilePath(f).chopped(12);
            QVERIFY2(JsonPlugin::parse(file.readAll(), id, &why), qPrintable(f + u": "_s + why));
            ++n;
        }
        QCOMPARE(n, 3);
    }

    // ---------- keyboard ----------
    void keyboardMatches()
    {
        QString why;
        auto j = JsonPlugin::parse(R"({"solwind": 1, "id": "Test/kbd", "kind": "keyboard", "version": "1.0.0",
            "keyboard": {"backend": "led-rgb", "lights": "single", "driver": "hp-wmi", "rgb": true,
                         "tested": ["hp-wmi"], "effectsTested": ["hp-wmi"], "atStart": "whenStaticAndOn"}})", u"Test/kbd"_s, &why);
        QVERIFY2(j, qPrintable(why));
        const QList<const KeyboardPlugin *> k = j->keyboardPlugins();
        QCOMPARE(k.size(), 1);
        KbdLight l{ u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"/sys/class/leds/hp::kbd_backlight"_s, {}, {}, {} };
        l.v.insert(u"multi_index"_s, u"red green blue"_s);
        l.v.insert(u"multi_intensity"_s, u"255 0 0"_s);
        l.v.insert(u"multi_max_intensity"_s, u"255 255 255"_s);
        l.x = { u"brightness"_s, u"multi_intensity"_s };
        KbdCandidates c;
        c.leds = { l };
        c.single = l;
        QCOMPARE(k[0]->match(c).size(), 1);
        QVERIFY(!k[0]->writable(k[0]->match(c)));                  // no write permission yet
        l.w = { u"brightness"_s, u"multi_intensity"_s };
        QVERIFY(k[0]->writable({ l }));
        QVERIFY(k[0]->effectsTested(u"hp-wmi"_s) && !k[0]->effectsTested(u"other"_s));
        QCOMPARE(k[0]->atStart(), KeyboardPlugin::AtStart::WhenStaticAndOn);
        c.single->driver = u"other"_s;                             // another driver's light: not this plugin's
        QVERIFY(k[0]->match(c).isEmpty());
    }

    // ---------- fans, one mode file ----------
    void sharedModeLikeHp()
    {
        world();
        load(sharedFan, u"Test/shared"_s);
        QCOMPARE(p->configId(), u"HP 8BBD"_s);
        QCOMPARE(p->trust(), FanPlugin::Trust::WriteTested);
        QCOMPARE(p->temp(), 51.0);                                 // "cpu": coretemp
        percent(0, 10);                                            // below the lower limit: 42% of 255 = 108
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(file(u"pwm1"_s), 108);
        QCOMPARE(file(u"pwm2"_s), 108);                            // on automatic next to a fixed one: follows it
        percent(1, 100);
        QCOMPARE(file(u"pwm1"_s), 108);
        QCOMPARE(file(u"pwm2"_s), 255);
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setAuto(-1, dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(p->handBackCommand(), (QStringList{ u"sh"_s, u"-c"_s, u"for f; do echo 2 > \"$f\"; done"_s, u"sh"_s,
                                                     hw + u"/pwm1_enable"_s }));
    }
    void refusesNextToNbfc()
    {
        world();
        put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(QCoreApplication::applicationPid()));
        load(sharedFan, u"Test/shared"_s);
        QVERIFY(p->readOnly());
        percent(0, 50, u"The NBFC service is running and drives these fans too. Stop it first: sudo nbfc stop"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    void noPermission()
    {
        world();
        QVERIFY(QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner));
        load(sharedFan, u"Test/shared"_s);
        QVERIFY(p->readOnly());
        percent(0, 50, u"Solwind can't write the fan speed: these files of the driver need a write permission: pwm1_enable, pwm1, pwm2"_s);
    }
    void leftoverManualGoesBack()
    {
        world();
        put(hw + u"/pwm1_enable"_s, "1");
        load(sharedFan, u"Test/shared"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // The firmware puts the fans back on automatic by itself: said once, and they are left to it
    void firmwareTakesOver()
    {
        world();
        load(sharedFan, u"Test/shared"_s);
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 60);
        QTest::qWait(50);
        QCOMPARE(back.count(), 0);
        put(hw + u"/pwm1_enable"_s, "2");                        // a power profile change, say
        QSignalSpy read(p.get(), &FanPlugin::statusRead);
        QVERIFY(read.wait(7000));
        QCOMPARE(back.count(), 1);
        QCOMPARE(back[0][0].toInt(), -1);
        QCOMPARE(back[0][1].toString(), u"The firmware took the fans back; Solwind leaves them to it"_s);
        QVERIFY(p->fans()[0].autoControl);
        QVERIFY(read.wait(7000));
        QCOMPARE(back.count(), 1);                                 // once
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    void dmiMatchAndDriverMoved()
    {
        world("hp", "9999");
        QString why;
        spec = JsonPlugin::parse(sharedFan, u"Test/shared"_s, &why);
        QVERIFY(spec);
        QVERIFY(!spec->createFan(*host, nullptr));                 // another board: no fan plugin from it
        world();
        load(sharedFan, u"Test/shared"_s);
        // the driver loaded again as another hwmon<n>
        const QString old = hw;
        hw = root() + u"/sys/class/hwmon/hwmon9"_s;
        QVERIFY(QDir().rename(old, hw));
        QSignalSpy read(p.get(), &FanPlugin::statusRead);
        QVERIFY(read.wait(7000));
        QVERIFY(p->running());
        percent(0, 70);
        QCOMPARE(file(u"pwm1"_s), 179);
    }

    // ---------- fans, one mode file each ----------
    void perFanModes()
    {
        world("it87");
        load(perFan, u"Test/perfan"_s);
        QCOMPARE(p->trust(), FanPlugin::Trust::Untested);
        QCOMPARE(p->configId(), u"Test/perfan"_s);
        QCOMPARE(p->temp(), 47.0);                                 // its own temp1_input
        percent(1, 0);                                             // no lower limit here
        QCOMPARE(file(u"pwm2_enable"_s), 1);
        QCOMPARE(file(u"pwm2"_s), 0);
        QCOMPARE(file(u"pwm1_enable"_s), 2);                       // the other one stays on automatic
        QVERIFY(p->fans()[0].autoControl && !p->fans()[1].autoControl);
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setAuto(1, dn); }), QString());
        QCOMPARE(file(u"pwm2_enable"_s), 2);
        QVERIFY(p->handBackCommand().isEmpty());              // untested: it never takes the fans over
        QByteArray tested = perFan;
        tested.replace("\"untested\"", "\"writeTested\", \"testedBoards\": [\"8BBD\"]");
        load(tested, u"Test/perfan"_s);
        QCOMPARE(p->trust(), FanPlugin::Trust::WriteTested);
        QCOMPARE(p->handBackCommand().mid(4), (QStringList{ hw + u"/pwm1_enable"_s, hw + u"/pwm2_enable"_s }));
        // Tested on other boards only: untested here, it doesn't take the fans over
        tested.replace("[\"8BBD\"]", "[\"8A44\"]");
        load(tested, u"Test/perfan"_s);
        QCOMPARE(p->trust(), FanPlugin::Trust::Untested);
        QVERIFY(p->handBackCommand().isEmpty());
    }
    // Tested on this laptop (solwind plugin test): like a writeTested one, a manual mode left behind goes back, and the
    // hand-back is recorded
    void testingMayWrite()
    {
        world("it87");
        put(hw + u"/pwm1_enable"_s, "1");
        QString why;
        spec = JsonPlugin::parse(perFan, u"Test/perfan"_s, &why);
        QVERIFY(spec);
        spec->setTesting();
        p.reset(spec->createFan(*host, nullptr));
        p->start();
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(p->handBackCommand().size(), 6);
        QCOMPARE(p->trust(), FanPlugin::Trust::Untested);           // (the core decides it may write: FanController)
    }
    // An untested plugin leaves a manual mode alone at start (it may be another program's)
    void untestedLeavesManualAlone()
    {
        world("it87");
        put(hw + u"/pwm1_enable"_s, "1");
        load(perFan, u"Test/perfan"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
    }
    // The driver's hwmon number given to another driver: never written there, and no "taken back" from it
    void anotherDriverInTheFolder()
    {
        world();
        load(sharedFan, u"Test/shared"_s);
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 60);
        put(hw + u"/name"_s, "other");
        put(hw + u"/pwm1_enable"_s, "2");
        QSignalSpy read(p.get(), &FanPlugin::statusRead);
        QVERIFY(read.wait(7000));
        QVERIFY(!p->running());
        QCOMPARE(back.count(), 0);
        percent(0, 70, u"The fans' driver isn't there (hwmon \"hp\")"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // A mode file that can't be read for a moment isn't "the firmware took them back"
    void unreadableModeIsNoTakeover()
    {
        world();
        load(sharedFan, u"Test/shared"_s);
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 60);
        put(hw + u"/pwm1_enable"_s, "x");
        QSignalSpy read(p.get(), &FanPlugin::statusRead);
        QVERIFY(read.wait(7000));
        QCOMPARE(back.count(), 0);
    }
};

QTEST_GUILESS_MAIN(TstJsonPlugin)
#include "tst_jsonplugin.moc"
