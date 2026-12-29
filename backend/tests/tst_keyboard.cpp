// KeyboardController against fake /sys trees: the saved colour written again at start, writing (colour first, then
// brightness; turning a dark light on; the brightness read again after Fn; no permission), effects only where tested,
// a write error stopping the effect and the recovery after it, the fix after waking up, quitting, a read-only
// controller, the permission actions (never run: the fake pkexec only logs), one read at a time, the theme's colours
// given from outside, a light no plugin takes, ASUS TUF's write-only colour, zones named "kbd_backlight-<zone>" and the
// permission rule's cover of them.
#include "RealPlugin.h"
#include "TestEnv.h"
#include "core/I18n.h"
#include "core/JsonKeyboard.h"
#include "core/KeyboardController.h"
#include "core/KeyboardParse.h"
#include "core/KeyboardRule.h"
#include "core/KeyboardScan.h"
#include "core/KeyboardText.h"
#include "core/Settings.h"
#include "core/WriteBlocked.h"

#include <QJsonDocument>
#include <QSemaphore>
#include <QSignalSpy>
#include <QStandardPaths>

#include <atomic>
#include <memory>
#include <mutex>

#include <fnmatch.h>

using namespace Qt::StringLiterals;

// The recovery's timing without waiting for it (KeyboardController lets this struct in, as phase4_probe's)
struct KeyboardProbe {
    static void schedule(KeyboardController &k) { k.scheduleRecover(); }
    static int interval(const KeyboardController &k) { return k.m_recover.interval(); }
    static bool scheduled(const KeyboardController &k) { return k.m_recover.isActive(); }
    static void stop(KeyboardController &k) { k.m_recover.stop(); }
    static int tries(const KeyboardController &k) { return k.m_recoverTries; }
    static void healthyMinuteSoon(KeyboardController &k) { k.m_healthy.setInterval(1); k.m_healthy.start(); }
    // The I/O thread waits, as in a write that hangs in a driver, until the returned semaphore is released
    static std::shared_ptr<QSemaphore> holdIo(KeyboardController &k)
    {
        auto gate = std::make_shared<QSemaphore>();
        QMetaObject::invokeMethod(k.m_io, [gate] { gate->acquire(); }, Qt::QueuedConnection);
        return gate;
    }
};

class TstKeyboard : public QObject
{
    Q_OBJECT

    const RealPlugin hpSingle{ u"HP/hp-wmi-keyboard"_s }, hpZones{ u"HP/hp-wmi-keyboard-zones"_s }, hpRgbZones{ u"HP/hp-wmi-rgb-zones"_s };
    // ASUS TUF, Casper Excalibur and Clevo (tuxedo-drivers), as their plugin files describe them
    static std::unique_ptr<KeyboardPlugin> plugin(const char *json)
    {
        QString why;
        auto p = parseKeyboard(QJsonDocument::fromJson(json).object(), &why);
        if (!p) qWarning("%s", qPrintable(why));
        return p;
    }
    const std::unique_ptr<KeyboardPlugin> tuf =
        plugin(R"({"backend":"asus-tuf","lights":"single","rgb":true,"colorFormat":"asus-mode","atStart":"always"})");
    const std::unique_ptr<KeyboardPlugin> casper =
        plugin(R"({"backend":"led-zoned","lights":"zoned","driver":"excalibur-wmi","rgb":true,"atStart":"whenStaticAndOn"})");
    const std::unique_ptr<KeyboardPlugin> clevoOne =
        plugin(R"({"backend":"led-rgb","lights":"single","driver":"tuxedo_keyboard","rgb":true,"atStart":"whenStaticAndOn"})");
    const std::unique_ptr<KeyboardPlugin> clevoThree =
        plugin(R"({"backend":"led-zoned","lights":"zoned","driver":"tuxedo_keyboard","rgb":true,"atStart":"whenStaticAndOn"})");

    std::unique_ptr<FakeWorld> w;
    std::unique_ptr<Settings> settings;
    I18n i18n;
    std::unique_ptr<KeyboardController> k;

    QString leds() const { return w->sysRoot() + u"/sys/class/leds/"_s; }
    // A light: brightness, (RGB) multi_index / multi_intensity / multi_max_intensity, a driver link
    QString light(const QString &name, const QString &driver, const QString &brightness, const QString &intensity = QString(),
                  bool writableFiles = true, const QString &max = u"255"_s)
    {
        const QString d = leds() + name;
        auto file = [&](const QString &f, const QString &v, bool rw) {
            FakeWorld::writeAt(d + u'/' + f, v.toUtf8() + '\n');
            QFile(d + u'/' + f).setPermissions(rw ? QFile::ReadOwner | QFile::WriteOwner : QFile::ReadOwner);
        };
        file(u"brightness"_s, brightness, writableFiles);
        file(u"max_brightness"_s, max, false);
        if (!intensity.isNull()) {
            file(u"multi_index"_s, u"red green blue"_s, false);
            file(u"multi_intensity"_s, intensity, writableFiles);
            file(u"multi_max_intensity"_s, u"255 255 255"_s, false);
        }
        const QString drv = w->sysRoot() + u"/sys/bus/platform/drivers/"_s + driver;
        QDir().mkpath(drv);
        QDir().mkpath(d + u"/device"_s);
        QFile::link(drv, d + u"/device/driver"_s);
        return d;
    }
    static QString content(const QString &path)
    {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).trimmed() : u"<unreadable>"_s;
    }
    // HP's four zone lights under these names (the function part), each with its own starting colour
    QStringList zoneLights(const QStringList &names, const QString &driver = u"hp-wmi"_s)
    {
        QStringList out;
        for (const QString &n : names) out << light(n, driver, u"100"_s, u"1 2 3"_s);
        return out;
    }
    // The rgb_zones files of other hp-wmi modules
    QString rgbZoneFiles()
    {
        const QString z = w->sysRoot() + u"/sys/devices/platform/hp-wmi/rgb_zones/"_s;
        for (const char *n : { "zone00", "zone01", "zone02", "zone03" }) FakeWorld::writeAt(z + QString::fromLatin1(n), "010203\n");
        QDir().mkpath(w->sysRoot() + u"/sys/bus/platform/drivers/hp-wmi"_s);
        QFile::link(w->sysRoot() + u"/sys/bus/platform/drivers/hp-wmi"_s, w->sysRoot() + u"/sys/devices/platform/hp-wmi/driver"_s);
        return z;
    }
    // asus-wmi's light: brightness 0..3, and the colour in kbd_rgb_mode
    QString asusTuf()
    {
        const QString d = light(u"asus::kbd_backlight"_s, u"asus-nb-wmi"_s, u"2"_s, QString(), true, u"3"_s);
        FakeWorld::writeAt(d + u"/kbd_rgb_mode"_s, "");
        QFile(d + u"/kbd_rgb_mode"_s).setPermissions(QFile::WriteOwner);   // write-only, as the kernel's
        return d;
    }
    static QString modeLine(const QString &d)                              // (opened up to see what arrived)
    {
        QFile(d + u"/kbd_rgb_mode"_s).setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        return content(d + u"/kbd_rgb_mode"_s);
    }
    // excalibur-wmi's four lights, in the order detection finds them
    QStringList casperLights(bool writableFiles = true)
    {
        QStringList out;
        for (const char *z : { "corners", "left", "middle", "right" })
            out << light(u"excalibur::kbd_backlight-"_s + QLatin1String(z), u"excalibur-wmi"_s, u"200"_s, u"1 2 3"_s, writableFiles);
        return out;
    }
    static QStringList contents(const QStringList &dirs, const QString &file = u"/multi_intensity"_s)
    {
        QStringList out;
        for (const QString &d : dirs) out << content(d + file);
        return out;
    }
    void saved(const QByteArray &kbdJson)
    {
        FakeWorld::writeAt(w->settingsHome() + u"/solwind/settings.json"_s, "{\"version\":1,\"configs\":{},\"kbd\":" + kbdJson + "}");
    }
    void make(bool control = true)
    {
        settings = std::make_unique<Settings>(w->settingsHome() + u"/solwind"_s);
        settings->load();
        i18n.savedLanguage = [this] { return settings->uiLang(); };
        Paths p;
        p.sysRoot = w->sysRoot();
        p.udevRoot = w->cct() + u"/udev"_s;
        p.appDir = QStringLiteral(SOLWIND_SOURCE_APP_DIR);
        k = std::make_unique<KeyboardController>(p, *settings, i18n, control);
        QList<const KeyboardPlugin *> plugins{ hpZones.light(), hpRgbZones.light(), hpSingle.light(), tuf.get(), casper.get(),
                                              clevoOne.get(), clevoThree.get() };
        plugins.removeAll(nullptr);
        k->setPlugins(plugins);                                  // (the HP ones in their priorities' order)
        k->start();
        QTRY_VERIFY(k->ready());
    }

