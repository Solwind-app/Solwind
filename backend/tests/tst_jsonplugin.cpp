// JSON plugins (core/JsonPlugin): what parse() refuses (unknown fields, paths instead of file names, no lower limit,
// an id that isn't its place), the keyboard description matching lights, and the fan interpreter against a fake hwmon
// folder: one mode file for all fans and one per fan, the lower limit, the hand-back, a manual mode left behind, the
// firmware taking the fans back, a DMI match, the driver found again.
#include "DriverTakes.h"
#include "TestEnv.h"
#include "TestHost.h"
#include "core/FanId.h"
#include "core/JsonFan.h"
#include "core/JsonPlugin.h"

#include <QDir>
#include <QDirIterator>
#include <QSignalSpy>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include <sys/inotify.h>
#include <unistd.h>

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
// A target in RPM, 0 = automatic, no mode file (lenovo-wmi-other)
const QByteArray rpmFan = R"({
  "solwind": 1, "id": "Test/rpm", "kind": "fan", "version": "1.0.0",
  "fan": {
    "trust": "writeTested", "testedBoards": ["8BBD"], "hwmon": { "name": "lenovo_wmi_other" },
    "zeroIsAutomatic": true,
    "fans": [ { "name": "Fan 1", "pwm": "fan1_target", "rpm": "fan1_input" }, { "name": "Fan 2", "pwm": "fan2_target" } ],
    "minPercent": 0
  }
})";
// A boost over the firmware's own speed (alienware-wmi)
const QByteArray boostFan = R"({
  "solwind": 1, "id": "Test/boost", "kind": "fan", "version": "1.0.0",
  "fan": {
    "trust": "writeTested", "testedBoards": ["8BBD"], "hwmon": { "name": "alienware_wmi" },
    "zeroIsAutomatic": true,
    "fans": [ { "name": "Fan 1", "pwm": "fan1_boost", "rpm": "fan1_input" }, { "name": "Fan 2", "pwm": "fan2_boost" } ],
    "minPercent": 0
  }
})";
// The firmware's own curve, every point at one speed (asus-wmi)
const QByteArray curveFan = R"({
  "solwind": 1, "id": "Test/curve", "kind": "fan", "version": "1.0.0",
  "fan": {
    "trust": "writeTested", "testedBoards": ["8BBD"], "hwmon": { "name": "asus_custom_fan_curve" },
    "mode": { "file": "pwm{n}_enable", "manual": 1, "auto": 2, "reset": 3 },
    "fans": [ { "name": "CPU Fan", "pwm": "pwm1_auto_point{p}_pwm" }, { "name": "GPU Fan", "pwm": "pwm2_auto_point{p}_pwm" } ],
    "minPercent": 20, "firmwareTakesOver": true
  }
})";

