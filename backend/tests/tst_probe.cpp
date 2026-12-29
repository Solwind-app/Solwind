// solwind plugin probe / check (src/cli/Probe) against fake /sys trees: the drafts parse and say what they read and
// what to check; shared and per-fan mode files, a gap, a fan without a mode file, labels, no CPU temperature; --out
// never over a file; check's answers (valid here, not here and why, not valid, the helper's copy).
#include "TestEnv.h"
#include "cli/Probe.h"
#include "core/I18n.h"
#include "core/JsonPlugin.h"
#include "core/PluginDraft.h"
#include "fan/FanDriver.h"

#include <QDir>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;

class TstProbe : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> d;
    Paths paths;
    I18n i18n;

    QString root() const { return d->path(); }
    QString hw(int n) const { return root() + u"/sys/class/hwmon/hwmon%1"_s.arg(n); }
    static void put(const QString &path, const QByteArray &v) { FakeWorld::writeAt(path, v + "\n"); }
    void world(bool cpu = true)
    {
        d = std::make_unique<QTemporaryDir>();
        paths = Paths();
        paths.sysRoot = root();
        put(root() + u"/sys/class/dmi/id/sys_vendor"_s, "ASUSTeK COMPUTER INC.");
        put(root() + u"/sys/class/dmi/id/board_name"_s, "FX507ZM");
        put(root() + u"/sys/class/dmi/id/product_name"_s, "TUF Gaming");
        put(hw(0) + u"/name"_s, "acpitz");
        put(hw(0) + u"/temp1_input"_s, "40000");
        if (cpu) {
            put(hw(1) + u"/name"_s, "coretemp");
            put(hw(1) + u"/temp1_input"_s, "50000");
        }
    }
    static QJsonObject fanOf(const QByteArray &json) { return QJsonDocument::fromJson(json).object().value(u"fan"_s).toObject(); }
    int probeOut(const QString &outDir, QString *outText, QString *errText)
    {
        QTextStream out(outText), err(errText);
        return probe::runProbe(paths, outDir, u"en"_s, i18n, out, err);
    }
    int check(const QString &file, QString *outText, const QString &helper = {})
    {
        QString e;
        QTextStream out(outText), err(&e);
        const int rc = probe::runCheck(paths, file, helper.isEmpty() ? root() + u"/nohelper"_s : helper, u"en"_s, i18n, out, err);
        out.flush();
        *outText += e;
        return rc;
    }

    // A keyboard light as the kernel's LED class shows it (tst_keyboard's helper)
    QString light(const QString &name, const QString &driver, bool rgb)
    {
        const QString dir = root() + u"/sys/class/leds/"_s + name;
        put(dir + u"/brightness"_s, "100");
        put(dir + u"/max_brightness"_s, "255");
        if (rgb) {
            put(dir + u"/multi_index"_s, "red green blue");
            put(dir + u"/multi_intensity"_s, "10 20 30");
        }
        const QString drv = root() + u"/sys/bus/platform/drivers/"_s + driver;
        QDir().mkpath(drv);
        QDir().mkpath(dir + u"/device"_s);
        QFile::link(drv, dir + u"/device/driver"_s);
        return dir;
    }