private slots:
    // A light outside /sys that comes a moment later (OpenRGB's server starting): looked for again, the saved colour on it
    void externalLightComesLater()
    {
        struct Late : KeyboardPlugin {
            QString id() const override { return u"late"_s; }
            bool rgb() const override { return true; }
            QList<KbdLight> match(const KbdCandidates &c) const override
            {
                for (const KbdLight &l : c.leds) if (l.driver == u"late"_s) return { l };
                return {};
            }
            bool writable(const QList<KbdLight> &) const override { return true; }
            AtStart atStart() const override { return AtStart::Always; }
            QList<KbdLight> externalLights() const override
            {
                if (++asked < 2) return {};
                KbdLight l;
                l.name = u"Late"_s;
                l.driver = u"late"_s;
                l.path = u"late:0"_s;
                l.v = { { u"brightness"_s, u"255"_s }, { u"max_brightness"_s, u"255"_s } };
                return { l };
            }
            bool externalPending() const override { return asked < 2; }
            bool ownsPath(const QString &path) const override { return path.startsWith(u"late:"_s); }
            QString writeExternal(const QString &path, const QString &value) const override
            {
                const std::lock_guard l(lock);
                written << path + u'=' + value;
                return QString();
            }
            mutable std::atomic<int> asked{ 0 };
            mutable std::mutex lock;
            mutable QStringList written;
        } late;
        FakeWorld world;
        world.applyToThisProcess();
        Settings set(world.settingsHome() + u"/solwind"_s);
        set.load();
        set.setKbd({ { u"color"_s, u"#102030"_s } });
        I18n in;
        Paths p;
        p.sysRoot = world.sysRoot() + u"/empty"_s;
        p.udevRoot = world.cct() + u"/udev"_s;
        KeyboardController c(p, set, in, true);
        c.setPlugins({ &late });
        c.start();
        QTRY_VERIFY(c.ready());
        QVERIFY(!c.available());
        QTRY_VERIFY_WITH_TIMEOUT(c.available(), 6000);
        QCOMPARE(c.name(), u"Late"_s);
        const auto written = [&] { const std::lock_guard l(late.lock); return late.written; };
        QTRY_VERIFY(!written().isEmpty());
        QCOMPARE(written().value(0), u"late:0/multi_intensity=16 32 48"_s);
    }
    void init()
    {
        k.reset();
        settings.reset();
        w = std::make_unique<FakeWorld>();
        w->applyToThisProcess();
        QVERIFY(QStandardPaths::findExecutable(u"pkexec"_s).startsWith(QStringLiteral(FAKE_DIR)));
    }
    void cleanup() { k.reset(); settings.reset(); }

    // ---------- start: the saved colour written again ----------
    void startAppliesTheSavedColour()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"color\": \"#ff0000\", \"effect\": \"static\"}");
        make();
        QCOMPARE(k->backend(), u"led-rgb"_s);
        QTRY_COMPARE(content(d + u"/multi_intensity"_s), u"255 0 0"_s);
        QCOMPARE(content(d + u"/brightness"_s), u"200"_s);       // untouched
        QCOMPARE(Qml::hex(k->color()), u"#FF0000"_s);
    }
    void startLeavesALightThatIsOff()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"0"_s, u"10 20 30"_s);
        saved("{\"color\": \"#ff0000\"}");
        make();
        QTest::qWait(300);
        QCOMPARE(content(d + u"/multi_intensity"_s), u"10 20 30"_s);   // turned off with Fn: writing must not turn it on
        QCOMPARE(Qml::hex(k->color()), u"#0A141E"_s);                   // the colour it shows
    }

    // ---------- writing: the values, colour before brightness, one waiting write ----------
    void colourFirstThenBrightness()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        make();
        QSignalSpy wrote(k.get(), &KeyboardController::wrote);
        k->setBrightness(100);
        k->setColor(QColor::fromString(u"#0000ff"));
        QTRY_COMPARE(wrote.count(), 1);                          // one flush (80 ms) for both
        QCOMPARE(wrote[0][0].toStringList(), (QStringList{ d + u"/multi_intensity"_s, u"0 0 255"_s, d + u"/brightness"_s, u"100"_s }));
        QCOMPARE(content(d + u"/brightness"_s), u"100"_s);
        QCOMPARE(settings->kbd().color, u"#0000FF"_s);
    }
    void aColourTurnsADarkLightOn()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"0"_s, u"10 20 30"_s);
        make();
        k->setColor(QColor::fromString(u"#ff0000"));
        QTRY_COMPARE(content(d + u"/brightness"_s), u"255"_s);
        QCOMPARE(content(d + u"/multi_intensity"_s), u"255 0 0"_s);
    }
    void brightnessReadAgainAfterFn()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        make();
        FakeWorld::writeAt(d + u"/brightness"_s, "0\n");        // the key turned it off behind our back
        const qint64 later = QDateTime::currentMSecsSinceEpoch() + 2000;
        k->now = [later] { return later; };                       // what we know is older than a second
        k->setColor(QColor::fromString(u"#00ff00"));
        QTRY_COMPARE(content(d + u"/brightness"_s), u"255"_s);
        QCOMPARE(k->brightness(), 255);
    }
    void withoutPermissionNothingChanges()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s, false);
        make();
        QVERIFY(!k->writable());
        QSignalSpy wrote(k.get(), &KeyboardController::wrote);
        const QColor before = k->color();
        k->setColor(QColor::fromString(u"#00ff00"));
        k->setBrightness(10);
        QTest::qWait(300);
        QCOMPARE(wrote.count(), 0);
        QCOMPARE(k->color(), before);
        QCOMPARE(k->brightness(), 200);
    }
    void zonesTogether()
    {
        QStringList zones;
        for (const char *z : { "left", "middle", "right", "wasd" })
            zones << light(u"hp::kbd_zoned_backlight-"_s + QString::fromLatin1(z), u"hp-wmi"_s, u"100"_s, u"1 2 3"_s);
        make();
        QCOMPARE(k->backend(), u"hp-zoned"_s);
        QCOMPARE(k->name(), u"hp::kbd_zoned_backlight ×4"_s);
        QVERIFY(!k->effectsAllowed());
        QSignalSpy wrote(k.get(), &KeyboardController::wrote);
        k->setColor(QColor::fromString(u"#00ff00"));
        QTest::qWait(150);
        QCOMPARE(wrote.count(), 0);                              // zoned: written after 250 ms, not 80
        QTRY_COMPARE(wrote.count(), 1);
        QStringList expected;
        for (const QString &z : zones) expected << z + u"/multi_intensity"_s << u"0 255 0"_s;
        QCOMPARE(wrote[0][0].toStringList(), expected);
    }
    void hpRgbZonesHex()
    {
        const QString z = w->sysRoot() + u"/sys/devices/platform/hp-wmi/rgb_zones/"_s;
        for (const char *n : { "zone00", "zone01" }) FakeWorld::writeAt(z + QString::fromLatin1(n), "FF0000\n");
        // (the platform device's driver: hp-wmi, as on a real HP)
        QDir().mkpath(w->sysRoot() + u"/sys/bus/platform/drivers/hp-wmi"_s);
        QFile::link(w->sysRoot() + u"/sys/bus/platform/drivers/hp-wmi"_s, w->sysRoot() + u"/sys/devices/platform/hp-wmi/driver"_s);
        make();
        QCOMPARE(k->backend(), u"hp-rgbzones"_s);
        QVERIFY(!k->hasBrightness());
        k->setColor(QColor::fromString(u"#12ab9c"));
        QTRY_COMPARE(content(z + u"zone01"_s), u"12AB9C"_s);
        QCOMPARE(content(z + u"zone00"_s), u"12AB9C"_s);
    }

    // ---------- a colour per zone ----------
    // Where each zone is: the driver's names (kernel: kbd_zoned_backlight-<name>), HP's numbers (0 right, 1 middle, 2 left,
    // 3 WASD), "" when neither says. Left to right where all are known, else as found
    void zoneOrder_data()
    {
        QTest::addColumn<QStringList>("lights");
        QTest::addColumn<QString>("driver");
        QTest::addColumn<QStringList>("names");
        QTest::addColumn<QList<int>>("order");               // the i-th colour goes to lights[order[i]]
        const QString z = u"hp::kbd_zoned_backlight-"_s, n = u"hp::kbd_backlight_zone"_s;
        QTest::newRow("hp-wmi 0.0.4") << QStringList{ z + u"center"_s, z + u"left"_s, z + u"right"_s, z + u"wasd"_s } << u"hp-wmi"_s
                                      << QStringList{ u"left"_s, u"wasd"_s, u"center"_s, u"right"_s } << QList<int>{ 1, 3, 0, 2 };
        QTest::newRow("hp-wmi 0.0.3") << QStringList{ n + u"0"_s, n + u"1"_s, n + u"2"_s, n + u"3"_s } << u"hp-wmi"_s
                                      << QStringList{ u"left"_s, u"wasd"_s, u"center"_s, u"right"_s } << QList<int>{ 2, 3, 1, 0 };
        QTest::newRow("another driver's numbers") << QStringList{ u"x::kbd_backlight_zone0"_s, u"x::kbd_backlight_zone1"_s } << u"x"_s
                                                  << QStringList{ QString(), QString() } << QList<int>{ 0, 1 };
        QTest::newRow("a name without a place") << QStringList{ z + u"left"_s, z + u"numpad"_s } << u"hp-wmi"_s
                                                << QStringList{ u"left"_s, u"numpad"_s } << QList<int>{ 0, 1 };
    }
    void zoneOrder()
    {
        QFETCH(QStringList, lights);
        QFETCH(QString, driver);
        QFETCH(QStringList, names);
        QFETCH(QList<int>, order);
        const QStringList dirs = zoneLights(lights, driver);
        struct Zones : KeyboardPlugin {
            QString id() const override { return u"some-zones"_s; }
            bool rgb() const override { return true; }
            QList<KbdLight> match(const KbdCandidates &c) const override { return c.zoned; }
            bool writable(const QList<KbdLight> &) const override { return true; }
        } zones;
        make();
        k->setPlugins({ &zones });
        bool read = false;
        k->refresh([&] { read = true; });
        QTRY_VERIFY(read);
        QCOMPARE(k->zoneNames(), names);
        const QStringList hex{ u"#FF0000"_s, u"#00FF00"_s, u"#0000FF"_s, u"#FFFF00"_s };
        const QStringList values{ u"255 0 0"_s, u"0 255 0"_s, u"0 0 255"_s, u"255 255 0"_s };
        k->setZoneColors(hex.mid(0, names.size()));
        QCOMPARE(k->zoneColors(), hex.mid(0, names.size()));
        for (qsizetype i = 0; i < order.size(); ++i) QTRY_COMPARE(content(dirs[order[i]] + u"/multi_intensity"_s), values[i]);
        k.reset();                                                // (before the plugin it uses)
    }
    void zonesGetTheirOwnColours()
    {
        const QString z = u"hp::kbd_zoned_backlight-"_s;
        const QStringList d = zoneLights({ z + u"center"_s, z + u"left"_s, z + u"right"_s, z + u"wasd"_s });
        make();
        QCOMPARE(k->zoneColors(), QStringList());                 // one colour everywhere
        const QColor before = k->color();
        QSignalSpy changed(k.get(), &KeyboardController::changed);
        k->setZoneColors({ u"#ff0000"_s, u"#00ff00"_s, u"#0000ff"_s, u"#ffffff"_s });   // left, wasd, center, right
        QVERIFY(changed.count() >= 1);
        QCOMPARE(k->zoneColors(), (QStringList{ u"#FF0000"_s, u"#00FF00"_s, u"#0000FF"_s, u"#FFFFFF"_s }));
        QCOMPARE(k->color(), before);                             // the single colour is kept
        QTRY_COMPARE(contents(d), (QStringList{ u"0 0 255"_s, u"255 0 0"_s, u"255 255 255"_s, u"0 255 0"_s }));
        QCOMPARE(settings->kbd().zoneColors, k->zoneColors());
        QCOMPARE(kbdtext::kind(*k, i18n), u"RGB, 4 zones (a color each)"_s);
        QVERIFY2(kbdtext::status(*k, i18n).contains(u"\nZone colors: left #FF0000 · wasd #00FF00 · center #0000FF · right #FFFFFF\n"_s),
                 qPrintable(kbdtext::status(*k, i18n)));
        QVERIFY2(kbdtext::info(*k, i18n).contains(u"\nZones, in the order of solwind kbd zones: left, wasd, center, right\n"_s),
                 qPrintable(kbdtext::info(*k, i18n)));
        k->setColor(QColor::fromString(u"#102030"_s));           // one colour again, everywhere
        QCOMPARE(k->zoneColors(), QStringList());
        QCOMPARE(settings->kbd().zoneColors, QStringList());
        QTRY_COMPARE(contents(d), QStringList(4, u"16 32 48"_s));
        QCOMPARE(kbdtext::kind(*k, i18n), u"RGB, 4 zones (same color on all)"_s);
        QVERIFY(!kbdtext::status(*k, i18n).contains(u"Zone colors"_s));
        k->setZoneColors({ u"#ff0000"_s });                       // not as many as there are zones: nothing
        QCOMPARE(k->zoneColors(), QStringList());
    }
    void oneZoneHasNoZoneColours()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"color\": \"#ff0000\", \"zoneColors\": [\"#00ff00\", \"#0000ff\", \"#00ff00\", \"#0000ff\"]}");   // (another keyboard's)
        make();
        QCOMPARE(k->zoneNames(), QStringList());
        QCOMPARE(k->zoneColors(), QStringList());
        QTRY_COMPARE(content(d + u"/multi_intensity"_s), u"255 0 0"_s);
        k->setZoneColors({ u"#00ff00"_s });
        QTest::qWait(150);
        QCOMPARE(content(d + u"/multi_intensity"_s), u"255 0 0"_s);
    }
    // Saved, and back on the zones at the next start; what the light shows then is not taken for the chosen colour
    void zoneColoursComeBack()
    {
        const QString z = u"hp::kbd_zoned_backlight-"_s;
        const QStringList d = zoneLights({ z + u"center"_s, z + u"left"_s, z + u"right"_s, z + u"wasd"_s });
        saved("{\"color\": \"#102030\", \"zoneColors\": [\"#ff0000\", \"#00ff00\", \"#0000ff\", \"#ffffff\"]}");
        make();
        QCOMPARE(Qml::hex(k->color()), u"#102030"_s);
        QCOMPARE(k->zoneColors(), (QStringList{ u"#FF0000"_s, u"#00FF00"_s, u"#0000FF"_s, u"#FFFFFF"_s }));
        QTRY_COMPARE(contents(d), (QStringList{ u"0 0 255"_s, u"255 0 0"_s, u"255 255 255"_s, u"0 255 0"_s }));
        // The module loaded again (the light gone and back): on the zones again
        for (const QString &x : d) QDir(x).removeRecursively();
        bool read = false;
        k->refresh([&] { read = true; });
        QTRY_VERIFY(read);
        QVERIFY(!k->available());
        QCOMPARE(k->zoneColors(), QStringList());
        zoneLights({ z + u"center"_s, z + u"left"_s, z + u"right"_s, z + u"wasd"_s });
        read = false;
        k->refresh([&] { read = true; });
        QTRY_VERIFY(read);
        QTRY_COMPARE(contents(d), (QStringList{ u"0 0 255"_s, u"255 0 0"_s, u"255 255 255"_s, u"0 255 0"_s }));
        QCOMPARE(Qml::hex(k->color()), u"#102030"_s);
    }
    void zoneColoursStayOffALightThatIsOff()
    {
        const QStringList d{ light(u"hp::kbd_zoned_backlight-left"_s, u"hp-wmi"_s, u"0"_s, u"1 2 3"_s),
                             light(u"hp::kbd_zoned_backlight-right"_s, u"hp-wmi"_s, u"0"_s, u"1 2 3"_s) };
        saved("{\"color\": \"#102030\", \"zoneColors\": [\"#ff0000\", \"#00ff00\"]}");
        make();
        QTest::qWait(400);
        QCOMPARE(contents(d), QStringList(2, u"1 2 3"_s));
        QCOMPARE(Qml::hex(k->color()), u"#102030"_s);
    }
    // The rgb_zones files of other modules: the same, in their form
    void rgbZonesGetTheirOwnColours()
    {
        const QString z = rgbZoneFiles();
        const QStringList files{ z + u"zone00"_s, z + u"zone01"_s, z + u"zone02"_s, z + u"zone03"_s };
        make();
        QCOMPARE(k->backend(), u"hp-rgbzones"_s);
        QCOMPARE(k->zoneNames(), (QStringList{ u"left"_s, u"wasd"_s, u"center"_s, u"right"_s }));
        k->setZoneColors({ u"#110000"_s, u"#220000"_s, u"#330000"_s, u"#440000"_s });
        const QStringList on{ u"440000"_s, u"330000"_s, u"110000"_s, u"220000"_s };   // zone00 is the right one
        QTRY_COMPARE(contents(files, QString()), on);
        // Kept by the firmware or not isn't known: again after waking up (there is no brightness to bring it back)
        for (const QString &f : files) FakeWorld::writeAt(f, "010203\n");
        k->wokeUp();
        QTRY_COMPARE(contents(files, QString()), on);
        // At the next start: written again, though their single colour never is (it can be read back)
        settings->flush();
        k.reset();
        settings.reset();
        for (const QString &f : files) FakeWorld::writeAt(f, "010203\n");
        make();
        QTRY_COMPARE(contents(files, QString()), on);
    }
    // Effects run on the whole keyboard; the zones' colours are back with the static one, and when quitting
    void effectsKeepTheZoneColours()
    {
        const QStringList d = zoneLights({ u"hp::kbd_zoned_backlight-left"_s, u"hp::kbd_zoned_backlight-right"_s });
        struct Zones : KeyboardPlugin {
            QString id() const override { return u"tested-zones"_s; }
            bool rgb() const override { return true; }
            bool effectsTested(const QString &) const override { return true; }
            QList<KbdLight> match(const KbdCandidates &c) const override { return c.zoned; }
            bool writable(const QList<KbdLight> &) const override { return true; }
        } zones;
        saved("{\"color\": \"#ffffff\"}");                     // (a breath of a bright colour: many different frames)
        make();
        k->setPlugins({ &zones });
        bool read = false;
        k->refresh([&] { read = true; });
        QTRY_VERIFY(read);
        const QStringList own{ u"255 0 0"_s, u"0 255 0"_s };
        k->setZoneColors({ u"#ff0000"_s, u"#00ff00"_s });
        QTRY_COMPARE(contents(d), own);
        k->setSpeed(1);
        k->setEffect(u"breathing"_s);
        QSignalSpy frames(k.get(), &KeyboardController::wroteFrame);
        QTRY_VERIFY(frames.count() >= 3);
        QTRY_VERIFY(content(d[0] + u"/multi_intensity"_s) == content(d[1] + u"/multi_intensity"_s));
        k->setZoneColors({ u"#ff0000"_s, u"#0000ff"_s });       // chosen while the effect runs: shown with static
        QVERIFY(k->effectActive());
        k->setEffect(u"static"_s);
        QTRY_COMPARE(contents(d), (QStringList{ u"255 0 0"_s, u"0 0 255"_s }));
        k->setEffect(u"breathing"_s);
        frames.clear();
        QTRY_VERIFY(frames.count() >= 2);
        bool done = false;
        k->restoreForQuit([&] { done = true; });
        QTRY_VERIFY(done);
        QCOMPARE(contents(d), (QStringList{ u"255 0 0"_s, u"0 0 255"_s }));
        k.reset();
    }

    // ---------- effects: only where tested, the frames ----------
    void effectRuns()
    {
        light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"cycle\", \"source\": \"multi\", \"colors\": [\"#ff0000\", \"#0000ff\"], \"speed\": 1}");
        make();
        QVERIFY(k->effectActive());
        QSignalSpy frames(k.get(), &KeyboardController::wroteFrame);
        QTRY_VERIFY_WITH_TIMEOUT(frames.count() >= 8, 3000);
        QSet<QString> distinct;
        for (const auto &f : frames) distinct << f[0].toString();
        QVERIFY(distinct.size() >= 4);
    }
    // What the light is called goes by what it is, not by which plugin takes it
    void describedByWhatItIs()
    {
        struct Zones : KeyboardPlugin {
            bool dims = true;
            QString id() const override { return u"some-zones"_s; }
            bool rgb() const override { return true; }
            bool hasBrightness() const override { return dims; }
            QList<KbdLight> match(const KbdCandidates &c) const override { return c.zoned; }
            bool writable(const QList<KbdLight> &) const override { return true; }
        } zones;
        for (const char *z : { "left", "middle", "right" })
            light(u"x::kbd_zoned_backlight-"_s + QLatin1String(z), u"some-driver"_s, u"200"_s, u"10 20 30"_s);
        make();
        k->setPlugins({ &zones });
        bool read = false;
        k->refresh([&] { read = true; });
        QTRY_VERIFY(read);
        QCOMPARE(kbdtext::kind(*k, i18n), u"RGB, 3 zones (same color on all)"_s);
        QCOMPARE(kbdtext::support(*k, i18n), u"color and brightness (not tested on this model)"_s);
        zones.dims = false;
        QCOMPARE(kbdtext::support(*k, i18n), u"color only (not tested on this model)"_s);
        k.reset();                                                // (before the plugin it uses)
    }
    void effectsOnlyWhereTested()
    {
        light(u"hp::kbd_zoned_backlight-left"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"breathing\"}");
        make();
        QCOMPARE(k->backend(), u"hp-zoned"_s);
        QVERIFY(!k->effectsAllowed());
        QSignalSpy frames(k.get(), &KeyboardController::wroteFrame);
        QTest::qWait(500);
        QCOMPARE(frames.count(), 0);
        QVERIFY(kbdtext::status(*k, i18n).contains(u"Effect: static"_s));
    }
    // An RGB light of another driver: HP's plugins don't take it (each brand has its own), nothing is written
    void aLightNoPluginTakes()
    {
        const QString d = light(u"x::kbd_backlight"_s, u"some-driver"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"color\": \"#ff0000\"}");
        make();
        QCOMPARE(k->backend(), QString());
        QVERIFY(!k->available());
        QCOMPARE(k->notes(), QStringList{ u"no-plugin"_s });
        const QString why = u"Found the keyboard light x::kbd_backlight (driver some-driver), but no installed plugin supports it."_s;
        QCOMPARE(kbdtext::status(*k, i18n), why);
        QVERIFY(kbdtext::info(*k, i18n).contains(u"- "_s + why));
        QSignalSpy wrote(k.get(), &KeyboardController::wrote);
        k->setColor(QColor::fromString(u"#00ff00"));
        QTest::qWait(300);
        QCOMPARE(wrote.count(), 0);
        QCOMPARE(content(d + u"/multi_intensity"_s), u"10 20 30"_s);
    }

    // ---------- a write error, recovery ----------
    void writeErrorStopsTheEffectThenRecovers()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"cycle\", \"source\": \"multi\", \"colors\": [\"#ff0000\", \"#0000ff\"], \"speed\": 1}");
        make();
        QSignalSpy frames(k.get(), &KeyboardController::wroteFrame);
        QTRY_VERIFY(frames.count() >= 2);
        // The colour file goes away and something that can't be written is there: the next frame fails
        QFile::remove(d + u"/multi_intensity"_s);
        QDir().mkpath(d + u"/multi_intensity"_s);
        QTRY_VERIFY(k->error().startsWith(u"Could not write to the keyboard light: "_s));
        QCOMPARE(k->effect(), u"static"_s);
        QVERIFY(k->lostEffect());
        QCOMPARE(settings->kbd().effect, u"cycle"_s);           // (not saved)
        // It comes back before the first look (2 s): the effect resumes
        QDir(d + u"/multi_intensity"_s).removeRecursively();
        FakeWorld::writeAt(d + u"/multi_intensity"_s, "1 2 3\n");
        frames.clear();
        QTRY_VERIFY_WITH_TIMEOUT(k->effect() == u"cycle"_s && frames.count() >= 2, 6000);
        QCOMPARE(k->error(), QString());
        QVERIFY(!k->lostEffect());
    }
    void lightGoneThenBack()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"color\": \"#0000ff\"}");
        make();
        QTRY_COMPARE(content(d + u"/multi_intensity"_s), u"0 0 255"_s);
        QDir(d).removeRecursively();                             // the module was unloaded
        k->setColor(QColor::fromString(u"#00ff00"));            // ... and the write fails
        QTRY_VERIFY(!k->error().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!k->available(), 4000);        // the first look (2 s): no light
        light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"0 0 0"_s);   // loaded again
        // The second look (4 s later) finds it writable: the chosen colour is written again
        QTRY_COMPARE_WITH_TIMEOUT(content(d + u"/multi_intensity"_s), u"0 255 0"_s, 8000);
        QCOMPARE(k->error(), QString());
    }

    // Given up after 5 tries: waking up, or the user asking for something, starts another round
    void givenUpUntilAskedAgain_data()
    {
        QTest::addColumn<QString>("ask");
        for (const char *a : { "wake", "colour", "brightness", "effect" }) QTest::newRow(a) << QString::fromLatin1(a);
    }
    void givenUpUntilAskedAgain()
    {
        QFETCH(QString, ask);
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"cycle\", \"source\": \"multi\", \"colors\": [\"#ff0000\", \"#0000ff\"], \"speed\": 1}");
        make();
        QSignalSpy frames(k.get(), &KeyboardController::wroteFrame);
        QTRY_VERIFY(frames.count() >= 2);
        for (int i = 0; i < 5; ++i) { KeyboardProbe::schedule(*k); KeyboardProbe::stop(*k); }   // five tries used
        QFile::remove(d + u"/multi_intensity"_s);
        QDir().mkpath(d + u"/multi_intensity"_s);
        QTRY_VERIFY(!k->error().isEmpty());
        bool read = false;
        k->refresh([&] { read = true; });                         // (after the read the error asked for)
        QTRY_VERIFY(read);
        QVERIFY(!KeyboardProbe::scheduled(*k));                   // given up
        QDir(d + u"/multi_intensity"_s).removeRecursively();
        FakeWorld::writeAt(d + u"/multi_intensity"_s, "1 2 3\n");
        if (ask == u"wake"_s) k->wokeUp();
        else if (ask == u"colour"_s) k->setColor(QColor::fromString(u"#00ff00"));
        else if (ask == u"brightness"_s) k->setBrightness(100);
        else k->setEffect(u"cycle"_s);
        QTRY_VERIFY_WITH_TIMEOUT(k->error().isEmpty(), 4000);
        QCOMPARE(k->effect(), u"cycle"_s);
        QVERIFY(!k->lostEffect());
    }
    // While a frame's write hangs no more are sent (they would only wait behind it); the effect goes on when it returns
    void aHangingWriteSkipsFrames()
    {
        light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"cycle\", \"source\": \"multi\", \"colors\": [\"#ff0000\", \"#0000ff\"], \"speed\": 1}");
        make();
        QSignalSpy frames(k.get(), &KeyboardController::wroteFrame);
        const auto gate = KeyboardProbe::holdIo(*k);
        const QSemaphoreReleaser release(*gate);
        QTest::qWait(500);
        QVERIFY(frames.count() <= 1);
        gate->release();
        QTRY_VERIFY_WITH_TIMEOUT(frames.count() >= 4, 3000);
    }

    // Looked at again after 2, 4, 8, 16, 32 s, then every minute; a light that is there gets 5 tries, a missing one is looked for on;
    // a healthy minute resets the count
    void recoveryTiming()
    {
        light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        make();
        QList<int> seen;
        for (int i = 0; i < 6; ++i) {
            KeyboardProbe::schedule(*k);
            seen << (KeyboardProbe::scheduled(*k) ? KeyboardProbe::interval(*k) : -1);
            KeyboardProbe::stop(*k);
        }
        QCOMPARE(seen, (QList<int>{ 2000, 4000, 8000, 16000, 32000, -1 }));   // there: left alone after 5
        QCOMPARE(KeyboardProbe::tries(*k), 5);
        KeyboardProbe::healthyMinuteSoon(*k);
        QTRY_COMPARE(KeyboardProbe::tries(*k), 0);
        // Missing: looked for on, at most every minute
        QDir(leds()).removeRecursively();
        k->refresh();
        QTRY_VERIFY(!k->available());
        seen.clear();
        for (int i = 0; i < 7; ++i) {
            KeyboardProbe::schedule(*k);
            seen << (KeyboardProbe::scheduled(*k) ? KeyboardProbe::interval(*k) : -1);
            KeyboardProbe::stop(*k);
        }
        QCOMPARE(seen, (QList<int>{ 2000, 4000, 8000, 16000, 32000, 60000, 60000 }));
    }
    // A colour cycle needs several colours
    void cycleNeedsColours()
    {
        light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"static\", \"source\": \"single\"}");
        make();
        k->setEffect(u"cycle"_s);
        QCOMPARE(k->source(), u"multi"_s);                       // forced, and saved
        QCOMPARE(settings->kbd().source, u"multi"_s);
        QVERIFY(!k->setSource(u"single"_s));                     // refused during a cycle
        QCOMPARE(k->source(), u"multi"_s);
        QVERIFY(k->setSource(u"theme"_s));
        k->setEffect(u"breathing"_s);
        QVERIFY(k->setSource(u"single"_s));                      // fine for breathing
    }

    // ---------- after waking up ----------
    void wakeFixesABrightnessLeftAtZero()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        make();
        FakeWorld::writeAt(d + u"/brightness"_s, "0\n");        // what the module says after the firmware lit it again
        const qint64 later = QDateTime::currentMSecsSinceEpoch() + 60000;
        k->now = [later] { return later; };                       // the next check sees a minute go by
        QTRY_COMPARE_WITH_TIMEOUT(content(d + u"/brightness"_s), u"200"_s, 7000);
    }
    void wakeLeavesWhatFnTurnedOff()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        make();
        FakeWorld::writeAt(d + u"/brightness"_s, "0\n");
        FakeWorld::writeAt(d + u"/brightness_hw_changed"_s, "0\n");   // the key did it
        const qint64 later = QDateTime::currentMSecsSinceEpoch() + 60000;
        k->now = [later] { return later; };
        QTRY_COMPARE_WITH_TIMEOUT(k->brightness(), 0, 7000);
        QTest::qWait(200);
        QCOMPARE(content(d + u"/brightness"_s), u"0"_s);
    }

    // An old "0" in brightness_hw_changed (the key turned it off long ago, Solwind turned it on again) isn't the key
    void wakeIgnoresAnOldKeyPress()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        FakeWorld::writeAt(d + u"/brightness_hw_changed"_s, "0\n");
        make();
        QTest::qWait(200);                                       // (it has been looked at)
        FakeWorld::writeAt(d + u"/brightness"_s, "0\n");
        k->wokeUp();
        QTRY_COMPARE_WITH_TIMEOUT(content(d + u"/brightness"_s), u"200"_s, 3000);
    }
    // The key turned it off shortly before sleeping (nothing read it yet): left off after waking up
    void wakeLeavesAKeyPressBeforeSleep()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        FakeWorld::writeAt(d + u"/brightness_hw_changed"_s, "200\n");   // the key turned it on once
        make();
        QTest::qWait(200);
        FakeWorld::writeAt(d + u"/brightness"_s, "0\n");
        FakeWorld::writeAt(d + u"/brightness_hw_changed"_s, "0\n");     // and off now
        k->goingToSleep();
        QTest::qWait(200);
        k->wokeUp();
        QTest::qWait(500);
        QCOMPARE(content(d + u"/brightness"_s), u"0"_s);
    }
    // A read between waking up and the fix (a client's Refresh) doesn't make it forget the brightness from before
    void wakeAfterARefresh()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        make();
        k->goingToSleep();
        FakeWorld::writeAt(d + u"/brightness"_s, "0\n");
        bool read = false;
        k->refresh([&] { read = true; });
        QTRY_VERIFY(read);
        QCOMPARE(k->brightness(), 0);
        k->wokeUp();
        QTRY_COMPARE_WITH_TIMEOUT(content(d + u"/brightness"_s), u"200"_s, 3000);
    }
    // The firmware lit it after the fix's read and the module said 0 again: set once more 3 s later
    void wakeLooksAgain()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        make();
        FakeWorld::writeAt(d + u"/brightness"_s, "0\n");
        k->wokeUp();
        QTRY_COMPARE_WITH_TIMEOUT(content(d + u"/brightness"_s), u"200"_s, 3000);
        FakeWorld::writeAt(d + u"/brightness"_s, "0\n");
        QTRY_COMPARE_WITH_TIMEOUT(content(d + u"/brightness"_s), u"200"_s, 5000);
    }

    // ---------- a read and a brightness on its way ----------
    // A read can't have seen a brightness that is still waiting, or was written after the read was asked
    void aReadKeepsTheBrightnessOnItsWay_data()
    {
        QTest::addColumn<int>("order");
        QTest::newRow("waiting when the read is asked") << 0;
        QTest::newRow("asked for during the read") << 1;
        QTest::newRow("written during the read") << 2;
    }
    void aReadKeepsTheBrightnessOnItsWay()
    {
        QFETCH(int, order);
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        make();
        QSignalSpy wrote(k.get(), &KeyboardController::wrote);
        const auto gate = KeyboardProbe::holdIo(*k);
        const QSemaphoreReleaser release(*gate);
        bool read = false;
        if (order == 0) k->setBrightness(100);
        k->refresh([&] { read = true; });
        if (order != 0) k->setBrightness(100);
        if (order == 2) QTest::qWait(200);                       // sent: it waits behind the read
        gate->release();
        QTRY_VERIFY(read);
        QCOMPARE(k->brightness(), 100);
        QTRY_COMPARE(wrote.count(), 1);
        QCOMPARE(content(d + u"/brightness"_s), u"100"_s);
        read = false;
        FakeWorld::writeAt(d + u"/brightness"_s, "50\n");        // a later read counts again (Fn)
        k->refresh([&] { read = true; });
        QTRY_VERIFY(read);
        QCOMPARE(k->brightness(), 50);
    }

    // ---------- quitting, read-only ----------
    void quitGoesBackToTheStaticColour()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"breathing\", \"color\": \"#00ff00\", \"speed\": 1}");
        make();
        QSignalSpy frames(k.get(), &KeyboardController::wroteFrame);
        QTRY_VERIFY(frames.count() >= 2);
        bool done = false;
        k->restoreForQuit([&] { done = true; });
        QTRY_VERIFY(done);
        QCOMPARE(content(d + u"/multi_intensity"_s), u"0 255 0"_s);
        QVERIFY(k->quitting());
        frames.clear();
        QTest::qWait(400);
        QCOMPARE(frames.count(), 0);                             // nothing written after it
        QCOMPARE(settings->kbd().effect, u"breathing"_s);        // the effect resumes on the next start
    }
    void readOnlyWritesNothing()
    {
        const QString d = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"static\", \"color\": \"#ff0000\"}");   // (a light that is on: the start would write it)
        make(false);
        QSignalSpy frames(k.get(), &KeyboardController::wroteFrame);
        QTest::qWait(500);
        QCOMPARE(frames.count(), 0);
        QVERIFY(!k->effectActive());
        QCOMPARE(content(d + u"/multi_intensity"_s), u"10 20 30"_s);
        bool done = false;
        k->restoreForQuit([&] { done = true; });
        QVERIFY(done);
        QCOMPARE(content(d + u"/multi_intensity"_s), u"10 20 30"_s);
    }

    // ---------- ASUS TUF: the colour goes into a write-only mode line ----------
    void asusTufWritesItsModeLine()
    {
        const QString d = asusTuf();
        make();
        QCOMPARE(k->backend(), u"asus-tuf"_s);
        QVERIFY(k->rgb() && k->writable() && !k->effectsAllowed());
        QVERIFY(!k->colorKnown());                               // nothing written yet, and nothing can be read back
        QVERIFY(kbdtext::status(*k, i18n).contains(u"Color: unknown"_s));
        QTest::qWait(300);
        QCOMPARE(modeLine(d), QString());
        QSignalSpy wrote(k.get(), &KeyboardController::wrote);
        k->setColor(QColor::fromString(u"#102030"_s));
        // cmd 0 (apply; 1 would save it to the BIOS), mode 0 (static), r g b, speed
        QTRY_COMPARE(modeLine(d), u"0 0 16 32 48 0"_s);
        QVERIFY(k->colorKnown());
        QVERIFY(kbdtext::status(*k, i18n).contains(u"Color: #102030"_s));
        QCOMPARE(content(d + u"/brightness"_s), u"2"_s);         // its own file, not touched by a colour
        k->setEffect(u"breathing"_s);                            // no frames into this file
        QVERIFY(!k->effectActive());
        k->setBrightness(0);
        QTRY_COMPARE(content(d + u"/brightness"_s), u"0"_s);
        k->setColor(QColor::fromString(u"#ffffff"_s));           // (a colour on a dark light turns it on)
        const auto lines = [&wrote] {                            // every mode line that was written
            QStringList out;
            for (const QList<QVariant> &call : wrote) {
                const QStringList pv = call.at(0).toStringList();
                for (qsizetype i = 0; i + 1 < pv.size(); i += 2)
                    if (pv[i].endsWith(u"/kbd_rgb_mode"_s)) out << pv[i + 1];
            }
            return out;
        };
        // (the file shows a write before its signal has arrived: wait for the signal of the last one)
        QTRY_VERIFY(lines().contains(u"0 0 255 255 255 0"_s));
        QCOMPARE(modeLine(d), u"0 0 255 255 255 0"_s);
        bool done = false;
        k->restoreForQuit([&] { done = true; });
        QTRY_VERIFY(done);
        QVERIFY(lines().size() >= 2);
        for (const QString &l : lines()) QVERIFY2(l.startsWith(u"0 0 "_s), qPrintable(l));
    }
    void asusTufSavedColourAtStart()
    {
        const QString d = asusTuf();
        saved("{\"color\": \"#ff8000\"}");
        make();
        QSignalSpy wrote(k.get(), &KeyboardController::wrote);
        QTRY_COMPARE(modeLine(d), u"0 0 255 128 0 0"_s);
        QTRY_COMPARE(wrote.count(), 1);                          // (its signal comes after the file)
        k->refresh();
        QTest::qWait(300);
        QCOMPARE(wrote.count(), 1);                              // only at the first read
        QVERIFY(k->colorKnown());
        QCOMPARE(Qml::hex(k->color()), u"#FF8000"_s);
    }
    void colorFormatOnlyWhereItFits()
    {
        QVERIFY(plugin(R"({"backend":"x","lights":"single","rgb":true,"colorFormat":"asus-mode"})"));
        QVERIFY(!plugin(R"({"backend":"x","lights":"single","colorFormat":"asus-mode"})"));           // no colour
        QVERIFY(!plugin(R"({"backend":"x","lights":"single","rgb":true,"colorFormat":"kbd_rgb_mode"})"));   // a kind, not a file
        QVERIFY(!plugin(R"({"backend":"x","lights":"single","rgb":true,"colorFormat":"asus-mode","effectsTested":["d"]})"));
    }

    // ---------- Casper Excalibur: "kbd_backlight-<zone>" ----------
    void casperZonesByName()
    {
        const QStringList d = casperLights();
        make();
        QCOMPARE(k->backend(), u"led-zoned"_s);
        QCOMPARE(k->name(), u"excalibur::kbd_backlight \u00d74"_s);
        // Left to right; "corners" has no such place and comes last
        QCOMPARE(k->zoneNames(), (QStringList{ u"left"_s, u"middle"_s, u"right"_s, u"corners"_s }));
        k->setZoneColors({ u"#ff0000"_s, u"#00ff00"_s, u"#0000ff"_s, u"#ffffff"_s });
        QTRY_COMPARE(contents(d), (QStringList{ u"255 255 255"_s, u"255 0 0"_s, u"0 255 0"_s, u"0 0 255"_s }));
        k->setBrightness(100);                                   // every light, the corners too
        QTRY_COMPARE(contents(d, u"/brightness"_s), QStringList(4, u"100"_s));
    }

    // ---------- Clevo through tuxedo-drivers ----------
    // One zone, as a Monster Abra A5 shows it (issue #2)
    void clevoSingleZone()
    {
        const QString d = light(u"rgb:kbd_backlight"_s, u"tuxedo_keyboard"_s, u"255"_s, u"255 255 255"_s);
        make();
        QCOMPARE(k->backend(), u"led-rgb"_s);
        QCOMPARE(k->name(), u"rgb:kbd_backlight"_s);
        QVERIFY(k->zoneNames().isEmpty());
        k->setColor(QColor::fromString(u"#00ffff"_s));
        QTRY_COMPARE(content(d + u"/multi_intensity"_s), u"0 255 255"_s);
        k->setBrightness(166);
        QTRY_COMPARE(content(d + u"/brightness"_s), u"166"_s);
    }
    // Three zones: one LED name registered three times, which the kernel tells apart as _1 and _2
    void clevoThreeZones()
    {
        QStringList d;
        for (const char *n : { "rgb:kbd_backlight", "rgb:kbd_backlight_1", "rgb:kbd_backlight_2" })
            d << light(QLatin1String(n), u"tuxedo_keyboard"_s, u"200"_s, u"1 2 3"_s);
        make();
        QCOMPARE(k->backend(), u"led-zoned"_s);
        QCOMPARE(k->name(), u"rgb:kbd_backlight \u00d73"_s);
        QCOMPARE(k->zoneNames(), (QStringList{ u"left"_s, u"center"_s, u"right"_s }));
        k->setZoneColors({ u"#ff0000"_s, u"#00ff00"_s, u"#0000ff"_s });
        QTRY_COMPARE(contents(d), (QStringList{ u"255 0 0"_s, u"0 255 0"_s, u"0 0 255"_s }));
        // A plugin for the one zone keyboard takes none of them (it would paint the left third only)
        Paths p;
        p.sysRoot = w->sysRoot();
        QVERIFY(clevoOne->match(KeyboardParse::candidates(KeyboardScan::scan(p))).isEmpty());
    }
    // Only tuxedo_keyboard's: what another driver's second light of one name is, nothing here says
    void secondLightOfAnotherDriverStaysAlone()
    {
        light(u"asus::kbd_backlight"_s, u"asus"_s, u"1"_s);
        light(u"asus::kbd_backlight_1"_s, u"asus"_s, u"1"_s);
        Paths p;
        p.sysRoot = w->sysRoot();
        const KbdCandidates c = KeyboardParse::candidates(KeyboardScan::scan(p));
        QVERIFY(c.zoned.isEmpty());
        QVERIFY(c.single && c.single->name == u"asus::kbd_backlight"_s);
    }

    // ---------- the permission rule covers them ----------
    // A rule an older Solwind installed still serves its lights (no new question); only a light it didn't name asks
    void olderRuleAsksOnlyForTheNewLights()
    {
        FakeWorld::writeAt(w->cct() + u"/udev/etc/udev/rules.d/90-solwind.rules"_s,
                           "SUBSYSTEM==\"leds\", ACTION==\"add|change\", KERNEL==\"*:kbd_backlight|*:kbd_backlight_*|*:kbd_zoned_backlight-*\", "
                           "TEST==\"brightness\", RUN+=\"/bin/chown 1000 /sys%p/brightness\"\n");
        const QString hp = light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);   // its files are the user's
        make();
        QCOMPARE(k->ruleAt(), u"etc"_s);
        QVERIFY(k->writable() && !k->ruleLegacy());
        QCOMPARE(writeBlocked(*k, i18n).code, QString());
        k.reset();
        QVERIFY(QDir(hp).removeRecursively());
        casperLights(false);                                     // still root's
        make();
        QCOMPARE(writeBlocked(*k, i18n).code, u"no-permission"_s);
    }
    void ruleNamesEveryLightDetectionTakes()
    {
        const auto read = [](const QString &file) {
            QFile f(QStringLiteral(SOLWIND_SOURCE_APP_DIR) + file);
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
        };
        QString rule = read(u"/dist/90-solwind.rules"_s);
        static const QRegularExpression kernel(u"\nSUBSYSTEM==\"leds\"[^\\n]*KERNEL==\"([^\"]*)\""_s);
        const QStringList patterns = kernel.match(rule).captured(1).split(u'|');
        const auto named = [&](const char *name) {
            return std::any_of(patterns.begin(), patterns.end(), [&](const QString &p) { return ::fnmatch(p.toUtf8().constData(), name, 0) == 0; });
        };
        for (const char *name : { "hp::kbd_backlight", "white:kbd_backlight", "x::kbd_backlight_1", "hp::kbd_zoned_backlight-left",
                                  "excalibur::kbd_backlight-left", "excalibur::kbd_backlight-corners" })
            QVERIFY2(named(name), name);
        QVERIFY(!named("input3::capslock"));
        // The checker takes the rendered rule; "remove permission" and make give these lights back to root too
        const QString rendered = w->cct() + u"/rendered.rules"_s;
        FakeWorld::writeAt(rendered, rule.replace(u"@UID@"_s, u"1000"_s).toUtf8());
        QCOMPARE(QProcess::execute(u"sh"_s, { QStringLiteral(SOLWIND_SOURCE_APP_DIR) + u"/scripts/kbd-rule-check.sh"_s, rendered, u"1000"_s }), 0);
        Paths p;
        const QString glob = u"/sys/class/leds/*:kbd_backlight-*"_s;
        QVERIFY(kbdrule::command(p, true).join(u' ').contains(glob));
        QVERIFY(kbdrule::command(p, false).join(u' ').contains(glob));
        QVERIFY(read(u"/Makefile"_s).contains(glob));
    }

    // ---------- permission: only the command, never run ----------
    void permissionActions()
    {
        light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"cycle\", \"source\": \"multi\"}");
        make();
        w->write(u"pkexec-noexec"_s, "0");
        QVERIFY(k->effectActive());
        k->grantPermission();
        QVERIFY(k->paused());                                    // no frame while the files change hands
        QVERIFY(k->permBusy());
        QTRY_VERIFY(!k->permBusy() && !k->paused());
        QCOMPARE(k->error(), QString());
        const QString log = QString::fromUtf8(w->calls());
        QVERIFY(log.contains(u"pkexec sh -c uid=$PKEXEC_UID;"_s));
        QVERIFY(log.contains(QStringLiteral(SOLWIND_SOURCE_APP_DIR) + u"/dist/90-solwind.rules"_s));
        QVERIFY(log.contains(QStringLiteral(SOLWIND_SOURCE_APP_DIR) + u"/scripts/kbd-rule-check.sh"_s));
        w->write(u"pkexec-noexec"_s, "126");                     // the password dialog dismissed
        k->revokePermission();
        QTRY_VERIFY(!k->permBusy());
        QCOMPARE(k->error(), u"Cancelled."_s);
        QVERIFY(QString::fromUtf8(w->calls()).contains(u"pkexec sh -c rm -f /etc/udev/rules.d/90-solwind.rules"_s));
        // Everything else pkexec couldn't do (127: not authorized, no password dialog on this desktop) is no "cancelled":
        // it says why
        w->write(u"pkexec-noexec"_s, "127");
        w->write(u"pkexec-says"_s, "Error executing command as another user: Not authorized\n");
        k->revokePermission();
        QTRY_VERIFY(!k->permBusy());
        QCOMPARE(k->error(), u"Failed: Error executing command as another user: Not authorized"_s);
        QFile::remove(w->cct() + u"/pkexec-says"_s);
    }

    // ---------- reading one at a time, theme ----------
    void oneReadAtATime()
    {
        light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        make();
        QStringList order;
        k->refresh([&] { order << u"a"_s; });
        k->refresh([&] { order << u"b"_s; });
        k->refresh([&] { order << u"c"_s; });
        QTRY_COMPARE(order.size(), 3);
        QCOMPARE(order, (QStringList{ u"a"_s, u"b"_s, u"c"_s }));
    }
    // The desktop theme's colours come from outside, are kept, and a running effect takes them with its next frame
    void themeColoursAreGiven()
    {
        light(u"hp::kbd_backlight"_s, u"hp-wmi"_s, u"200"_s, u"10 20 30"_s);
        saved("{\"effect\": \"breathing\", \"source\": \"theme\", \"color\": \"#123456\"}");
        make();
        QVERIFY(k->themeColors().isEmpty());
        QCOMPARE(Qml::hex(k->cycle().value(0)), u"#123456"_s);    // (none yet: the chosen colour, never one nobody chose)
        QVERIFY(kbdtext::status(*k, i18n).contains(u"breathing (theme, no colors yet"_s));
        QSignalSpy changed(k.get(), &KeyboardController::changed);
        const QStringList theme{ u"#800000"_s, u"#ff2000"_s, u"#00ff00"_s, u"#0000ff"_s };
        k->setTheme(theme);
        QCOMPARE(changed.count(), 1);
        // The main one first and vivid, then the hues that differ most: the other red comes last
        QCOMPARE(k->themeColors().size(), 3);
        QCOMPARE(Qml::hex(k->cycle().value(0)), u"#FF0000"_s);
        QCOMPARE(Qml::hex(k->cycle().value(1)), u"#00FF00"_s);
        QCOMPARE(Qml::hex(k->cycle().value(2)), u"#0000FF"_s);
        k->setThemeCount(6);
        QCOMPARE(k->themeColors().size(), 4);                     // (no more than it has)
        QVERIFY(kbdtext::status(*k, i18n).contains(u"breathing (theme, 4 colors"_s));
        changed.clear();
        k->setTheme(theme);
        QCOMPARE(changed.count(), 0);                             // the same again: nothing to write or tell
        QCOMPARE(settings->kbd().theme, theme);
    }
};

QTEST_GUILESS_MAIN(TstKeyboard)
#include "tst_keyboard.moc"
