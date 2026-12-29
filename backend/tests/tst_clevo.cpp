// A Clevo's fans ("interface": "clevo", fan/ClevoFans): solwindd's plugin and the fan helper, both in this process, over a
// real socket, on a fake /sys and a fake /dev/tuxedo_io: the program's own ioctl() ends in FakeClevo below, which does with a
// command what the driver does (tuxedo-drivers be20bb8, src/tuxedo_io/tuxedo_io.c). Nothing here opens the real device.
#include "TestHost.h"
#include "cli/Measure.h"
#include "core/FanController.h"
#include "core/HelperClient.h"
#include "core/JsonFan.h"
#include "core/JsonPlugin.h"
#include "core/WriteBlocked.h"
#include "fan/ClevoFans.h"
#include "fan/RootFiles.h"
#include "helper/HelperServer.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>

#include <cerrno>
#include <cstdarg>
#include <memory>
#include <string>

#include <dlfcn.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
struct FakeClevo {
    bool clevo = true;                     // R_HWCHECK_CL (false: a Uniwill)
    bool answers = true;                   // the firmware does; the driver says 0 either way
    bool takesSpeeds = true;               // ... a speed
    int refuse = 0;                        // errno of every write
    int duty[3] = { 102, 77, 0 }, celsius[3] = { 91, 59, 0 };
    bool automatic = true;
    QList<quint32> speeds;                 // what W_CL_FANSPEED carried
    int autos = 0, infos = 0;              // W_CL_FANAUTO, R_CL_FANINFO1-3
    QStringList unknown;                   // any other command: Uniwill's, the webcam's, ...
} dev;

int deviceIoctl(unsigned long cmd, int *arg)
{
    // (written out from tuxedo_io_ioctl.h: direction, size 8, magic, number)
    switch (cmd) {
    case 0x8008EC05: *arg = dev.clevo; return 0;
    case 0x8008ED10: case 0x8008ED11: case 0x8008ED12: {
        ++dev.infos;
        const int i = int(cmd & 3);
        *arg = dev.clevo && dev.answers ? dev.duty[i] | 40 << 8 | dev.celsius[i] << 16 : 0;
        return 0;
    }
    case 0x4008EE10: case 0x4008EE11: {
        if (dev.refuse) { errno = dev.refuse; return -1; }
        const bool speed = cmd == 0x4008EE10;
        if (speed) dev.speeds << quint32(*arg);
        else ++dev.autos;
        if (!dev.clevo || !dev.answers) return 0;
        if (!speed) { if (*arg == 0xF) dev.automatic = true; return 0; }
        if (!dev.takesSpeeds) return 0;
        dev.automatic = false;
        for (int i = 0; i < 3; ++i) {      // (363-375)
            const int v = *arg >> 8 * i & 0xff;
            dev.duty[i] = v < 31 ? 0 : v < 63 ? 63 : v;
        }
        return 0;
    }
    }
    dev.unknown << QString::number(cmd, 16);
    return 0;
}

const QByteArray json = R"({ "solwind": 1, "id": "Clevo/tuxedo-io-fan", "kind": "fan", "version": "1.0.0",
  "fan": { "trust": "untested", "match": { "dmi": { "board_name": ["NH5xHX"] } }, "interface": "clevo",
    "fans": [ { "name": "CPU Fan", "pwm": "fan1" }, { "name": "GPU Fan", "pwm": "fan2" } ],
    "minPercent": 40, "conflicts": ["nbfc"] } }
)";
const QString id = u"Clevo/tuxedo-io-fan"_s;
}

extern "C" int ioctl(int fd, unsigned long cmd, ...) noexcept
{
    static const auto real = reinterpret_cast<int (*)(int, unsigned long, ...)>(::dlsym(RTLD_NEXT, "ioctl"));
    va_list l;
    va_start(l, cmd);
    void *arg = va_arg(l, void *);
    va_end(l);
    char path[4096];
    const ssize_t n = ::readlink(("/proc/self/fd/" + std::to_string(fd)).c_str(), path, sizeof path);
    if (n > 0 && std::string(path, size_t(n)).ends_with("/dev/tuxedo_io")) return deviceIoctl(cmd, static_cast<int *>(arg));
    return real(fd, cmd, arg);
}