// The files of a folder in the order they were written (closed after writing)
class WriteOrder
{
public:
    explicit WriteOrder(const QString &dir) : m_fd(inotify_init1(IN_NONBLOCK | IN_CLOEXEC))
    {
        // (IN_OPEN too: two equal events in a row would become one)
        inotify_add_watch(m_fd, QFile::encodeName(dir).constData(), IN_CLOSE_WRITE | IN_OPEN);
    }
    ~WriteOrder() { ::close(m_fd); }
    WriteOrder(const WriteOrder &) = delete;
    WriteOrder &operator=(const WriteOrder &) = delete;
    QStringList take()
    {
        QStringList out;
        alignas(inotify_event) char buf[65536];
        for (ssize_t n; (n = ::read(m_fd, buf, sizeof buf)) > 0;)
            for (char *p = buf; p < buf + n;) {
                const auto *e = reinterpret_cast<const inotify_event *>(p);
                if (e->mask & IN_CLOSE_WRITE) out << QString::fromUtf8(e->name);
                p += sizeof(inotify_event) + e->len;
            }
        return out;
    }

private:
    int m_fd;
};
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
    // The other drivers' files, as their kernel sources make them
    void lenovo()
    {
        world("lenovo_wmi_other");
        const std::pair<const char *, const char *> files[] = { { "fan1_target", "0" }, { "fan1_min", "1600" }, { "fan1_max", "5200" },
            { "fan1_input", "2600" }, { "fan2_target", "0" }, { "fan2_min", "1500" }, { "fan2_max", "4800" } };
        for (const auto &[f, v] : files) put(hw + u'/' + QLatin1String(f), v);
    }
    void asus()
    {
        world("asus_custom_fan_curve");
        for (const char *f : { "pwm1", "pwm2" }) QVERIFY(QFile::remove(hw + u'/' + QLatin1String(f)));
        for (int n = 1; n <= 2; ++n)
            for (int k = 1; k <= 8; ++k) {
                put(hw + u"/pwm%1_auto_point%2_pwm"_s.arg(n).arg(k), QByteArray::number(20 * k));
                put(hw + u"/pwm%1_auto_point%2_temp"_s.arg(n).arg(k), QByteArray::number(30 + 8 * k));
            }
    }
    JsonFan *fan() const { return static_cast<JsonFan *>(p.get()); }
    static QByteArray with(QByteArray json, const char *what, const char *instead)
    {
        if (!json.contains(what)) qFatal("not in it: %s", what);
        return json.replace(what, instead);
    }
    static QStringList points(int fan)
    {
        QStringList out;
        for (int k = 1; k <= 8; ++k) out << u"pwm%1_auto_point%2_pwm"_s.arg(fan).arg(k);
        return out;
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
        QCOMPARE(refused(notFan, u"Test/shared"_s), u"fan.fans: \"power1_cap\" is not a speed file (pwm<N>, fan<N>_target, fan<N>_boost, pwm<N>_auto_point{p}_pwm or cooler_boost)"_s);
        QByteArray twice = sharedFan;
        twice.replace("\"pwm\": \"pwm2\"", "\"pwm\": \"pwm1\"");
        QCOMPARE(refused(twice, u"Test/shared"_s), u"fan.fans: \"pwm1\" is given to two fans"_s);
        QByteArray noFloor = sharedFan;
        noFloor.replace("\"minPercent\": 42, ", "");
        QCOMPARE(refused(noFloor, u"Test/shared"_s), u"fan: \"minPercent\" is missing"_s);
        QByteArray noTrust = sharedFan;
        noTrust.replace("\"trust\": \"writeTested\", \"testedBoards\": [\"8BBD\", \"8A44\"],", "");
        QCOMPARE(refused(noTrust, u"Test/shared"_s), u"fan: \"trust\" is missing"_s);
        QByteArray modeAsSpeed = sharedFan;
        modeAsSpeed.replace("\"pwm\": \"pwm2\"", "\"pwm\": \"pwm1_enable\"");
        QCOMPARE(refused(modeAsSpeed, u"Test/shared"_s), u"fan.fans: \"pwm1_enable\" is not a speed file (pwm<N>, fan<N>_target, fan<N>_boost, pwm<N>_auto_point{p}_pwm or cooler_boost)"_s);
        // writeTested says on which boards; only writeTested does
        QByteArray noBoards = sharedFan;
        noBoards.replace(" \"testedBoards\": [\"8BBD\", \"8A44\"],", "");
        QCOMPARE(refused(noBoards, u"Test/shared"_s), u"fan: \"writeTested\" needs \"testedBoards\", the boards (board_name) it was tested on"_s);
        QByteArray boardsUntested = sharedFan;
        boardsUntested.replace("\"writeTested\"", "\"untested\"");
        QCOMPARE(refused(boardsUntested, u"Test/shared"_s), u"fan: \"testedBoards\" only goes with \"writeTested\""_s);
        // The driver's own board list only counts for a plugin somebody ran, and only while a fan that doesn't turn shows
        QByteArray driverList = sharedFan;
        driverList.replace("\"pwmMax\": 255,", "\"pwmMax\": 255, \"driverKnowsBoards\": true,");
        QCOMPARE(refused(driverList, u"Test/shared"_s), u"fan: \"driverKnowsBoards\" needs the \"rpm\" of every fan (what shows a fan that stands still)"_s);
        driverList.replace("\"writeTested\", \"testedBoards\": [\"8BBD\", \"8A44\"]", "\"untested\"");
        QCOMPARE(refused(driverList, u"Test/shared"_s), u"fan: \"driverKnowsBoards\" only goes with \"writeTested\""_s);
        QByteArray same = sharedFan;
        same.replace("\"auto\": 2", "\"auto\": 1");
        QCOMPARE(refused(same, u"Test/shared"_s), u"fan.mode: \"manual\" and \"auto\" must differ"_s);
        QCOMPARE(refused(R"({"solwind": 1, "id": "Test/x", "kind": "keyboard", "version": "1",
                            "keyboard": {"backend": "led-rgb", "lights": "named"}})"),
                 u"keyboard: \"name\" is missing"_s);
    }

    // The plugins docs/PLUGINS.md shows are valid: people start from them
    void theGuidesExamples()
    {
        QFile guide(QStringLiteral(GUIDE));
        QVERIFY(guide.open(QIODevice::ReadOnly));
        const QRegularExpression block(u"```json\\n(\\{.*?)```"_s, QRegularExpression::DotMatchesEverythingOption);
        QStringList kinds;
        for (auto it = block.globalMatch(QString::fromUtf8(guide.readAll())); it.hasNext();) {
            const QByteArray json = it.next().captured(1).toUtf8();
            const QString id = QJsonDocument::fromJson(json).object().value(u"id"_s).toString();
            QString why;
            const auto j = JsonPlugin::parse(json, id, &why);
            QVERIFY2(j, qPrintable(id + u": "_s + why));
            kinds << j->meta().kind;
        }
        QCOMPARE(kinds, (QStringList{ u"fan"_s, u"keyboard"_s }));
    }

    // ---------- keyboard ----------
    // A colour's top value per channel: multi_max_intensity, else max_brightness (the kernel's scale without that
    // file), 255 only with neither
    void keyboardTopValues()
    {
        KbdLight l{ u"x::kbd_backlight"_s, u"d"_s, u"/x"_s, {}, {}, {} };
        l.v.insert(u"multi_index"_s, u"red green blue"_s);
        l.v.insert(u"max_brightness"_s, u"100"_s);
        KbdFormat f = kbd::multiFormat(l);
        QCOMPARE(f.maxIntensity, (QList<double>{ 100, 100, 100 }));
        QCOMPARE(kbd::intensity(QColor(255, 0, 0), 1.0, f), u"100 0 0"_s);
        l.v.insert(u"multi_max_intensity"_s, u"255 128 255"_s);
        f = kbd::multiFormat(l);
        QCOMPARE(f.maxIntensity, (QList<double>{ 255, 128, 255 }));
        l.v.remove(u"multi_max_intensity"_s);
        l.v.remove(u"max_brightness"_s);
        QCOMPARE(kbd::multiFormat(l).maxIntensity, (QList<double>{ 255, 255, 255 }));
    }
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
        auto *json = qobject_cast<JsonFan *>(p.get());
        QVERIFY(json);
        json->readNow();
        QVERIFY(!json->linked(0));
        QVERIFY(json->linked(1));                                  // (Fans "linked": automatic, at fan 0's speed)
        QVERIFY(p->fans()[1].autoControl);
        percent(1, 100);
        json->readNow();
        QVERIFY(!json->linked(0) && !json->linked(1));
        QCOMPARE(file(u"pwm1"_s), 108);
        QCOMPARE(file(u"pwm2"_s), 255);
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setAuto(-1, dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        json->readNow();
        QVERIFY(!json->linked(0) && !json->linked(1));             // (nobody has a speed)
        QCOMPARE(p->handBackCommand(), (QStringList{ u"sh"_s, u"-c"_s, u"r=0; for f; do echo 2 > \"$f\" || r=1; done; exit $r"_s, u"sh"_s,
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
    // NBFC is started while Solwind drives them in place (no fan helper): the control loop writes nothing next to it, so they
    // aren't left at the last speed. A hand-back that fails is tried again at the next read
    void nbfcStartsMeanwhile()
    {
        for (const QString &how : { u"works"_s, u"fails"_s, u"refused, reads 2"_s, u"no speed files"_s, u"not writable"_s }) {
            const bool fails = how == u"fails"_s;
            int autos = 0;
            world();
            load(sharedFan, u"Test/shared"_s);
            percent(0, 50);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            auto *json = static_cast<JsonFan *>(p.get());
            json->readNow();
            const QString mode = hw + u"/pwm1_enable"_s;
            if (fails) QVERIFY(QFile::remove(mode) && QDir().mkpath(mode));       // (opening it for writing fails)
            // (automatic needs the mode file alone)
            if (how == u"no speed files"_s) QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner);
            if (how == u"not writable"_s) QFile::setPermissions(mode, QFile::ReadOwner);
            if (how.startsWith(u"refused"_s)) driverTakes = [&](const QString &f, const QByteArray &v) {
                if (f == mode && v == "2" && ++autos == 1) { put(f, "2"); return false; }
                return true;
            };
            put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(QCoreApplication::applicationPid()));
            json->readNow();
            if (how.startsWith(u"refused"_s)) {
                for (int n = 0; n < 3; ++n) json->readNow();
                driverTakes = nullptr;
                QCOMPARE(autos, 2);
            }
            if (fails) {
                QVERIFY(QDir().rmdir(mode));
                put(mode, "1");
                json->readNow();
            }
            if (how == u"not writable"_s) {
                QCOMPARE(file(u"pwm1_enable"_s), 1);
                QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner);
                json->readNow();
            }
            QCOMPARE(file(u"pwm1_enable"_s), 2);
            QVERIFY(p->fans()[0].autoControl);
            // Once: NBFC's program may use the same file from here on
            put(mode, "1");
            json->readNow();
            QCOMPARE(file(u"pwm1_enable"_s), 1);
        }
    }
    void noPermission()
    {
        world();
        QVERIFY(QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner));
        load(sharedFan, u"Test/shared"_s);
        QVERIFY(p->readOnly());
        percent(0, 50, u"Solwind can't write the fan speed: these files of the driver need a write permission: pwm1_enable, pwm1, pwm2"_s);
    }
    // A mode file that can only be written (dell_smm): what was asked is taken to hold, so a driven fan isn't shown on
    // automatic, one that doesn't turn is noticed, and automatic is written whenever it is asked for
    void writeOnlyMode()
    {
        world();
        put(hw + u"/fan1_input"_s, "2400");
        const QString mode = hw + u"/pwm1_enable"_s;
        const auto hide = [&] { QVERIFY(QFile::setPermissions(mode, QFile::WriteOwner)); };
        const auto now = [&] {
            [&] { QVERIFY(QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner)); }();
            const int v = file(u"pwm1_enable"_s);
            hide();
            return v;
        };
        put(mode, "1");                                          // (left by a solwindd that died)
        hide();
        QByteArray withRpm = sharedFan;
        withRpm.replace("\"pwm\": \"pwm1\" }", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\" }");
        load(withRpm, u"Test/shared"_s);
        QCOMPARE(now(), 2);
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 3'000'000;
        jf->now = [&] { return t; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        jf->readNow();
        QVERIFY(p->fans()[0].autoControl && p->fans()[1].autoControl);
        percent(0, 60);
        jf->readNow();
        QCOMPARE(now(), 1);
        QVERIFY(!p->fans()[0].autoControl);
        QCOMPARE(p->fans()[0].target, 60.0);
        QVERIFY(jf->linked(1));
        QCOMPARE(back.count(), 0);                               // (no firmware "took it back": nobody can see that)
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setAuto(-1, dn); }), QString());
        QCOMPARE(now(), 2);
        jf->readNow();
        QVERIFY(p->fans()[0].autoControl);
        percent(0, 60);
        put(hw + u"/fan1_input"_s, "0");
        for (int s = 0; s < 4; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 1);
        QCOMPARE(now(), 2);
    }
    // hp-wmi notes the new mode before it sends the command: a refused automatic reads 2, and the fan runs on. It isn't shown
    // on automatic, nor taken for one the firmware took back, and is written again when asked again; once it took, not any more
    void refusedAutomaticReadsAutomatic()
    {
        world();
        load(sharedFan, u"Test/shared"_s);                       // ("firmwareTakesOver")
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 3'000'000;
        jf->now = [&] { return t; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 60);
        const QString mode = hw + u"/pwm1_enable"_s;
        bool refused = true;
        int autos = 0;
        driverTakes = [&](const QString &f, const QByteArray &v) {
            if (f != mode || v != "2") return true;
            ++autos;
            if (refused) put(f, "2");
            return !refused;
        };
        const auto toAuto = [&] { return wait([&](FanPlugin::Done dn) { p->setAuto(-1, dn); }); };
        QVERIFY(!toAuto().isEmpty());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        for (int s = 0; s < 2; ++s) { t += 5000; jf->readNow(); }
        QVERIFY(!p->fans()[0].autoControl);
        QCOMPARE(back.count(), 0);
        refused = false;
        QCOMPARE(toAuto(), QString());
        QCOMPARE(toAuto(), QString());
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->releaseAll(dn); }), QString());
        driverTakes = nullptr;
        QCOMPARE(autos, 2);
        jf->readNow();
        QVERIFY(p->fans()[0].autoControl);
    }
    // Quitting: files that can't be written are no failed hand-back while no fan has a speed of Solwind's
    void releaseWithoutTheWritePermission()
    {
        world();
        const QString mode = hw + u"/pwm1_enable"_s;
        QVERIFY(QFile::setPermissions(mode, QFile::ReadOwner));
        load(sharedFan, u"Test/shared"_s);
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->releaseAll(dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        world();
        load(sharedFan, u"Test/shared"_s);
        percent(0, 60);
        QVERIFY(QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner));
        QVERIFY(!wait([&](FanPlugin::Done dn) { p->releaseAll(dn); }).isEmpty());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
    }
    // A driver that never tells its mode (the file can only be written): a switch to manual whose speed failed, and whose
    // way back failed too, is a fan Solwind may have left on manual, also when no speed is kept for it
    void releaseAfterAFailedWriteOfAnUntoldMode()
    {
        world();
        const QString mode = hw + u"/pwm1_enable"_s;
        load(sharedFan, u"Test/shared"_s);
        QVERIFY(QFile::setPermissions(mode, QFile::WriteOwner));
        static_cast<JsonFan *>(p.get())->readNow();
        driverTakes = [&](const QString &f, const QByteArray &v) { return f != hw + u"/pwm2"_s && (f != mode || v != "2"); };
        QVERIFY(!wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); }).isEmpty());
        driverTakes = nullptr;
        QVERIFY(QFile::setPermissions(mode, QFile::Permissions()));
        QVERIFY(!wait([&](FanPlugin::Done dn) { p->releaseAll(dn); }).isEmpty());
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
    // A driver whose speed file reads the speed the fan has, not the one asked for (hp-wmi: pwm<N> is worked out from the
    // RPM): a fan that doesn't turn reads 0 there too, and is handed back all the same
    void notTurningWithASpeedFileThatReadsZeroToo()
    {
        world();
        put(hw + u"/fan1_input"_s, "0");
        QByteArray withRpm = sharedFan;
        withRpm.replace("\"pwm\": \"pwm1\" }", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\" }");
        load(withRpm, u"Test/shared"_s);
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 1'000'000;
        jf->now = [&] { return t; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 60);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        for (int s = 0; s < 4; ++s) { put(hw + u"/pwm1"_s, "0"); jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 1);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // A fan asked for half its speed or more whose rpm file reads 0 for 15 s (3 reads at least): handed back, said once.
    // Not below half, not while it turns, not without enough reads, not without an rpm file.
    void notTurningHandsBack()
    {
        world();
        put(hw + u"/fan1_input"_s, "0");
        put(hw + u"/fan2_input"_s, "0");
        QByteArray withRpm = sharedFan;
        withRpm.replace("\"pwm\": \"pwm1\" }", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\" }")
               .replace("\"pwm\": \"pwm2\" }", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\" }");
        load(withRpm, u"Test/shared"_s);
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 1'000'000;
        jf->now = [&] { return t; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 60);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        for (int s = 0; s < 3; ++s) { jf->readNow(); t += 5000; }    // 0, 5, 10 s
        QCOMPARE(back.count(), 0);
        jf->readNow();                                               // 15 s, 4 reads
        QCOMPARE(back.count(), 1);
        QCOMPARE(back[0][0].toInt(), -1);                            // (one mode file: all of them)
        QVERIFY2(back[0][1].toString().startsWith(u"CPU Fan, GPU Fan didn't turn for 15 s"_s), qPrintable(back[0][1].toString()));
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // it turns: nothing
        percent(0, 60);
        put(hw + u"/fan1_input"_s, "2400");
        put(hw + u"/fan2_input"_s, "2300");
        for (int s = 0; s < 5; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 1);
        // below half: 0 RPM can be the fan's lowest speed
        put(hw + u"/fan1_input"_s, "0");
        put(hw + u"/fan2_input"_s, "0");
        percent(0, 45);
        for (int s = 0; s < 5; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 1);
        // a jump of 20 s with two reads isn't enough: the third is (the command reads once itself)
        percent(0, 60);
        QTest::qWait(20);                                            // (its read after it)
        t += 20000;
        jf->readNow();
        QCOMPARE(back.count(), 1);
        jf->readNow();
        QCOMPARE(back.count(), 2);
        // one mode file and only one fan still: both go back (one can't alone)
        percent(0, 60);
        put(hw + u"/fan2_input"_s, "2300");
        for (int s = 0; s < 4; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 3);
        QCOMPARE(back[2][0].toInt(), -1);
        QVERIFY2(back[2][1].toString().startsWith(u"CPU Fan didn't turn"_s), qPrintable(back[2][1].toString()));
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // without an rpm file: never
        load(sharedFan, u"Test/shared"_s);
        jf = static_cast<JsonFan *>(p.get());
        jf->now = [&] { return t; };
        QSignalSpy back2(p.get(), &FanPlugin::handedBack);
        percent(0, 80);
        for (int s = 0; s < 5; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back2.count(), 0);
        // an rpm file that isn't one
        QByteArray bad = withRpm;
        bad.replace("\"rpm\": \"fan1_input\"", "\"rpm\": \"pwm1\"");
        QCOMPARE(refused(bad, u"Test/shared"_s), u"fan.fans: \"pwm1\" is not a fan speed file (fan<N>_input)"_s);
    }
    // A hand-back that fails isn't said (no notice every 15 s); once it can be written, it goes and is said
    void notTurningHandBackFails()
    {
        world();
        put(hw + u"/fan1_input"_s, "0");
        QByteArray withRpm = sharedFan;
        withRpm.replace("\"pwm\": \"pwm1\" }", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\" }");
        load(withRpm, u"Test/shared"_s);
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 9'000'000;
        jf->now = [&] { return t; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 60);
        QVERIFY(QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner));   // (the write fails)
        jf->readNow();                                                       // (sees it can't write: still tries)
        for (int s = 0; s < 4; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 0);
        QVERIFY(QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner | QFile::WriteOwner));
        for (int s = 0; s < 4; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 1);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // One mode file per fan: only the fan that doesn't turn goes back
    // By the speed that is written, not the one asked for: with "minPercent" 100 (Acer's) a fan asked for 30 % is given
    // 255. A fan left on automatic isn't one of them, whatever the lowest speed is and whoever set it to manual
    void notTurningAtTheLowestSpeed()
    {
        world("it87");
        put(hw + u"/fan1_input"_s, "0");
        put(hw + u"/fan2_input"_s, "0");
        QByteArray full = perFan;
        full.replace("\"pwm\": \"pwm1\" }", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\" }")
            .replace("\"pwm\": \"pwm2\" }", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\" }")
            .replace("\"minPercent\": 0", "\"minPercent\": 100");
        load(full, u"Test/perfan"_s);
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 5'000'000;
        jf->now = [&] { return t; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 30);
        QCOMPARE(file(u"pwm1"_s), 255);
        for (int s = 0; s < 4; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 1);
        QCOMPARE(back[0][0].toInt(), 0);                             // (the second fan is on automatic: not it)
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        put(hw + u"/pwm2_enable"_s, "1");                            // another program's
        for (int s = 0; s < 5; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 1);
        QCOMPARE(file(u"pwm2_enable"_s), 1);
    }
    void notTurningPerFan()
    {
        world("it87");
        put(hw + u"/fan2_input"_s, "0");
        QByteArray withRpm = perFan;
        withRpm.replace("\"pwm\": \"pwm2\" }", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\" }");
        load(withRpm, u"Test/perfan"_s);
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 5'000'000;
        jf->now = [&] { return t; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 70);
        percent(1, 90);
        for (int s = 0; s < 4; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 1);
        QCOMPARE(back[0][0].toInt(), 1);
        QCOMPARE(file(u"pwm2_enable"_s), 2);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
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

    // Stable fan ids (Fans "id"): the plugin, the device the hwmon folder belongs to (its `device` link: subsystem and
    // folder name), the speed file; without a device link the hwmon name. The same after the driver moved to another
    // hwmon<n>
    void fanIds()
    {
        const auto ids = [&] {
            QStringList out;
            for (const FanPlugin::Fan &f : p->fans()) out << f.id;
            return out;
        };
        world();
        load(sharedFan, u"Test/shared"_s);
        QCOMPARE(ids(), (QStringList{ u"json:Test/shared:name/hp:pwm1"_s, u"json:Test/shared:name/hp:pwm2"_s }));
        world();
        const QString dev = root() + u"/sys/devices/platform/hp-wmi"_s;
        QVERIFY(QDir().mkpath(dev));
        QVERIFY(QDir().mkpath(root() + u"/sys/bus/platform"_s));
        QVERIFY(QFile::link(root() + u"/sys/bus/platform"_s, dev + u"/subsystem"_s));
        QVERIFY(QFile::link(dev, hw + u"/device"_s));
        load(sharedFan, u"Test/shared"_s);
        const QStringList want{ u"json:Test/shared:platform/hp-wmi:pwm1"_s, u"json:Test/shared:platform/hp-wmi:pwm2"_s };
        QCOMPARE(ids(), want);
        QCOMPARE(FanId::checkAll(want), QString());
        const QString old = hw;
        hw = root() + u"/sys/class/hwmon/hwmon9"_s;
        QVERIFY(QDir().rename(old, hw));
        QSignalSpy read(p.get(), &FanPlugin::statusRead);
        QVERIFY(read.wait(7000));
        QVERIFY(p->running());
        QCOMPARE(ids(), want);
        // back as another hwmon<n> of another device: the ids stay what they were (the core's state is kept under them)
        const QString other = root() + u"/sys/devices/platform/hp-wmi.1"_s;
        QVERIFY(QDir().mkpath(other));
        QVERIFY(QFile::link(root() + u"/sys/bus/platform"_s, other + u"/subsystem"_s));
        QVERIFY(QDir(hw).removeRecursively());
        hw = root() + u"/sys/class/hwmon/hwmon7"_s;
        put(hw + u"/name"_s, "hp");
        put(hw + u"/pwm1_enable"_s, "2");
        put(hw + u"/pwm1"_s, "0");
        put(hw + u"/pwm2"_s, "0");
        QVERIFY(QFile::link(other, hw + u"/device"_s));
        QVERIFY(read.wait(7000));
        QTRY_VERIFY_WITH_TIMEOUT(p->running(), 12000);
        QCOMPARE(ids(), want);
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
        // ... unless the driver itself has the speed files only on the boards it supports (hp-wmi): it writes on all of them
        tested.replace("\"minPercent\"", "\"driverKnowsBoards\": true, \"minPercent\"")
            .replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"").replace("\"pwm\": \"pwm2\"", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\"");
        QString why;
        QVERIFY(!JsonPlugin::parse(tested, u"Test/perfan"_s, &why)->createFan(*host, nullptr));   // (no RPM to see it by)
        put(hw + u"/fan1_input"_s, "2000");
        put(hw + u"/fan2_input"_s, "2000");
        load(tested, u"Test/perfan"_s);
        QCOMPARE(p->trust(), FanPlugin::Trust::WriteTested);
        percent(0, 60);
        QCOMPARE(file(u"pwm1"_s), 153);
        QCOMPARE(p->handBackCommand().mid(4), (QStringList{ hw + u"/pwm1_enable"_s, hw + u"/pwm2_enable"_s }));
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->releaseAll(dn); }), QString());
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
    // ---------- fans without a pwm<N> ----------
    // A target in RPM: per cent of the driver's top speed, never outside what the driver takes; 0 is only "automatic"
    void rpmTarget()
    {
        lenovo();
        put(hw + u"/fan1_target"_s, "3000");                      // (left by a solwindd that died)
        load(rpmFan, u"Test/rpm"_s);
        auto *jf = static_cast<JsonFan *>(p.get());
        QCOMPARE(file(u"fan1_target"_s), 0);
        QVERIFY(p->fans()[0].autoControl && p->fans()[1].autoControl);
        QCOMPARE(p->fans()[0].current, 50.0);                      // its RPM of the top one: the target doesn't say it
        QCOMPARE(jf->minPercent(0), 30);                           // 1600 of 5200
        QCOMPARE(jf->minPercent(1), 31);
        percent(0, 60);
        jf->readNow();
        QCOMPARE(file(u"fan1_target"_s), 3120);
        QCOMPARE(file(u"fan2_target"_s), 0);
        QVERIFY(!p->fans()[0].autoControl && p->fans()[1].autoControl);
        QCOMPARE(p->fans()[0].target, 60.0);
        QVERIFY(!jf->linked(1));
        percent(0, 0);                                             // the slowest it takes, not automatic
        QCOMPARE(file(u"fan1_target"_s), 1600);
        percent(1, 100);
        QCOMPARE(file(u"fan2_target"_s), 4800);
        jf->readNow();
        QCOMPARE(p->fans()[1].current, 100.0);                     // (no rpm file: what was asked)
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setAuto(0, dn); }), QString());
        QCOMPARE(file(u"fan1_target"_s), 0);
        QCOMPARE(file(u"fan2_target"_s), 4800);
        const QStringList cmd = p->handBackCommand();
        QCOMPARE(QProcess::execute(cmd.first(), cmd.mid(1)), 0);
        QCOMPARE(file(u"fan2_target"_s), 0);
        // A top speed the driver doesn't tell: nothing is guessed, and the fan doesn't stay at the speed before
        percent(0, 60);
        put(hw + u"/fan1_max"_s, "x");
        percent(0, 80, u"fan1_min / fan1_max don't say which speeds this fan takes"_s);
        QCOMPARE(file(u"fan1_target"_s), 0);
        // The file is missing: not this plugin's driver
        QVERIFY(QFile::remove(hw + u"/fan1_max"_s));
        QVERIFY(FanDriver::find(spec->fanSpec(), host->paths()).isEmpty());
    }
    // A boost: added to the firmware's speed, so 0 % is only as slow as automatic - and still not the file's 0
    // msi-ec's cooler_boost: a switch in the platform device's folder, full speed or the firmware
    void fullSpeedSwitch()
    {
        const QByteArray json = R"({ "solwind": 1, "id": "Test/full", "kind": "fan", "version": "1", "fan": { "trust": "writeTested",
            "testedBoards": ["8BBD"], "platform": "msi-ec", "zeroIsAutomatic": true, "fans": [ { "name": "All fans", "pwm": "cooler_boost" } ] } })";
        world();
        const QString boost = root() + u"/sys/devices/platform/msi-ec/cooler_boost"_s;
        QString why;
        QVERIFY(!JsonPlugin::parse(json, u"Test/full"_s, &why)->createFan(*host, nullptr));   // (no msi-ec here)
        put(boost, "off");
        load(json, u"Test/full"_s);
        QVERIFY(!p->canSetSpeeds());
        QVERIFY(p->fans()[0].autoControl);
        QCOMPARE(p->fans()[0].id, u"json:Test/full:platform/msi-ec:cooler_boost"_s);
        percent(0, 100);
        QCOMPARE(read(boost), QByteArray("on"));
        QVERIFY(!p->fans()[0].autoControl);
        QCOMPARE(p->fans()[0].target, 100.0);
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setAuto(0, dn); }), QString());
        QCOMPARE(read(boost), QByteArray("off"));
        // Its key turned it on: not Solwind's, so nothing is taken for a speed that has to go back
        put(boost, "on");
        fan()->readNow();
        QVERIFY(p->fans()[0].autoControl);
        QProcess sh;
        const QStringList back = p->handBackCommand();
        sh.start(back.first(), back.mid(1));
        QVERIFY(sh.waitForFinished(5000) && sh.exitCode() == 0);
        QCOMPARE(read(boost), QByteArray("off"));
        QCOMPARE(refused(with(json, "\"zeroIsAutomatic\": true", "\"minPercent\": 0, \"zeroIsAutomatic\": true"), u"Test/full"_s),
                 u"fan: \"cooler_boost\" has no speeds: no \"pwmMax\" and no \"minPercent\""_s);
        QCOMPARE(refused(with(json, "\"platform\": \"msi-ec\"", "\"hwmon\": { \"name\": \"msi\" }"), u"Test/full"_s),
                 u"fan: \"cooler_boost\" is one switch for all fans: \"platform\", \"zeroIsAutomatic\" and one fan"_s);
        QCOMPARE(refused(with(json, "cooler_boost", "fan1_boost"), u"Test/full"_s), u"fan: \"platform\" only goes with cooler_boost"_s);
    }
    // A fan somebody else set (the fan helper at 100 %, another program): its speed is what it runs at, not "-1 %"
    void setByAnother()
    {
        world();
        load(sharedFan, u"Test/shared"_s);
        put(hw + u"/pwm1"_s, "255");
        put(hw + u"/pwm1_enable"_s, "1");
        fan()->readNow();
        QVERIFY(!p->fans()[0].autoControl);
        QCOMPARE(p->fans()[0].target, 100.0);
    }
    // Fans only some laptops have, and the RPM in another driver's folder
    void optionalFansAndTheirRpm()
    {
        QByteArray json = with(curveFan, "\"pwm2_auto_point{p}_pwm\" }", "\"pwm2_auto_point{p}_pwm\", \"rpm\": \"fan2_input\" }, "
                                         "{ \"name\": \"Mid Fan\", \"pwm\": \"pwm3_auto_point{p}_pwm\", \"rpm\": \"fan3_input\", \"optional\": true }");
        json = with(json, "\"minPercent\": 20", "\"minPercent\": 20, \"rpmHwmon\": \"asus\"");
        asus();
        load(json, u"Test/curve"_s);
        QCOMPARE(p->fans().size(), 2);                             // (this one has no third)
        QCOMPARE(fan()->hwmonName(), u"asus"_s);                  // where a client finds the RPM
        QCOMPARE(refused(with(json, "\"minPercent\": 20", "\"driverKnowsBoards\": true, \"minPercent\": 20"), u"Test/curve"_s), u"fan: \"driverKnowsBoards\" needs the RPM in the driver's own folder, not in \"rpmHwmon\""_s);
        asus();
        const QString other = root() + u"/sys/class/hwmon/hwmon9"_s;
        put(other + u"/name"_s, "asus");
        put(other + u"/fan2_input"_s, "2400");
        put(other + u"/fan3_input"_s, "0");
        put(hw + u"/pwm3_enable"_s, "2");
        for (int k = 1; k <= 8; ++k) put(hw + u"/pwm3_auto_point%1_pwm"_s.arg(k), "10");
        load(json, u"Test/curve"_s);
        QCOMPARE(p->fans().size(), 3);
        qint64 clock = 0;
        fan()->now = [&] { return clock; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(1, 60);
        percent(2, 60);
        QCOMPARE(file(u"pwm3_auto_point8_pwm"_s), 153);
        // The third one doesn't turn (its RPM is the other driver's): given back, the others stay
        for (int i = 0; i < 6; ++i) { clock += 4000; fan()->readNow(); }
        QTRY_COMPARE(back.count(), 1);
        QCOMPARE(back[0][0].toInt(), 2);
        QCOMPARE(file(u"pwm3_enable"_s), 3);                      // (reset: the factory's curve)
        QCOMPARE(file(u"pwm2_enable"_s), 1);
        QCOMPARE(refused(with(json, "{ \"name\": \"CPU Fan\", ", "{ \"name\": \"CPU Fan\", \"optional\": true, "), u"Test/curve"_s),
                 u"fan.fans: the \"optional\" fans come last, after at least one that is always there"_s);
    }
    // A board where the driver's automatic stops the fans: only read, whatever was tested
    void unsafeBoard()
    {
        const QByteArray json = with(sharedFan, "\"pwmMax\": 255,", "\"pwmMax\": 255, \"unsafeBoards\": [\"8BBD\"],");
        world();
        load(json, u"Test/shared"_s);
        QCOMPARE(p->trust(), FanPlugin::Trust::ReadOnly);
        QVERIFY(fan()->unsafeHere());
        spec->setTesting();
        QVERIFY(!spec->fanSpec().mayWrite(host->p));
        world("hp", "8A44");
        load(json, u"Test/shared"_s);
        QCOMPARE(p->trust(), FanPlugin::Trust::WriteTested);
    }
    void boost()
    {
        world("alienware_wmi");
        for (const char *f : { "fan1_boost", "fan2_boost" }) put(hw + u'/' + QLatin1String(f), "0");
        put(hw + u"/fan1_input"_s, "0");
        put(hw + u"/fan1_max"_s, "5000");
        load(boostFan, u"Test/boost"_s);
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 7'000'000;
        jf->now = [&] { return t; };
        QCOMPARE(jf->minPercent(0), 0);
        percent(0, 0);
        QCOMPARE(file(u"fan1_boost"_s), 1);
        jf->readNow();
        QVERIFY(!p->fans()[0].autoControl);
        percent(1, 100);
        QCOMPARE(file(u"fan2_boost"_s), 255);
        percent(0, 60);
        QCOMPARE(file(u"fan1_boost"_s), 153);
        put(hw + u"/fan1_input"_s, "4000");
        jf->readNow();
        QCOMPARE(p->fans()[0].current, 80.0);                      // how fast it runs, not the boost
        // it stands still at a boost of half and more: handed back, the other one stays
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        put(hw + u"/fan1_input"_s, "0");
        for (int s = 0; s < 4; ++s) { jf->readNow(); t += 5000; }
        QCOMPARE(back.count(), 1);
        QCOMPARE(file(u"fan1_boost"_s), 0);
        QCOMPARE(file(u"fan2_boost"_s), 255);
    }
    // The firmware's own curve: every point first, then the switch that applies them; back with the driver's reset
    void firmwareCurve()
    {
        asus();
        load(curveFan, u"Test/curve"_s);
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 4'000'000;
        jf->now = [&] { return t; };
        // (asus-wmi reads 1 or 2, never the 3 that was written)
        const auto shown = [&] {
            for (const QString &f : { u"pwm1_enable"_s, u"pwm2_enable"_s }) if (file(f) == 3) put(hw + u'/' + f, "2");
        };
        shown();
        jf->readNow();
        WriteOrder w(hw);
        percent(0, 60);
        QCOMPARE(w.take(), points(1) << u"pwm1_enable"_s);
        for (const QString &f : points(1)) QCOMPARE(file(f), 153);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(file(u"pwm1_auto_point1_temp"_s), 38);            // the temperatures stay
        QCOMPARE(file(u"pwm2_auto_point1_pwm"_s), 20);
        QCOMPARE(file(u"pwm2_enable"_s), 2);
        jf->readNow();
        QVERIFY(!p->fans()[0].autoControl && p->fans()[1].autoControl);
        QCOMPARE(p->fans()[0].current, 60.0);
        QCOMPARE(p->fans()[1].current, 0.0);                       // (a curve's first point isn't the fan's speed)
        // A new speed needs the switch again: the driver only keeps the points until then
        percent(0, 10);
        QCOMPARE(w.take(), points(1) << u"pwm1_enable"_s);
        QCOMPARE(file(u"pwm1_auto_point8_pwm"_s), 51);             // minPercent 20
        // Back: the factory curve is read (3), applied (1), and left to the firmware (3)
        percent(1, 70);
        w.take();
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setAuto(0, dn); }), QString());
        // (asus-wmi's automatic takes the other fan along: that one is written again after it)
        QCOMPARE(w.take(), (QStringList{ u"pwm1_enable"_s, u"pwm1_enable"_s, u"pwm1_enable"_s } << points(2) << u"pwm2_enable"_s));
        QCOMPARE(file(u"pwm1_enable"_s), 3);
        QCOMPARE(file(u"pwm2_enable"_s), 1);
        // A fan that is back already isn't written again with the other one's next speed
        shown();
        jf->readNow();
        w.take();
        percent(1, 80);
        QCOMPARE(w.take(), points(2) << u"pwm2_enable"_s);
        // The same without this process
        const QStringList cmd = p->handBackCommand();
        QCOMPARE(cmd.mid(4), (QStringList{ hw + u"/pwm1_enable"_s, hw + u"/pwm2_enable"_s }));
        w.take();
        QCOMPARE(QProcess::execute(cmd.first(), cmd.mid(1)), 0);
        QCOMPARE(w.take(), (QStringList{ u"pwm1_enable"_s, u"pwm1_enable"_s, u"pwm1_enable"_s,
                                         u"pwm2_enable"_s, u"pwm2_enable"_s, u"pwm2_enable"_s }));
        QCOMPARE(file(u"pwm2_enable"_s), 3);
    }
    // The hand-back command says when it didn't work (solwindd --hand-back tries again then), whichever fan it was, and
    // a curve whose factory points couldn't be applied isn't back: "automatic" alone may leave the last one running
    void handBackCommandSaysFailure()
    {
        lenovo();
        load(rpmFan, u"Test/rpm"_s);
        percent(1, 60);
        QStringList cmd = p->handBackCommand();
        QVERIFY(QFile::remove(hw + u"/fan1_target"_s) && QDir().mkpath(hw + u"/fan1_target"_s));
        QVERIFY(QProcess::execute(cmd.first(), cmd.mid(1)) != 0);
        QCOMPARE(file(u"fan2_target"_s), 0);
        asus();
        load(curveFan, u"Test/curve"_s);
        cmd = p->handBackCommand();
        // (a driver that refuses the switch to manual: an echo that fails for 1)
        cmd[2].prepend(u"echo() { [ \"$1\" != 1 ] && printf '%s\\n' \"$1\"; }; "_s);
        QVERIFY(QProcess::execute(cmd.first(), cmd.mid(1)) != 0);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(file(u"pwm2_enable"_s), 2);
    }
    // A driver that keeps only multiples of fan<N>_div (Lenovo: 100, rounded down): written rounded up, so the fan never
    // runs slower than asked, than the plugin's limit, or on automatic
    void rpmSteps()
    {
        lenovo();
        put(hw + u"/fan1_div"_s, "100");
        put(hw + u"/fan1_min"_s, "1550");
        put(hw + u"/fan1_max"_s, "5250");
        load(rpmFan, u"Test/rpm"_s);
        percent(0, 60);                                            // 3150
        QCOMPARE(file(u"fan1_target"_s), 3200);
        percent(0, 0);
        QCOMPARE(file(u"fan1_target"_s), 1600);
        percent(0, 100);
        QCOMPARE(file(u"fan1_target"_s), 5200);
        put(hw + u"/fan1_min"_s, "0");
        percent(0, 0);
        QCOMPARE(file(u"fan1_target"_s), 100);                     // (1 would be kept as 0: automatic)
    }
    // A point that can't be written: the curve before may still run, so the fan goes back
    void curveHalfWritten()
    {
        asus();
        load(curveFan, u"Test/curve"_s);
        percent(0, 60);
        const QString fifth = hw + u"/pwm1_auto_point5_pwm"_s;
        QVERIFY(QFile::remove(fifth));
        QVERIFY(QDir().mkpath(fifth));                             // (opening it for writing fails)
        QString error = wait([&](FanPlugin::Done dn) { p->setPercent(0, 80, dn); });
        QVERIFY(!error.isEmpty() && error != u"no answer"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 3);
    }
    // A hand-back that failed: what the switch says then ("automatic", with the last curve still running) isn't believed
    void curveHandBackFails()
    {
        asus();
        load(curveFan, u"Test/curve"_s);
        percent(0, 60);
        const QString mode = hw + u"/pwm1_enable"_s;
        QVERIFY(QFile::remove(mode) && QDir().mkpath(mode));       // (opening it for writing fails)
        const QString error = wait([&](FanPlugin::Done dn) { p->setAuto(0, dn); });
        QVERIFY(!error.isEmpty() && error != u"no answer"_s);
        QVERIFY(QDir().rmdir(mode));
        put(mode, "2");
        static_cast<JsonFan *>(p.get())->readNow();
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setAuto(0, dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 3);
    }
    // Left by a solwindd that died between the points and the switch: the driver says "automatic" then, and the last
    // curve still runs. "Automatic" is no proof here: always handed back
    void curveLeftBehind()
    {
        asus();
        for (const QString &f : points(1)) put(hw + u'/' + f, "60");
        load(curveFan, u"Test/curve"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 3);
        QCOMPARE(file(u"pwm2_enable"_s), 3);
    }
    // While a speed is being written the driver says "automatic" for a moment (and a speed the fan helper holds for up to
    // a second isn't there yet): not taken for the firmware
    void justWrittenIsNoTakeover()
    {
        asus();
        load(curveFan, u"Test/curve"_s);
        auto *jf = static_cast<JsonFan *>(p.get());
        qint64 t = 6'000'000;
        jf->now = [&] { return t; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        percent(0, 60);
        put(hw + u"/pwm1_enable"_s, "2");
        t += 1500;
        jf->readNow();
        QCOMPARE(back.count(), 0);
        QVERIFY(!p->fans()[0].autoControl);                        // (or the control would write it again, and nobody hear of it)
        t += 1500;
        jf->readNow();
        QCOMPARE(back.count(), 1);
        QCOMPARE(back[0][0].toInt(), 0);
    }
    void newWaysRefusals()
    {
        const QString rpm = u"Test/rpm"_s, curve = u"Test/curve"_s;
        QCOMPARE(refused(with(rpmFan, "\"zeroIsAutomatic\": true,", ""), rpm), u"fan: \"mode\" is missing"_s);
        QCOMPARE(refused(with(rpmFan, "\"zeroIsAutomatic\": true,", R"("zeroIsAutomatic": true, "mode": { "file": "pwm1_enable", "manual": 1, "auto": 2 },)"), rpm),
                 u"fan: either \"mode\" or \"zeroIsAutomatic\" says how the fans go back to automatic, not both"_s);
        // On pwm<N> 0 is a fan that stands still
        QCOMPARE(refused(with(perFan, R"("mode": { "file": "pwm{n}_enable", "manual": 1, "auto": 2 })", "\"zeroIsAutomatic\": true"), u"Test/perfan"_s),
                 u"fan: \"zeroIsAutomatic\" only goes with fan<N>_target and fan<N>_boost"_s);
        QCOMPARE(refused(with(rpmFan, "\"fan2_target\"", "\"fan2_boost\""), rpm), u"fan.fans: \"fan2_boost\" is another kind of speed file than \"fan1_target\""_s);
        QCOMPARE(refused(with(rpmFan, "\"minPercent\"", "\"pwmMax\": 255, \"minPercent\""), rpm),
                 u"fan: \"pwmMax\" doesn't go with fan<N>_target (the driver's fan<N>_max is its top value)"_s);
        // A curve written over must come back; other files have none
        QCOMPARE(refused(with(curveFan, ", \"reset\": 3", ""), curve),
                 u"fan.mode: \"reset\" is missing (the value that brings the firmware's own curve back)"_s);
        QCOMPARE(refused(with(perFan, "\"auto\": 2", "\"auto\": 2, \"reset\": 3"), u"Test/perfan"_s),
                 u"fan.mode: \"reset\" only goes with pwm<N>_auto_point{p}_pwm"_s);
        QCOMPARE(refused(with(curveFan, "\"reset\": 3", "\"reset\": 1"), curve), u"fan.mode: \"manual\" and \"reset\" must differ"_s);
        // The switch of one fan with the speed of another: the first would stay on manual, and nobody drive it
        const QString order = u"fan.fans: \"%1\" is fan %2 of the list, so pwm{n}_enable is pwm%2_enable: list the fans by their numbers, without a gap"_s;
        QCOMPARE(refused(with(perFan, "\"pwm\": \"pwm2\"", "\"pwm\": \"pwm3\""), u"Test/perfan"_s), order.arg(u"pwm3"_s).arg(2));
        QCOMPARE(refused(with(curveFan, R"({ "name": "CPU Fan", "pwm": "pwm1_auto_point{p}_pwm" }, )", ""), curve), order.arg(u"pwm2_auto_point{p}_pwm"_s).arg(1));
        QCOMPARE(refused(with(curveFan, "\"pwm{n}_enable\"", "\"pwm1_enable\""), curve),
                 u"fan.mode: every curve has a switch of its own: \"pwm2_auto_point{p}_pwm\" needs pwm2_enable (\"file\": \"pwm{n}_enable\")"_s);
        QCOMPARE(refused(with(curveFan, "\"pwm1_auto_point{p}_pwm\"", "\"pwm1_auto_point1_pwm\""), curve),
                 u"fan.fans: \"pwm1_auto_point1_pwm\" is not a speed file (pwm<N>, fan<N>_target, fan<N>_boost, pwm<N>_auto_point{p}_pwm or cooler_boost)"_s);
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