private slots:
    // A Clevo's fans: nothing to read as a user, and that no RPM is told is said; without the device, what is missing
    void checksAClevo()
    {
        world();
        const QString file = root() + u"/clevo.plugin.json"_s, device = root() + u"/dev/tuxedo_io"_s;
        put(file, R"({"solwind": 1, "id": "Test/clevo", "kind": "fan", "version": "1", "fan": {"trust": "untested", "interface": "clevo",
                      "fans": [{"name": "CPU Fan", "pwm": "fan1"}], "minPercent": 10}})");
        QString out;
        check(file, &out);
        QVERIFY2(out.contains(u"No Clevo fans here"_s), qPrintable(out));
        put(device, "");
        QVERIFY(QFile::setPermissions(device, {}));
        QVERIFY(QDir().mkpath(root() + u"/sys/bus/acpi/devices/CLV0001:00"_s));
        out.clear();
        check(file, &out);
        QVERIFY2(out.contains(u"it tells no RPM"_s) && out.contains(u"25 % = 64 of 255"_s) && !out.contains(u'?'), qPrintable(out));
    }
    // One mode file for both fans, as HP's: the draft is the plugin a person would write, minPercent 100
    void sharedModeFile()
    {
        world();
        put(hw(5) + u"/name"_s, "hp");
        put(hw(5) + u"/pwm1_enable"_s, "2");
        put(hw(5) + u"/pwm1"_s, "0");
        put(hw(5) + u"/pwm2"_s, "0");
        put(hw(5) + u"/fan1_input"_s, "0");
        put(hw(5) + u"/fan1_label"_s, "CPU %1 Fan");             // (a label with a placeholder stays as it is)
        QStringList notes;
        const auto ds = plugindraft::fans(paths, &notes);
        QCOMPARE(ds.size(), 1);
        QVERIFY2(notes.isEmpty(), qPrintable(notes.join(u"; "_s)));
        const plugindraft::Draft &dr = ds[0];
        QCOMPARE(dr.id, u"ASUSTeK/hp-fan"_s);
        QString why;
        QVERIFY2(JsonPlugin::parse(dr.json, dr.id, &why), qPrintable(why));
        const QJsonObject f = fanOf(dr.json);
        QCOMPARE(f.value(u"trust"_s).toString(), u"untested"_s);
        QCOMPARE(f.value(u"mode"_s).toObject(), (QJsonObject{ { u"file"_s, u"pwm1_enable"_s }, { u"manual"_s, 1 }, { u"auto"_s, 2 } }));
        QCOMPARE(f.value(u"minPercent"_s).toInt(), 100);
        QCOMPARE(f.value(u"temperature"_s).toString(), u"cpu"_s);
        QCOMPARE(f.value(u"match"_s).toObject().value(u"dmi"_s).toObject().value(u"board_name"_s).toArray(), QJsonArray{ u"FX507ZM"_s });
        const QJsonArray fans = f.value(u"fans"_s).toArray();
        QCOMPARE(fans.size(), 2);
        QCOMPARE(fans[0].toObject().value(u"name"_s).toString(), u"CPU %1 Fan"_s);
        QCOMPARE(fans[1].toObject().value(u"name"_s).toString(), u"Fan 2"_s);
        QCOMPARE(fans[0].toObject().value(u"rpm"_s).toString(), u"fan1_input"_s);   // (it is there)
        QVERIFY(!fans[1].toObject().contains(u"rpm"_s));                            // (it isn't)
        QVERIFY(dr.verify.join(u"\n"_s).contains(u"fan1_input is taken for the fan pwm1 drives"_s));
        QVERIFY(dr.read.join(u"\n"_s).contains(u"one mode file for all 2 fans"_s));
        QVERIFY(dr.read.join(u"\n"_s).contains(u"no fan2_input"_s));
        QVERIFY(dr.verify.join(u"\n"_s).contains(u"\"minPercent\": 100"_s));
        QVERIFY(dr.verify.join(u"\n"_s).contains(u"\"auto\": 2 is what the mode file says now"_s));
    }
    // A mode file per fan, an automatic value other than 2 read from them; a gap and a fan without its mode file left out
    void perFanModeFiles()
    {
        world();
        put(hw(3) + u"/name"_s, "it87");
        for (int n : { 1, 2, 3 }) put(hw(3) + u"/pwm%1"_s.arg(n), "128");
        put(hw(3) + u"/pwm5"_s, "128");                           // (after a gap)
        put(hw(3) + u"/pwm1_enable"_s, "5");
        put(hw(3) + u"/pwm2_enable"_s, "5");                      // (pwm3 has none)
        QStringList notes;
        const auto ds = plugindraft::fans(paths, &notes);
        QCOMPARE(ds.size(), 1);
        const QJsonObject f = fanOf(ds[0].json);
        QCOMPARE(f.value(u"mode"_s).toObject(), (QJsonObject{ { u"file"_s, u"pwm{n}_enable"_s }, { u"manual"_s, 1 }, { u"auto"_s, 5 } }));
        QCOMPARE(f.value(u"fans"_s).toArray().size(), 2);
        const QString n = notes.join(u"\n"_s);
        QVERIFY2(n.contains(u"pwm5 is left out"_s) && n.contains(u"pwm3 is left out"_s), qPrintable(n));
        QString why;
        QVERIFY2(JsonPlugin::parse(ds[0].json, ds[0].id, &why), qPrintable(why));
    }
    // Two drivers of the same name: two drafts, two ids
    void sameDriverTwice()
    {
        world();
        for (int n : { 5, 6 }) {
            put(hw(n) + u"/name"_s, "hp");
            put(hw(n) + u"/pwm1_enable"_s, "2");
            put(hw(n) + u"/pwm1"_s, "0");
        }
        QStringList notes;
        const auto ds = plugindraft::fans(paths, &notes);
        QCOMPARE(ds.size(), 2);
        QCOMPARE(ds[0].id, u"ASUSTeK/hp-fan"_s);
        QCOMPARE(ds[1].id, u"ASUSTeK/hp-fan-2"_s);
        QString why;
        QVERIFY2(JsonPlugin::parse(ds[1].json, ds[1].id, &why), qPrintable(why));
    }
    // Mode files not all on one automatic value (a fan program drives them): 2, and said
    void modeNotAutomaticNow()
    {
        world(false);                                           // (and no CPU temperature driver)
        put(hw(4) + u"/name"_s, "nct6775");
        put(hw(4) + u"/pwm1"_s, "200");
        put(hw(4) + u"/pwm2"_s, "200");
        put(hw(4) + u"/pwm1_enable"_s, "1");
        put(hw(4) + u"/pwm2_enable"_s, "2");
        put(hw(4) + u"/temp1_input"_s, "45000");
        QStringList notes;
        const auto ds = plugindraft::fans(paths, &notes);
        QCOMPARE(ds.size(), 1);
        const QJsonObject f = fanOf(ds[0].json);
        QCOMPARE(f.value(u"mode"_s).toObject().value(u"auto"_s).toInt(), 2);
        QCOMPARE(f.value(u"temperature"_s).toString(), u"temp1_input"_s);
        const QString v = ds[0].verify.join(u"\n"_s);
        QVERIFY2(v.contains(u"says 1, 2 now"_s) && v.contains(u"temp1_input is used"_s), qPrintable(v));
    }
    // Nothing a plugin can describe: said, and no draft
    void nothingToDescribe()
    {
        world();
        put(hw(2) + u"/name"_s, "thinkpad");
        put(hw(2) + u"/pwm1"_s, "128");                           // (no mode file)
        QStringList notes;
        QVERIFY(plugindraft::fans(paths, &notes).isEmpty());
        QVERIFY2(notes.join(u"\n"_s).contains(u"no mode file"_s), qPrintable(notes.join(u"\n"_s)));
        QString o, e;
        QCOMPARE(probeOut(QString(), &o, &e), 1);
        // The kernel has a driver for these fans: not sent to NBFC, told which driver it is and why there is no draft
        QVERIFY2(!e.contains(u"NBFC"_s) && e.contains(u"a fan driver for this laptop (thinkpad)"_s) && e.contains(u"no mode file"_s), qPrintable(e));
        QVERIFY(o.isEmpty());
    }
    // No fan driver at all, or one that only tells the RPM: NBFC may be the way
    void noFanDriver()
    {
        world();
        put(hw(2) + u"/name"_s, "system76_acpi");
        put(hw(2) + u"/fan1_input"_s, "2100");
        QString o, e;
        QCOMPARE(probeOut(QString(), &o, &e), 1);
        QVERIFY2(e.contains(u"NBFC"_s) && e.contains(u"hwmon2 (system76_acpi): only tells how fast the fans turn"_s), qPrintable(e));
    }
    // Drivers without pwm<N> whose rules are known from the kernel's sources: a draft each, that finds its driver and
    // is untested
    void otherWays()
    {
        world();
        put(hw(3) + u"/name"_s, "asus");                        // (asus-wmi's other hwmon: only a switch)
        put(hw(3) + u"/pwm1_enable"_s, "2");
        put(hw(3) + u"/fan1_input"_s, "2400");
        put(hw(4) + u"/name"_s, "asus_custom_fan_curve");
        for (int n = 1; n <= 2; ++n) {
            put(hw(4) + u"/pwm%1_enable"_s.arg(n), "2");
            for (int k = 1; k <= 8; ++k) put(hw(4) + u"/pwm%1_auto_point%2_pwm"_s.arg(n).arg(k), QByteArray::number(20 * k));
        }
        put(hw(5) + u"/name"_s, "lenovo_wmi_other");
        for (const char *n : { "1", "4" }) {                       // (its fans can have a gap)
            const QString f = hw(5) + u"/fan"_s + QLatin1String(n);
            put(f + u"_target"_s, "0");
            put(f + u"_min"_s, "1600");
            put(f + u"_max"_s, "5200");
            put(f + u"_input"_s, "2300");
        }
        put(hw(6) + u"/name"_s, "alienware_wmi");
        put(hw(6) + u"/fan1_boost"_s, "0");
        put(hw(6) + u"/fan1_input"_s, "1800");
        put(hw(6) + u"/fan1_max"_s, "5000");
        put(hw(6) + u"/fan1_label"_s, "Processor Fan");
        QStringList notes;
        const auto ds = plugindraft::fans(paths, &notes);
        QCOMPARE(ds.size(), 3);
        QCOMPARE(notes, QStringList{ u"hwmon3 (asus): has pwm1_enable, which switches the fans, but no file that takes a speed"_s });
        const auto one = [&](int i) { return fanOf(ds[i].json); };
        const auto fan = [&](int i, int k) { return one(i).value(u"fans"_s).toArray().at(k).toObject(); };
        for (const auto &d : ds) {
            QString why;
            const auto j = JsonPlugin::parse(d.json, d.id, &why);
            QVERIFY2(j, qPrintable(why));
            QCOMPARE(FanDriver::find(j->fanSpec(), paths), d.dir);
            QCOMPARE(j->fanSpec().trust, JsonFanSpec::Trust::Untested);
            QVERIFY2(d.verify.join(u"\n"_s).contains(u"hasn't been tried on a real laptop"_s), qPrintable(d.verify.join(u"\n"_s)));
        }
        QCOMPARE(one(0).value(u"mode"_s).toObject(), (QJsonObject{ { u"file"_s, u"pwm{n}_enable"_s }, { u"manual"_s, 1 }, { u"auto"_s, 2 }, { u"reset"_s, 3 } }));
        QCOMPARE(fan(0, 1), (QJsonObject{ { u"name"_s, u"GPU Fan"_s }, { u"pwm"_s, u"pwm2_auto_point{p}_pwm"_s } }));
        QCOMPARE(one(0).value(u"minPercent"_s).toInt(), 100);
        QCOMPARE(one(1).value(u"zeroIsAutomatic"_s).toBool(), true);
        QVERIFY(!one(1).contains(u"pwmMax"_s) && !one(1).contains(u"mode"_s));
        QCOMPARE(fan(1, 1), (QJsonObject{ { u"name"_s, u"Fan 4"_s }, { u"pwm"_s, u"fan4_target"_s }, { u"rpm"_s, u"fan4_input"_s } }));
        QCOMPARE(one(1).value(u"minPercent"_s).toInt(), 0);        // (the driver's own fan<N>_min holds)
        QCOMPARE(fan(2, 0), (QJsonObject{ { u"name"_s, u"Processor Fan"_s }, { u"pwm"_s, u"fan1_boost"_s }, { u"rpm"_s, u"fan1_input"_s } }));
        QCOMPARE(one(2).value(u"minPercent"_s).toInt(), 0);        // (never slower than the firmware alone)
        QVERIFY2(ds[2].verify.join(u"\n"_s).contains(u"custom"_s), qPrintable(ds[2].verify.join(u"\n"_s)));
    }
    // Curves whose fans have a gap (pwm{n}_enable couldn't name their switches), and a mode file nobody can read (Dell)
    void saidPlainly()
    {
        world();
        put(hw(4) + u"/name"_s, "asus_custom_fan_curve");
        put(hw(4) + u"/pwm2_enable"_s, "2");
        put(hw(4) + u"/pwm2_auto_point1_pwm"_s, "20");
        QStringList notes;
        QVERIFY(plugindraft::fans(paths, &notes).isEmpty());
        QCOMPARE(notes, QStringList{ u"hwmon4 (asus_custom_fan_curve): pwm2 is left out (the fans must be pwm1, pwm2, ... without a gap)"_s });
        world();
        put(hw(4) + u"/name"_s, "dell_smm");
        put(hw(4) + u"/pwm1"_s, "128");
        put(hw(4) + u"/pwm1_enable"_s, "2");
        QVERIFY(QFile::setPermissions(hw(4) + u"/pwm1_enable"_s, QFile::WriteOwner));
        const auto ds = plugindraft::fans(paths, &notes);
        QCOMPARE(ds.size(), 1);
        const QString v = ds[0].verify.join(u"\n"_s);
        QVERIFY2(v.contains(u"\"auto\": the driver doesn't say which mode it is on"_s) && !v.contains(u"-1"_s), qPrintable(v));
    }
    // The same files from a driver whose rules aren't known: no draft that guesses them, and said
    void unknownDriver()
    {
        world();
        put(hw(4) + u"/name"_s, "newdriver");
        put(hw(4) + u"/fan1_target"_s, "0");
        put(hw(4) + u"/fan1_min"_s, "1600");
        put(hw(4) + u"/fan1_max"_s, "5200");
        QString o, e;
        QCOMPARE(probeOut(QString(), &o, &e), 1);
        QVERIFY2(e.contains(u"hwmon4 (newdriver): has fan1_target"_s) && !e.contains(u"NBFC"_s), qPrintable(e));
    }
    // --out writes <Brand>/<name>.plugin.json, never over an existing one
    void outFolder()
    {
        world();
        put(hw(5) + u"/name"_s, "hp");
        put(hw(5) + u"/pwm1_enable"_s, "2");
        put(hw(5) + u"/pwm1"_s, "0");
        const QString dir = root() + u"/drafts"_s;
        QString o, e;
        QCOMPARE(probeOut(dir, &o, &e), 0);
        QVERIFY(o.isEmpty());
        const QString file = dir + u"/ASUSTeK/hp-fan.plugin.json"_s;
        QVERIFY2(QFileInfo::exists(file), qPrintable(e));
        put(file, "mine");
        QCOMPARE(probeOut(dir, &o, &e), 1);
        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("mine\n"));
    }
    // check: valid and found; the helper's copy; not here (the board, a missing file); not valid; a keyboard plugin
    void checking()
    {
        world();
        put(hw(5) + u"/name"_s, "hp");
        put(hw(5) + u"/pwm1_enable"_s, "2");
        put(hw(5) + u"/pwm1"_s, "0");
        put(hw(5) + u"/pwm2"_s, "0");
        QStringList notes;
        const QByteArray json = plugindraft::fans(paths, &notes).value(0).json;
        const QString file = root() + u"/hp.plugin.json"_s;
        FakeWorld::writeAt(file, json);
        QString o;
        QCOMPARE(check(file, &o), 0);
        QVERIFY2(o.contains(u"driver: "_s + hw(5)) && o.contains(u"lowest speed written: 100 % = 255 of 255"_s)
                     && o.contains(u"trust here: untested"_s) && o.contains(u"not installed for the fan helper"_s), qPrintable(o));
        const QString helper = root() + u"/helper"_s;
        FakeWorld::writeAt(helper + u"/ASUSTeK/hp-fan.plugin.json"_s, json);
        o.clear();
        QCOMPARE(check(file, &o, helper), 0);
        QVERIFY2(o.contains(u"installed for the fan helper, the same file"_s), qPrintable(o));
        FakeWorld::writeAt(helper + u"/ASUSTeK/hp-fan.plugin.json"_s, json + " ");
        o.clear();
        QCOMPARE(check(file, &o, helper), 0);
        QVERIFY2(o.contains(u"another version"_s), qPrintable(o));
        // another board
        put(root() + u"/sys/class/dmi/id/board_name"_s, "OTHER");
        o.clear();
        QCOMPARE(check(file, &o), 3);
        QVERIFY2(o.contains(u"doesn't fit"_s) && o.contains(u"isn't on this laptop"_s), qPrintable(o));
        put(root() + u"/sys/class/dmi/id/board_name"_s, "FX507ZM");
        // a file gone
        QFile::remove(hw(5) + u"/pwm2"_s);
        o.clear();
        QCOMPARE(check(file, &o), 3);
        QVERIFY2(o.contains(hw(5) + u" lacks: pwm2"_s), qPrintable(o));
        put(hw(5) + u"/pwm2"_s, "0");
        // a mode file that can only be written (dell_smm)
        QVERIFY(QFile::setPermissions(hw(5) + u"/pwm1_enable"_s, QFile::WriteOwner));
        o.clear();
        QCOMPARE(check(file, &o), 0);
        QVERIFY2(o.contains(u"pwm1_enable can only be written"_s) && !o.contains(u"-1"_s), qPrintable(o));
        // the other kinds of speed files
        put(hw(6) + u"/name"_s, "lenovo_wmi_other");
        put(hw(6) + u"/fan1_target"_s, "0");
        put(hw(6) + u"/fan1_min"_s, "1600");
        put(hw(6) + u"/fan1_max"_s, "5200");
        const QString rpmFile = root() + u"/rpm.plugin.json"_s;
        FakeWorld::writeAt(rpmFile, plugindraft::fans(paths, &notes).value(1).json);
        o.clear();
        QCOMPARE(check(rpmFile, &o), 0);
        QVERIFY2(o.contains(u"fan1_target = 0 now (0 is automatic)"_s) && o.contains(u"Fan 1: written from 1600 to 5200 RPM"_s), qPrintable(o));
        put(hw(6) + u"/fan1_max"_s, "x");
        o.clear();
        QCOMPARE(check(rpmFile, &o), 0);
        QVERIFY2(o.contains(u"Fan 1: the driver doesn't say which speeds it takes"_s), qPrintable(o));
        // not valid
        QByteArray bad = json;
        bad.replace("\"minPercent\": 100", "\"minPercent\": 150");
        FakeWorld::writeAt(file, bad);
        o.clear();
        QCOMPARE(check(file, &o), 1);
        QVERIFY2(o.contains(u"Not valid: fan: \"minPercent\" must be a whole number from 0 to 100"_s), qPrintable(o));
        FakeWorld::writeAt(file, R"({ "solwind": 1, "id": "../x", "kind": "fan" })");
        o.clear();
        QCOMPARE(check(file, &o), 1);
        // a keyboard plugin for a light that isn't here: valid, not for this laptop
        FakeWorld::writeAt(file, R"({ "solwind": 1, "id": "MSI/kbd", "kind": "keyboard", "version": "1",
            "keyboard": { "backend": "led-mono", "lights": "named", "name": "msiacpi::kbd_backlight" } })");
        o.clear();
        QCOMPARE(check(file, &o), 3);
        QVERIFY2(o.contains(u"Valid: MSI/kbd (keyboard plugin)"_s) && o.contains(u"takes no keyboard light"_s), qPrintable(o));
    }

    // ---------- keyboards ----------
    void keyboardSingleRgb()
    {
        world();
        light(u"asus::kbd_backlight"_s, u"asus-nb-wmi"_s, true);
        QStringList notes;
        const auto ds = plugindraft::keyboard(paths, &notes);
        QCOMPARE(ds.size(), 1);
        QCOMPARE(ds[0].id, u"ASUSTeK/asus-nb-wmi-keyboard"_s);
        QString why;
        QVERIFY2(JsonPlugin::parse(ds[0].json, ds[0].id, &why), qPrintable(why));
        const QJsonObject k = QJsonDocument::fromJson(ds[0].json).object().value(u"keyboard"_s).toObject();
        QCOMPARE(k.value(u"lights"_s).toString(), u"single"_s);
        QCOMPARE(k.value(u"backend"_s).toString(), u"led-rgb"_s);
        QCOMPARE(k.value(u"rgb"_s).toBool(), true);
        QCOMPARE(k.value(u"driver"_s).toString(), u"asus-nb-wmi"_s);
        QCOMPARE(k.value(u"tested"_s).toArray(), QJsonArray());
        QVERIFY(ds[0].verify.join(u"\n"_s).contains(u"solwind kbd allow"_s));
        // check: it takes the light here; with another driver it takes none
        const QString file = root() + u"/kbd.plugin.json"_s;
        FakeWorld::writeAt(file, ds[0].json);
        QString o;
        QCOMPARE(check(file, &o), 0);
        QVERIFY2(o.contains(u"takes asus::kbd_backlight (driver asus-nb-wmi)"_s), qPrintable(o));
        QByteArray other = ds[0].json;
        other.replace("\"driver\": \"asus-nb-wmi\"", "\"driver\": \"other\"");
        FakeWorld::writeAt(file, other);
        o.clear();
        QCOMPARE(check(file, &o), 3);
    }
    void keyboardMonoAndZoned()
    {
        world();
        light(u"tpacpi::kbd_backlight"_s, u"thinkpad_acpi"_s, false);
        QStringList notes;
        auto ds = plugindraft::keyboard(paths, &notes);
        QCOMPARE(ds.size(), 1);
        QJsonObject k = QJsonDocument::fromJson(ds[0].json).object().value(u"keyboard"_s).toObject();
        QCOMPARE(k.value(u"backend"_s).toString(), u"led-mono"_s);
        QCOMPARE(k.value(u"rgb"_s).toBool(), false);
        world();
        for (int z = 1; z <= 4; ++z) light(u"asus::kbd_zoned_backlight-%1"_s.arg(z), u"asus-wmi"_s, true);
        ds = plugindraft::keyboard(paths, &notes);
        QCOMPARE(ds.size(), 1);
        k = QJsonDocument::fromJson(ds[0].json).object().value(u"keyboard"_s).toObject();
        QCOMPARE(k.value(u"lights"_s).toString(), u"zoned"_s);
        QVERIFY(ds[0].read.join(u"\n"_s).contains(u"4 zone lights of one keyboard"_s));
        QString why;
        QVERIFY2(JsonPlugin::parse(ds[0].json, ds[0].id, &why), qPrintable(why));
    }
    // Names beyond <device>::kbd_backlight (the kernel's devicename:color:function): TUXEDO/Clevo rgb:kbd_backlight,
    // uniwill white:kbd_backlight, Apple :white:kbd_backlight; a capslock light or a near-miss isn't a keyboard light
    void keyboardOtherNames()
    {
        const QStringList yes = { u"rgb:kbd_backlight"_s, u"uniwill:white:kbd_backlight"_s, u":white:kbd_backlight"_s };
        for (const QString &n : yes) {
            world();
            light(n, u"tuxedo_keyboard"_s, true);
            light(u"input3::capslock"_s, u"other"_s, false);
            light(u"x::kbd_backlightx"_s, u"other"_s, false);
            QStringList notes;
            const auto ds = plugindraft::keyboard(paths, &notes);
            QVERIFY2(ds.size() == 1, qPrintable(n + u": "_s + notes.join(u"\n"_s)));
            const QJsonObject k = QJsonDocument::fromJson(ds[0].json).object().value(u"keyboard"_s).toObject();
            QCOMPARE(k.value(u"lights"_s).toString(), u"single"_s);
            QCOMPARE(k.value(u"driver"_s).toString(), u"tuxedo_keyboard"_s);
            const QString file = root() + u"/kbd.plugin.json"_s;
            FakeWorld::writeAt(file, ds[0].json);
            QString o;
            QCOMPARE(check(file, &o), 0);
            QVERIFY2(o.contains(u"takes "_s + n + u" (driver tuxedo_keyboard)"_s), qPrintable(o));
        }
        world();
        for (int z = 0; z < 3; ++z) light(u"rgb:kbd_backlight_zone%1"_s.arg(z), u"clevo"_s, true);
        QStringList notes;
        const auto ds = plugindraft::keyboard(paths, &notes);
        QCOMPARE(ds.size(), 1);
        QCOMPARE(QJsonDocument::fromJson(ds[0].json).object().value(u"keyboard"_s).toObject()
                     .value(u"lights"_s).toString(), u"zoned"_s);
        QVERIFY(ds[0].read.join(u"\n"_s).contains(u"3 zone lights of one keyboard (rgb:kbd_backlight_zone0"_s));
        world();
        for (int z = 1; z <= 4; ++z) light(u"rgb:kbd_zoned_backlight-%1"_s.arg(z), u"clevo"_s, true);
        QCOMPARE(plugindraft::keyboard(paths, &notes).size(), 1);
        world();
        light(u"input3::capslock"_s, u"other"_s, false);
        light(u"kbd_backlight"_s, u"other"_s, false);   // no ':' at all: not the kernel's naming
        QVERIFY(plugindraft::keyboard(paths, &notes).isEmpty());
    }
    void noKeyboardLight()
    {
        world();
        QStringList notes;
        QVERIFY(plugindraft::keyboard(paths, &notes).isEmpty());
        QVERIFY2(notes.join(u"\n"_s).contains(u"OpenRGB"_s), qPrintable(notes.join(u"\n"_s)));
        QVERIFY(!notes.join(u"\n"_s).contains(u"tuxedo"_s));
    }
    // A ready-made body (Clevo, Uniwill) with no driver loaded shows neither light nor fan: it says whose body it is and
    // what is missing. It is told by the ACPI device or a PCI device's subsystem vendor, not by the model's name
    void readyMadeBodyWithoutDriver_data()
    {
        QTest::addColumn<QString>("acpi");
        QTest::addColumn<QByteArray>("subsystem");
        QTest::addColumn<QString>("body");               // (empty: not recognized, the note as ever)
        QTest::addColumn<QString>("told");
        QTest::addColumn<bool>("fans");                  // (the note promises fans: tuxedo-drivers drives a Clevo's only)
        QTest::newRow("clevo CLV0001") << u"CLV0001:00"_s << QByteArray() << u"Clevo"_s << u"ACPI CLV0001"_s << true;
        QTest::newRow("clevo CLV0002") << u"CLV0002:00"_s << QByteArray("0x103c") << u"Clevo"_s << u"ACPI CLV0002"_s << true;
        QTest::newRow("clevo PCI only") << QString() << QByteArray("0x1558") << u"Clevo"_s << u"PCI subsystem 1558"_s << true;
        QTest::newRow("uniwill") << QString() << QByteArray("0x1d05") << u"Uniwill"_s << u"PCI subsystem 1d05"_s << false;
        QTest::newRow("another maker") << u"PNP0C0A:00"_s << QByteArray("0x103c") << QString() << QString() << false;
    }
    void readyMadeBodyWithoutDriver()
    {
        QFETCH(QString, acpi);
        QFETCH(QByteArray, subsystem);
        QFETCH(QString, body);
        QFETCH(QString, told);
        QFETCH(bool, fans);
        world();
        if (!acpi.isEmpty()) QDir().mkpath(root() + u"/sys/bus/acpi/devices/"_s + acpi);
        put(root() + u"/sys/bus/pci/devices/0000:00:00.0/subsystem_vendor"_s, "0x8086");
        if (!subsystem.isEmpty()) put(root() + u"/sys/bus/pci/devices/0000:01:00.0/subsystem_vendor"_s, subsystem);
        QStringList notes;
        QVERIFY(plugindraft::keyboard(paths, &notes).isEmpty());
        QCOMPARE(notes.size(), 1);
        const QString n = notes[0];
        if (body.isEmpty()) {
            QVERIFY2(n.contains(u"OpenRGB"_s) && !n.contains(u"tuxedo"_s), qPrintable(n));
            return;
        }
        QVERIFY2(n.contains(body) && n.contains(told) && n.contains(u"tuxedo-drivers"_s) && n.contains(u"12th generation"_s)
                     && n.contains(u"HARDWARE.md"_s), qPrintable(n));
        QCOMPARE(n.contains(u"fans"_s), fans);
        // fans can be controlled already: not what is missing
        put(hw(1) + u"/pwm1"_s, "100");
        put(hw(1) + u"/pwm1_enable"_s, "2");
        notes.clear();
        QVERIFY(plugindraft::keyboard(paths, &notes).isEmpty());
        QVERIFY2(!notes.join(u"\n"_s).contains(u"tuxedo"_s), qPrintable(notes.join(u"\n"_s)));
    }
    // tuxedo-drivers is loaded already: with a light it is drafted, without one there is nothing to install
    void readyMadeBodyWithDriver()
    {
        world();
        QDir().mkpath(root() + u"/sys/bus/acpi/devices/CLV0001:00"_s);
        QVERIFY(QDir().mkpath(root() + u"/sys/module/tuxedo_keyboard"_s));
        QStringList notes;
        QVERIFY(plugindraft::keyboard(paths, &notes).isEmpty());
        QVERIFY2(!notes.join(u"\n"_s).contains(u"tuxedo"_s), qPrintable(notes.join(u"\n"_s)));
        light(u"rgb:kbd_backlight"_s, u"tuxedo_keyboard"_s, true);
        notes.clear();
        QCOMPARE(plugindraft::keyboard(paths, &notes).size(), 1);
        QVERIFY2(notes.isEmpty(), qPrintable(notes.join(u"\n"_s)));
    }
};

QTEST_GUILESS_MAIN(TstProbe)
#include "tst_probe.moc"