class TstClevo : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> d;
    std::unique_ptr<HelperServer> h;
    std::unique_ptr<TestHost> host;
    std::unique_ptr<JsonPlugin> plugin;
    std::unique_ptr<JsonFan> p;
    QByteArray text;
    qint64 t = 1'000'000;

    QString root() const { return d->path(); }
    static void put(const QString &path, const QByteArray &v)
    {
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(v);
    }
    HelperOptions options() const
    {
        HelperOptions o;
        o.paths.sysRoot = o.paths.nbfcRoot = root();
        o.pluginDir = root() + u"/etc/plugins"_s;
        o.configFile = root() + u"/etc/helper.conf"_s;
        o.testingDir = root() + u"/run/testing"_s;
        o.heldDir = root() + u"/run/held"_s;
        o.owner = ::getuid();
        return o;
    }
    void temp(int c) const { put(root() + u"/sys/class/hwmon/hwmon4/temp1_input"_s, QByteArray::number(c * 1000)); }
    // testing: solwind helper test was run
    void world(bool testing, const QByteArray &file = json)
    {
        p.reset();
        h.reset();
        dev = {};
        d = std::make_unique<QTemporaryDir>();
        text = file;
        put(root() + u"/dev/tuxedo_io"_s, {});
        QDir().mkpath(root() + u"/sys/bus/acpi/devices/CLV0001:00"_s);
        put(root() + u"/sys/class/hwmon/hwmon4/name"_s, "coretemp\n");
        temp(50);
        put(root() + u"/sys/class/dmi/id/board_name"_s, "NH5xHX\n");
        put(options().pluginDir + u'/' + id + u".plugin.json"_s, file);
        put(options().configFile, "{\"allow\": [" + QByteArray::number(::getuid()) + "]}");
        QDir().mkpath(options().testingDir);
        if (testing) put(options().testingDir + u'/' + id, rootfiles::markNow());
        qputenv("SOLWIND_HELPER_SOCKET", QFile::encodeName(root() + u"/helper.sock"_s));
        h = std::make_unique<HelperServer>(options());
        h->now = [this] { return t; };
        h->sessionActive = h->sessionOpen = [](uid_t) { return true; };
        QVERIFY(h->listenPath(root() + u"/helper.sock"_s));
        host = std::make_unique<TestHost>();
        host->p.sysRoot = host->p.nbfcRoot = root();
    }
    void load(bool testing, bool viaHelper = true)
    {
        QString why;
        plugin = JsonPlugin::parse(text, id, &why);
        QVERIFY2(plugin, qPrintable(why));
        if (testing) plugin->setTesting();
        if (viaHelper) plugin->setViaHelper(QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex());
        p.reset(qobject_cast<JsonFan *>(plugin->createFan(*host, nullptr)));
        if (p) p->start();
    }
    // Being tried, and the fans are ours
    void driven(const QByteArray &file = json)
    {
        world(true, file);
        load(true);
        QVERIFY(p);
        QVERIFY(settle([&] { return !p->readOnly() && p->running(); }));
    }
    bool settle(const std::function<bool()> &until)
    {
        for (int i = 0; i < 300 && !until(); ++i) QTest::qWait(5);
        return until();
    }
    QString speed(int fan, int percent)
    {
        std::optional<QString> got;
        t += 1100;                                        // (one write a second)
        p->setPercent(fan, percent, [&](bool ok, const QString &e) { got = ok ? QString() : e; });
        settle([&] { return got.has_value(); });
        return got.value_or(u"no answer"_s);
    }
    void second() { t += 1000; h->tick(); }
    WriteBlock blocked(bool testing = false) const
    {
        FanController c(*p, host->i18n);
        c.setTesting(testing);
        return writeBlocked(*p, c, host->i18n, id);
    }

private slots:
    void cleanup() { if (d) QCOMPARE(dev.unknown, QStringList()); }

    // ---------- reading ----------
    // Untested, as it comes: shows what the fans do, and asks the driver for nothing else
    void onlyReads()
    {
        world(false);
        load(false);
        QVERIFY(p);
        QVERIFY(!p->running());                           // (nothing told yet: not shown as 0 %)
        QVERIFY(settle([&] { return p->running(); }));
        QCOMPARE(p->fans().size(), 2);
        QCOMPARE(p->fans()[0].current, 40.0);             // (102 of 255)
        QCOMPARE(qRound(p->fans()[1].current), 30);
        QCOMPARE(p->fans()[0].temp, 91.0);
        QCOMPARE(p->fans()[1].temp, 59.0);
        temp(70);
        p->readNow();
        QCOMPARE(p->fans()[1].temp, 70.0);                // (the CPU's, hotter: this fan cools it too)
        QVERIFY(p->fans()[0].autoControl);
        QCOMPARE(p->fans()[0].id, u"json:Clevo/tuxedo-io-fan:name/tuxedo_io:fan1"_s);
        QVERIFY(p->rpmFile(0).isEmpty());
        QCOMPARE(blocked().code, u"untested"_s);
        QVERIFY(!speed(0, 60).isEmpty());
        for (int i = 0; i < 5; ++i) { second(); p->readNow(); QTest::qWait(5); }
        const QString refused = p->helperCode();          // (it doesn't even ask for the lease)
        p.reset();
        h.reset();
        QCOMPARE(refused, QString());
        QCOMPARE(dev.speeds.size() + dev.autos, 0);
        QVERIFY(!QFile::exists(options().heldDir));
    }
    // Why nothing is shown, with what to do about it
    void cannotRead()
    {
        world(false);
        put(options().configFile, "{\"allow\": []}");
        load(false);
        QVERIFY(settle([&] { return blocked().code == u"helper-not-allowed"_s; }));
        QVERIFY(!p->running());
        world(false);
        h.reset();
        load(false);
        QVERIFY(settle([&] { return blocked().code == u"no-helper"_s; }));
        world(false);                                     // a fan the plugin names and the laptop hasn't
        dev.celsius[1] = 1;
        load(false);
        QVERIFY(settle([&] { return p->blockedReason().contains(u"tells nothing about fan2"_s); }));
        QVERIFY(!p->running());
        dev.celsius[1] = 59;
        t += 1000;                                        // (the helper asks once a second)
        p->readNow();
        QVERIFY(settle([&] { return p->running(); }));
        dev.answers = false;                              // the firmware stops answering: not shown as 0 %, 0 °C
        t += 1000;
        p->readNow();
        QTest::qWait(50);
        p->readNow();
        QVERIFY(!p->running());
    }
    // Not for this laptop: no device, a Uniwill (which the same driver serves), another firmware, another board
    void notAClevo()
    {
        const auto fits = [this] { load(false); return p != nullptr; };
        world(false);
        QVERIFY(fits());
        QFile::remove(root() + u"/dev/tuxedo_io"_s);
        QVERIFY(!fits());
        world(false);
        dev.clevo = false;
        QVERIFY(!fits());
        world(false);
        QDir().rmdir(root() + u"/sys/bus/acpi/devices/CLV0001:00"_s);
        QVERIFY(!fits());
        QDir().mkpath(root() + u"/sys/bus/wmi/devices/ABBC0F6B-8EA1-11D1-00A0-C90629100000-1"_s);
        QVERIFY(fits());                                  // (the older ones: WMI)
        put(root() + u"/sys/class/dmi/id/board_name"_s, "other\n");
        QVERIFY(!fits());
        // solwindd may not open it: the names decide, and the helper finds out
        world(false);
        QFile::setPermissions(root() + u"/dev/tuxedo_io"_s, {});
        QVERIFY(clevo::here(host->p));
        QVERIFY(!clevo::read(host->p, 0));
        QString why;
        QVERIFY(!clevo::automatic(host->p, &why) && !why.isEmpty());
    }
    // It turns out a Uniwill once it is loaded: nothing is written, whoever asks
    void uniwillIsNeverWritten()
    {
        driven();
        dev.clevo = false;
        QVERIFY(!speed(0, 60).isEmpty());
        QString why;
        QVERIFY(!clevo::set(host->p, { 200, 200, 200 }, &why));
        QVERIFY(!clevo::automatic(host->p, &why));
        p.reset();
        QTest::qWait(20);
        QCOMPARE(dev.speeds.size() + dev.autos, 0);
        dev.clevo = true;                                 // (h's hand-back is still being tried)
        second();
        QCOMPARE(dev.autos, 1);
    }
    // In the user's own folder it can't do anything, and says who can. Never without the helper, even if the device is open to it
    void onlyThroughTheHelper()
    {
        world(true);
        load(true, false);
        QVERIFY(p && !p->running() && p->readOnly());
        QCOMPARE(blocked().command, u"solwind helper install Clevo/tuxedo-io-fan"_s);
        QVERIFY(!speed(0, 60).isEmpty());
        QVERIFY(p->handBackCommand().isEmpty());
        QCOMPARE(dev.speeds.size() + dev.autos, 0);
        QCOMPARE(dev.infos, 0);                           // (nor does solwindd ask the firmware itself: it could hang there)
    }
    // However often solwindd, or another program of the user, asks: the firmware is asked once a second, and what the helper
    // watches goes on
    void readsOnceASecond()
    {
        world(false);
        HelperClient c;
        int answers = 0;
        const auto ask = [&](int times) {
            const int until = answers + times * 2;
            for (int i = 0; i < times; ++i) {
                c.readFans(id, [&](const QJsonObject &a) { answers += a[u"fans"_s].toArray().size() == 2; });
                c.readFans(u"Clevo/other"_s, [&](const QJsonObject &a) { answers += a[u"code"_s] == u"not-found"_s; });
            }
            return settle([&] { return answers == until; });
        };
        QVERIFY(ask(200));
        QCOMPARE(dev.infos, 2);
        t += 1000;
        QVERIFY(ask(200));
        QCOMPARE(dev.infos, 4);
    }
    // A helper that hangs in the driver answers nothing: solwindd's own reading of the CPU's temperature goes on
    void helperHangs()
    {
        world(true);
        h.reset();
        QLocalServer silent;
        QVERIFY(silent.listen(root() + u"/helper.sock"_s));
        load(true);
        for (const int c : { 60, 97 }) {
            temp(c);
            const quint64 seq = p->statusSeq();
            p->readNow();
            QCOMPARE(p->statusSeq(), seq + 1);
            QCOMPARE(p->fans()[0].temp, double(c));
        }
        QVERIFY(p->readOnly() && !p->running());
        bool gone = false;
        p->goingToSleep([&] { gone = true; });
        QVERIFY(gone);                                    // (no lease: the computer doesn't wait)
    }
    // It stops answering while solwindd runs: the last values aren't shown for long
    void oldReadingIsDropped()
    {
        world(false);
        load(false);
        qint64 at = 0;
        p->now = [&] { return at; };
        QVERIFY(settle([&] { return p->running(); }));
        const auto round = [&] { at += 3000; p->readNow(); };
        for (int i = 0; i < 10; ++i) { round(); QTest::qWait(10); }
        QVERIFY(p->running());                            // (answered each time)
        for (int i = 0; i < 4; ++i) round();              // (no event loop: no answer arrives)
        QVERIFY(p->running());
        for (int i = 0; i < 3; ++i) round();
        QVERIFY(!p->running());
        QCOMPARE(blocked().code, u"helper-connecting"_s);
        QVERIFY(settle([&] { return p->running(); }));    // (it answers again)
    }
    // A helper of 1.5.0 still runs: it knows neither the plugin's "interface" nor "read". Nothing is driven, and it is said why
    void olderHelper()
    {
        world(true);
        h.reset();
        QLocalServer old;
        QVERIFY(old.listen(root() + u"/helper.sock"_s));
        QStringList other;
        connect(&old, &QLocalServer::newConnection, this, [&] {
            QLocalSocket *s = old.nextPendingConnection();
            connect(s, &QLocalSocket::readyRead, this, [&, s] {
                while (s->canReadLine()) {
                    const QString op = QJsonDocument::fromJson(s->readLine()).object()[u"op"_s].toString();
                    if (op == u"hello"_s) s->write("{\"ok\":true,\"protocol\":1}\n");
                    else if (op == u"claim"_s) s->write("{\"ok\":false,\"code\":\"bad-config\",\"error\":\"fan: unknown field \\\"interface\\\"\"}\n");
                    else if (op == u"read"_s) s->write("{\"ok\":false,\"code\":\"bad-request\",\"error\":\"unknown op\"}\n");
                    else other << op;
                }
            });
        });
        load(true);
        QVERIFY(settle([&] { return blocked(true).code == u"helper-protocol"_s; }));
        QCOMPARE(blocked(true).command, u"sudo systemctl restart solwind-helper"_s);
        QVERIFY(!p->running() && p->readOnly());
        QVERIFY(!speed(0, 60).isEmpty());
        QCOMPARE(other, QStringList());
        QCOMPARE(dev.speeds.size() + dev.autos + dev.infos, 0);
    }

    // ---------- writing ----------
    void writes()
    {
        driven();
        QCOMPARE(speed(0, 60), QString());
        // Every fan at once: the one on Auto runs along, and the third channel, which no fan of the plugin names; the fourth byte is 0
        QCOMPARE(dev.speeds, QList<quint32>{ 0x00999999 });
        QVERIFY(settle([&] { return p->linked(1) && !p->fans()[0].autoControl; }));
        QCOMPARE(speed(1, 80), QString());
        QCOMPARE(dev.speeds.last(), 0x00CCCC99u);
        QCOMPARE(speed(0, 0), QString());                 // the plugin's lowest speed
        QCOMPARE(dev.speeds.last(), 0x00CCCC66u);
        // One of them back to automatic: it runs along again. Both: automatic
        std::optional<bool> done;
        p->setAuto(1, [&](bool ok, const QString &) { done = ok; });
        QVERIFY(settle([&] { return done.has_value(); }));
        QCOMPARE(dev.speeds.last(), 0x00666666u);
        QVERIFY(!dev.automatic);
        done.reset();
        p->setAuto(-1, [&](bool ok, const QString &) { done = ok; });
        QVERIFY(settle([&] { return done.has_value(); }));
        QVERIFY(*done && dev.automatic);
    }
    // No plugin and no caller gets below a quarter: the driver would turn less than an eighth into a fan that stands still
    void neverBelowAQuarter()
    {
        driven(QByteArray(json).replace("\"minPercent\": 40", "\"minPercent\": 0"));
        for (const int percent : { 0, 5, 12, 24 }) {
            QCOMPARE(speed(0, percent), QString());
            QCOMPARE(dev.speeds.last(), 0x00404040u);
        }
        QCOMPARE(p->minPercent(0), 25);
        QString why;
        QVERIFY(clevo::set(host->p, { 0, -5, 999 }, &why));
        QCOMPARE(dev.speeds.last(), 0x00FF4040u);
    }
    // The hard limit is the helper's here too
    void hot()
    {
        driven();
        QCOMPARE(speed(0, 50), QString());
        temp(96);
        second();
        QCOMPARE(dev.speeds.last(), 0x00FFFFFFu);
    }

    // The fourth byte is always 0, and the driver fills it only on the board it knows a fourth fan of (tuxedo_io.c 377-381): the same
    // body under another name could have a fan that stands still, and nobody would see it. Only read there
    void fourthFanUnknown_data()
    {
        QTest::addColumn<QByteArray>("board");
        QTest::addColumn<bool>("writes");
        QTest::newRow("Clevo's own name") << QByteArray("V7xxTU") << false;
        QTest::newRow("a reseller's") << QByteArray("V750TUx_Q") << false;
        QTest::newRow("small letters") << QByteArray("v7xxtux") << false;
        QTest::newRow("the driver's") << QByteArray("V7xxTUx") << true;
        QTest::newRow("another") << QByteArray("NV7xTU") << true;
        QTest::newRow("no name") << QByteArray("") << false;
        QTest::newRow("a name that can't be read") << QByteArray() << false;
    }
    void fourthFanUnknown()
    {
        QFETCH(QByteArray, board);
        QFETCH(bool, writes);
        world(true, board.isEmpty() ? QByteArray(json).replace("\"match\": { \"dmi\": { \"board_name\": [\"NH5xHX\"] } },", "")
                                    : QByteArray(json).replace("NH5xHX", board));
        if (board.isNull()) QVERIFY(QFile::remove(root() + u"/sys/class/dmi/id/board_name"_s));
        else put(root() + u"/sys/class/dmi/id/board_name"_s, board + "\n");
        load(true);
        QVERIFY(p && settle([&] { return p->running(); }));
        if (writes) {
            QVERIFY(settle([&] { return !p->readOnly(); }));
            QCOMPARE(speed(0, 60), QString());
            return;
        }
        QCOMPARE(blocked(true).code, u"unsafe-board"_s);
        QVERIFY2(blocked(true).reason.contains(board.isEmpty() ? u"board's name can't be read"_s : u"may have a fourth fan"_s), qPrintable(blocked(true).reason));
        QVERIFY(!speed(0, 60).isEmpty());
        // ... whoever asks the helper
        HelperClient c;
        QJsonObject answer;
        c.claim(id, QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex(), [&](const QJsonObject &a) { answer = a; });
        QVERIFY(settle([&] { return !answer.isEmpty(); }));
        QCOMPARE(answer[u"code"_s].toString(), u"not-trusted"_s);
        QCOMPARE(dev.speeds.size() + dev.autos, 0);
    }

    // ---------- giving back ----------
    void givenBack_data()
    {
        QTest::addColumn<int>("way");
        QTest::newRow("solwindd goes") << 0;
        QTest::newRow("no ping") << 1;
        QTest::newRow("the helper stops") << 2;
        QTest::newRow("the helper died") << 3;
        QTest::newRow("NBFC starts") << 4;
        QTest::newRow("the test is over") << 5;
        QTest::newRow("sleep") << 6;
    }
    void givenBack()
    {
        QFETCH(int, way);
        driven();
        QCOMPARE(speed(0, 60), QString());
        QVERIFY(!dev.automatic);
        switch (way) {
        case 0: p.reset(); break;
        case 1: t += helper::leaseMs; h->tick(); break;
        case 2: h.reset(); break;
        case 3: {                                         // (ExecStopPost: --hand-back; also once the plugin may not write any more)
            QFile::remove(options().testingDir + u'/' + id);
            QFile::remove(options().pluginDir + u'/' + id + u".plugin.json"_s);
            HelperServer next(options());
            next.handBackLeftManual();
            break;
        }
        case 4: put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid())); second(); break;
        case 5: QFile::remove(options().testingDir + u'/' + id); second(); break;
        case 6: {
            bool gone = false;
            p->goingToSleep([&] { gone = dev.automatic; });
            QVERIFY(settle([&] { return gone; }));        // (the computer may sleep only now)
            QVERIFY(p->readOnly());
            for (int i = 0; i < 3; ++i) { p->readNow(); QTest::qWait(10); }
            QVERIFY(!h->hasLease());
            const auto before = dev.speeds.size();
            QVERIFY(!speed(0, 60).isEmpty());
            QCOMPARE(dev.speeds.size(), before);
            p->wokeUp();
            QVERIFY(settle([&] { return !p->readOnly(); }));
            QCOMPARE(speed(0, 60), QString());
            return;
        }
        }
        QVERIFY(settle([&] { return dev.automatic; }));
    }
    // The firmware refuses automatic just before the sleep: the computer waits (logind's 5 s) while the helper tries again
    void sleepWaitsForTheHandBack()
    {
        driven();
        QCOMPARE(speed(0, 60), QString());
        dev.refuse = EIO;
        bool gone = false;
        p->goingToSleep([&] { gone = true; });
        QVERIFY(settle([&] { return !h->hasLease(); }));
        QTest::qWait(100);
        QVERIFY(!gone);
        dev.refuse = 0;
        second();
        QVERIFY(dev.automatic);
    }
    // The driver was loaded again: its new device isn't in the helper's own /dev. The helper ends with an error, so that systemd starts
    // it with the new one; not while the driver is just gone, nor within the 10 s in which systemd counts its starts
    // Whatever the temperature is: at the limit it matters most
    void driverLoadedAgain_data()
    {
        QTest::addColumn<int>("celsius");                 // 0: can't be read
        QTest::addColumn<bool>("inTheLease");             // the helper finds it hot while solwindd still holds the fans
        QTest::newRow("cool") << 50 << false;
        QTest::newRow("at the limit") << 96 << false;
        QTest::newRow("at the limit already in the lease") << 96 << true;
        QTest::newRow("no temperature") << 0 << false;
    }
    void driverLoadedAgain()
    {
        QFETCH(int, celsius);
        QFETCH(bool, inTheLease);
        driven();
        QCOMPARE(speed(0, 60), QString());
        if (celsius) temp(celsius);
        else QVERIFY(QFile::remove(root() + u"/sys/class/hwmon/hwmon4/temp1_input"_s));
        int left = 0;
        h->leave = [&] { ++left; };
        QVERIFY(QFile::remove(root() + u"/dev/tuxedo_io"_s));
        if (inTheLease) second();
        p.reset();
        QVERIFY(settle([&] { return !h->hasLease(); }));
        for (int i = 0; i < 60; ++i) second();
        QCOMPARE(left, 0);
        QVERIFY(QDir().mkpath(root() + u"/sys/class/tuxedo_io/tuxedo_io"_s));
        for (int i = 0; i < 10; ++i) second();
        QCOMPARE(left, 0);
        for (int i = 0; i < 3; ++i) second();
        QVERIFY(left > 0);
        // It comes back by itself: given back, and the helper stays
        put(root() + u"/dev/tuxedo_io"_s, {});
        second();
        if (celsius != 50) {
            QCOMPARE(dev.speeds.last(), 0x00FFFFFFu);
            temp(50);
            second();
        }
        QVERIFY(dev.automatic);
        left = 0;
        for (int i = 0; i < 20; ++i) second();
        QCOMPARE(left, 0);
    }
    // solwindd sees the driver, the helper doesn't: it was loaded after the helper started
    void driverLoadedLater()
    {
        world(false);
        HelperOptions o = options();
        o.paths.sysRoot = root() + u"/helpers"_s;          // (its own view, without the device)
        h = std::make_unique<HelperServer>(o);
        QVERIFY(h->listenPath(root() + u"/helper.sock"_s));
        load(false);
        QVERIFY(settle([&] { return !blocked().command.isEmpty(); }));
        QCOMPARE(blocked().command, u"sudo systemctl restart solwind-helper"_s);
        QVERIFY2(blocked().reason.contains(u"restart solwind-helper"_s), qPrintable(blocked().reason));
    }
    // It wakes up before the helper has answered: that answer is no word on the lock taken for the next sleep
    void wokeUpBeforeTheAnswer()
    {
        driven();
        QCOMPARE(speed(0, 60), QString());
        int first = 0, next = 0;
        p->goingToSleep([&] { ++first; });
        p->wokeUp();
        QVERIFY(settle([&] { return !p->readOnly(); }));
        QCOMPARE(first, 0);
        p->goingToSleep([&] { ++first; });
        p->wokeUp();
        p->goingToSleep([&] { ++next; });
        QVERIFY(settle([&] { return dev.automatic; }));
        QTest::qWait(50);
        QCOMPARE(first, 0);
        QCOMPARE(next, 1);
    }
    // Asked to sleep while the lease is being asked for
    void sleepDuringTheClaim()
    {
        world(true);
        load(true);
        bool gone = false;
        p->goingToSleep([&] { gone = true; });
        QVERIFY(gone);
        QTest::qWait(100);
        QVERIFY(!h->hasLease());
        p->wokeUp();
        QVERIFY(settle([&] { return h->hasLease(); }));
    }
    // A refused automatic: again each second, also when only the firmware's silence shows it (the driver says 0 then)
    void givenBackOnlyOnceItTakes()
    {
        for (const bool silent : { false, true }) {
            driven();
            QCOMPARE(speed(0, 60), QString());
            dev.refuse = silent ? 0 : EIO;
            dev.answers = !silent;
            p.reset();
            QVERIFY(settle([&] { return !h->hasLease(); }));
            const int asked = dev.autos;
            second();
            second();
            if (silent) QVERIFY(dev.autos >= asked + 2);
            QVERIFY(!dev.automatic);
            dev.refuse = 0;
            dev.answers = true;
            second();
            QVERIFY(dev.automatic);
            const int took = dev.autos;
            second();
            QCOMPARE(dev.autos, took);
        }
    }
    void speedRefused()
    {
        driven();
        dev.refuse = EIO;
        QVERIFY(speed(0, 60).contains(u"Input/output error"_s));
        dev.refuse = 0;
        p.reset();                                        // (whether something of it arrived nobody knows: given back)
        QVERIFY(settle([&] { return dev.autos > 0; }));
    }

    // ---------- no RPM ----------
    void noFalseAlarmWithoutRpm()
    {
        driven();
        qint64 at = 0;
        p->now = [&] { return at; };
        QSignalSpy back(p.get(), &FanPlugin::handedBack);
        QCOMPARE(speed(0, 80), QString());
        const auto minute = [&] { for (int i = 0; i < 12; ++i) { at += 5000; t += 1000; p->readNow(); QTest::qWait(10); } };
        minute();
        QCOMPARE(back.size(), 0);
        QVERIFY(!dev.automatic);
        // What does show: a speed that didn't take, and the channel says 0
        dev.duty[0] = dev.duty[1] = 0;
        minute();
        QVERIFY(back.size() > 0);
        QVERIFY(dev.automatic);
    }
    void notMeasured()
    {
        world(true);
        I18n i18n;
        QString out, err;
        QTextStream o(&out), e(&err);
        const QString mine = root() + u"/mine.plugin.json"_s;
        put(mine, json);
        QCOMPARE(measure::run({ .paths = host->p, .file = mine, .helperDir = options().pluginDir, .lang = u"en"_s,
                                .yes = [](const QString &) { return true; }, .wait = [](int) {}, .sleeps = [] { return false; } }, i18n, o, e), 1);
        QVERIFY2(err.contains(u"tells no RPM"_s), qPrintable(err));
        HelperClient c;
        QJsonObject answer;
        c.claimToMeasure(id, QCryptographicHash::hash(json, QCryptographicHash::Sha256).toHex(), [&](const QJsonObject &a) { answer = a; });
        QVERIFY(settle([&] { return !answer.isEmpty(); }));
        QCOMPARE(answer[u"code"_s].toString(), u"cannot-measure"_s);
        QCOMPARE(dev.speeds.size(), 0);
    }

    // ---------- the file ----------
    void checked_data()
    {
        QTest::addColumn<QByteArray>("from");
        QTest::addColumn<QByteArray>("to");
        const QByteArray itf = "\"interface\": \"clevo\"";
        QTest::newRow("another interface") << itf << QByteArray("\"interface\": \"uniwill\"");
        QTest::newRow("a path") << itf << QByteArray("\"interface\": \"/dev/tuxedo_io\"");
        QTest::newRow("no interface") << itf << QByteArray("\"hwmon\": { \"name\": \"x\" }, \"mode\": { \"file\": \"pwm1_enable\", \"manual\": 1, \"auto\": 2 }");
        QTest::newRow("a fourth channel") << QByteArray("\"fan2\"") << QByteArray("\"fan4\"");
        QTest::newRow("a file") << QByteArray("\"fan2\"") << QByteArray("\"pwm2\"");
        QTest::newRow("twice") << QByteArray("\"fan2\"") << QByteArray("\"fan1\"");
        QTest::newRow("rpm") << QByteArray("\"fan2\"") << QByteArray("\"fan2\", \"rpm\": \"fan2_input\"");
        QTest::newRow("optional") << QByteArray("\"fan2\"") << QByteArray("\"fan2\", \"optional\": true");
        for (const char *more : { "\"hwmon\": { \"name\": \"x\" }", "\"platform\": \"x\"", "\"pwmMax\": 200", "\"temperature\": \"temp1_input\"",
                                  "\"mode\": { \"file\": \"pwm1_enable\", \"manual\": 1, \"auto\": 2 }", "\"zeroIsAutomatic\": true", "\"firmwareTakesOver\": true" })
            QTest::newRow(more) << itf << itf + ", " + more;
        QTest::newRow("no minPercent") << QByteArray("\"minPercent\": 40,") << QByteArray();
    }
    void checked()
    {
        QFETCH(QByteArray, from);
        QFETCH(QByteArray, to);
        QString why;
        QVERIFY(JsonPlugin::parse(json, id, &why));
        QVERIFY(json.contains(from));
        QVERIFY(!JsonPlugin::parse(QByteArray(json).replace(from, to), id, &why));
        QVERIFY(!why.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TstClevo)
#include "tst_clevo.moc"
