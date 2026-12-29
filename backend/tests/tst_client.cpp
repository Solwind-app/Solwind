// solwindd's clients end to end: SolwindClient (src/client) and `solwindd --watch` (solwind watch) with a real solwindd
// on a private D-Bus session, a fake /sys and a JSON fan plugin. Values go in and out as a UI has them (JavaScript's
// doubles, JSON); nothing here names a D-Bus type.
#include "ClientWorld.h"

#include <QDBusContext>
#include "client/SolwindClient.h"
#include "core/SleepWatch.h"

#include <QDBusUnixFileDescriptor>
#include <QSignalSpy>
#include <QThread>

#include <cmath>
#include <memory>
#include <optional>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
// solwindd --watch as a program that reads it
struct Reader {
    QProcess p;
    QList<QJsonObject> lines;
    void start(const QProcessEnvironment &env, const QStringList &args = {})
    {
        p.setProcessEnvironment(env);
        p.start(QStringLiteral(SOLWINDD_PATH), QStringList{ u"--watch"_s } + args);
    }
    void take()
    {
        p.waitForReadyRead(20);
        while (p.canReadLine()) {
            lines << QJsonDocument::fromJson(p.readLine()).object();
            if (!lines.last().contains(u"connected"_s)) continue;
            for (auto it = lines.last().constBegin(); it != lines.last().constEnd(); ++it) merged.insert(it.key(), it.value());
        }
    }
    QJsonObject merged;           // the state: every line's objects over the earlier ones
    QJsonObject state()
    {
        take();
        return merged;
    }
    QJsonObject answer(const QJsonValue &id)
    {
        take();
        for (const QJsonObject &o : lines) if (o.contains(u"answer"_s) && o.value(u"answer"_s) == id) return o;
        return {};
    }
    void say(const QByteArray &line) { p.write(line + '\n'); p.waitForBytesWritten(1000); }
};
} // namespace

// solwindd 1.1.0 as a client sees it: an object that hasn't the properties added since
class OldObject : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "solwind.Keyboard")
    Q_PROPERTY(bool Available READ yes)
public:
    bool yes() const { return true; }
};
class OldFans : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "solwind.Fans")
    Q_PROPERTY(bool Running READ yes)
public:
    bool yes() const { return true; }
public slots:
    QVariantList History() const { return {}; }
    void SetBoost(qlonglong) { sendErrorReply(u"solwind.Error.Failed"_s, u"the old words"_s); }
};
class OldDaemon : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "solwind.Daemon")
    Q_PROPERTY(int ApiVersion READ two)
public:
    int two() const { return 2; }
};
class OldSensors : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "solwind.Sensors")
    Q_PROPERTY(bool HasGpu READ no)
public:
    bool no() const { return false; }
};

// logind's Inhibit: a pipe's write end is the lock, the read end says when nobody has it any more
class FakeLogind : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.login1.Manager")
public:
    QStringList asked;
    int end = -1;
    ~FakeLogind() override { if (end >= 0) ::close(end); }
    bool held() const { pollfd p{ end, 0, 0 }; return ::poll(&p, 1, 0) == 0; }
public slots:
    QDBusUnixFileDescriptor Inhibit(const QString &what, const QString &, const QString &, const QString &mode)
    {
        asked << what + u' ' + mode;
        if (end >= 0) ::close(end);
        int fds[2];
        if (::pipe2(fds, O_CLOEXEC) != 0) return {};
        end = fds[0];
        QDBusUnixFileDescriptor lock(fds[1]);             // (its own copy)
        ::close(fds[1]);
        return lock;
    }
};

class TstClient : public QObject
{
    Q_OBJECT

    std::unique_ptr<ClientWorld> w;
    static QVariantMap fan(const SolwindClient &c, int i) { return c.state(u"fans"_s).value(u"Fans"_s).toList().value(i).toMap(); }

    // A Clevo's plugin instead of jfan. The device can't be opened, as for every user; no helper runs
    void clevoWorld()
    {
        QVERIFY(QFile::remove(w->pluginPath + u"/Test/jfan.plugin.json"_s));
        w->writeAt(w->pluginPath + u"/Test/clevo.plugin.json"_s, R"({"solwind": 1, "id": "Test/clevo", "kind": "fan", "version": "1", "fan": {"trust": "untested",
            "interface": "clevo", "fans": [{"name": "CPU Fan", "pwm": "fan1"}, {"name": "GPU Fan", "pwm": "fan2"}], "minPercent": 100}})");
        w->writeAt(w->sysRoot() + u"/dev/tuxedo_io"_s, "");
        QVERIFY(QFile::setPermissions(w->sysRoot() + u"/dev/tuxedo_io"_s, {}));
        QVERIFY(QDir().mkpath(w->sysRoot() + u"/sys/bus/acpi/devices/CLV0001:00"_s));
    }

private slots:
    void initTestCase()
    {
        if (!ClientWorld::privateBus()) QSKIP("run through ctest (dbus-run-session): these tests must not touch the user's session bus");
        QLocale::setDefault(QLocale::English);
    }
    void init()
    {
        w = std::make_unique<ClientWorld>();
        QVERIFY(!w->nameOwned());
    }

    // logind's signal before a sleep and after it: awake again it doesn't sleep any more (`solwind plugin measure`, whose
    // question was open meanwhile, hears both at once)
    void sleepEnds()
    {
        const QString name = u"org.freedesktop.login1"_s;
        QDBusConnection logind = QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"logind"_s);
        QVERIFY(logind.registerService(name));
        const SleepWatch watch(QDBusConnection::sessionBus());
        QVERIFY(watch.listening() && !watch.sleeping());
        const auto say = [&](bool start) {
            QDBusMessage m = QDBusMessage::createSignal(u"/org/freedesktop/login1"_s, u"org.freedesktop.login1.Manager"_s, u"PrepareForSleep"_s);
            m << start;
            QVERIFY(logind.send(m));
        };
        say(true);
        QTRY_VERIFY(watch.sleeping());
        say(false);
        QTRY_VERIFY(!watch.sleeping());
        logind.unregisterService(name);
        QDBusConnection::disconnectFromBus(u"logind"_s);
    }
    // The computer waits with its sleep while hold(true) is on: logind's own copy of the lock is closed by hold(false)
    void sleepHeld()
    {
        const QString name = u"org.freedesktop.login1"_s;
        QDBusConnection bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"logind"_s);
        FakeLogind logind;
        QVERIFY(bus.registerObject(u"/org/freedesktop/login1"_s, &logind, QDBusConnection::ExportAllSlots));
        QVERIFY(bus.registerService(name));
        SleepWatch watch(QDBusConnection::sessionBus());
        for (int i = 1; i <= 2; ++i) {
            // (hold waits for the answer, which the fake gives from this thread's loop: asked from another one)
            const std::unique_ptr<QThread> t(QThread::create([&] { watch.hold(true); }));
            t->start();
            QTRY_VERIFY(t->isFinished());
            QCOMPARE(logind.asked, QStringList(i, u"sleep delay"_s));
            QVERIFY(logind.held());
            watch.hold(false);
            QTRY_VERIFY(!logind.held());
        }
        bus.unregisterService(name);
        QDBusConnection::disconnectFromBus(u"logind"_s);
    }
    // A Clevo's driver tells no RPM: none is shown, not the one of another driver with as many fans.
    void noRpmOfAnotherDriver()
    {
        w->hwmon(2, "acpi_fan", {}, { { 1, "1111\n" }, { 2, "1112\n" } });
        clevoWorld();
        SolwindClient c;
        c.start();
        auto p = w->solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(c.connected(), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(fan(c, 1).value(u"name"_s).toString(), u"GPU Fan"_s, 8000);
        QTest::qWait(3000);                               // (the sensors were read)
        QVERIFY(!std::isfinite(fan(c, 0).value(u"rpm"_s).toDouble()));
        QCOMPARE(c.state(u"fans"_s).value(u"Running"_s), QVariant(false));   // (its 0 % is no reading)
        w->quit(*p);
    }
    // Before the computer sleeps the fans go back only where the driver needs it (a Clevo's): any other plugin's keep their speed as
    // they always did, and the sleep isn't held back for them
    void sleepLeavesOtherFans()
    {
        const QString name = u"org.freedesktop.login1"_s;
        QDBusConnection bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"logind"_s);
        FakeLogind logind;
        QVERIFY(bus.registerObject(u"/org/freedesktop/login1"_s, &logind, QDBusConnection::ExportAllSlots));
        QVERIFY(bus.registerService(name));
        const auto daemon = [&] {
            auto p = std::make_unique<QProcess>();
            QProcessEnvironment e = w->english();
            e.insert(u"DBUS_SYSTEM_BUS_ADDRESS"_s, qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS"));
            p->setProcessEnvironment(e);
            p->setProcessChannelMode(QProcess::ForwardedErrorChannel);
            p->start(QStringLiteral(SOLWINDD_PATH), QStringList());
            return p;
        };
        const auto say = [&](bool start) {
            QDBusMessage m = QDBusMessage::createSignal(u"/org/freedesktop/login1"_s, u"org.freedesktop.login1.Manager"_s, u"PrepareForSleep"_s);
            m << start;
            QVERIFY(bus.send(m));
        };
        SolwindClient c;
        c.start();
        auto p = daemon();
        QTRY_VERIFY_WITH_TIMEOUT(c.connected(), 8000);
        QVERIFY(c.call(u"fans"_s, u"SetFan"_s, u"ia{sv}"_s, { 0, QVariantMap{ { u"mode"_s, 1 }, { u"fixed"_s, 0.6 } } }).ok);
        QTRY_COMPARE_WITH_TIMEOUT(w->read(w->hw + u"/pwm1"_s), QByteArray("153"), 8000);
        say(true);
        QTest::qWait(1500);
        QCOMPARE(w->read(w->hw + u"/pwm1_enable"_s), QByteArray("1"));
        QCOMPARE(w->read(w->hw + u"/pwm1"_s), QByteArray("153"));
        say(false);
        w->quit(*p);
        QCOMPARE(logind.asked, QStringList());

        clevoWorld();
        p = daemon();
        QTRY_COMPARE_WITH_TIMEOUT(logind.asked, QStringList{ u"sleep delay"_s }, 8000);
        QVERIFY(logind.held());
        say(true);
        QTRY_VERIFY(!logind.held());                      // (nothing to give back: at once)
        say(false);
        QTRY_VERIFY(logind.held());
        QTRY_VERIFY_WITH_TIMEOUT(w->nameOwned(), 8000);
        w->quit(*p);
        bus.unregisterService(name);
        QDBusConnection::disconnectFromBus(u"logind"_s);
    }
    // A fan's rpm is the one its plugin names, also when another driver with as many fans is read before it
    void rpmOfThePluginsOwnFiles()
    {
        w->hwmon(2, "acpi_fan", {}, { { 1, "1111\n" }, { 2, "1112\n" } });
        w->writeAt(w->hw + u"/fan1_input"_s, "3000\n");
        w->writeAt(w->hw + u"/fan2_input"_s, "3100\n");
        const QString file = w->pluginPath + u"/Test/jfan.plugin.json"_s;
        QByteArray json = w->read(file);
        json.replace("\"pwm\": \"pwm1\"}", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"}").replace("\"pwm\": \"pwm2\"}", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\"}");
        w->writeAt(file, json);
        SolwindClient c;
        c.start();
        auto p = w->solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(c.connected(), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(std::isfinite(fan(c, 0).value(u"rpm"_s).toDouble()), 8000);
        QCOMPARE(fan(c, 0).value(u"rpm"_s).toDouble(), 3000.0);
        QCOMPARE(fan(c, 1).value(u"rpm"_s).toDouble(), 3100.0);
        w->quit(*p);
    }

    // Before solwindd: every property is there and empty, and the reason nothing can be changed is that it doesn't run
    void withoutSolwindd()
    {
        SolwindClient c;
        QSignalSpy link(&c, &SolwindClient::linkChanged);
        const QVariantMap fans = c.state(u"fans"_s);
        QCOMPARE(fans.value(u"Fans"_s).toList().size(), 0);
        QCOMPARE(fans.value(u"Fans"_s).metaType(), QMetaType::fromType<QVariantList>());
        QCOMPARE(fans.value(u"Running"_s), QVariant(false));
        QCOMPARE(fans.value(u"BoostUntil"_s).toLongLong(), 0);
        QVERIFY(std::isnan(fans.value(u"Temp"_s).toDouble()));
        QCOMPARE(c.state(u"keyboard"_s).value(u"Color"_s), QVariant(QString()));
        for (const QString &o : { u"fans"_s, u"keyboard"_s }) {
            const QVariantMap b = c.state(o).value(u"WriteBlocked"_s).toMap();
            QCOMPARE(b.value(u"code"_s).toString(), u"not-running"_s);
            QCOMPARE(b.value(u"command"_s).toString(), u"solwind start"_s);
            QCOMPARE(b.value(u"reason"_s).toString(), u"Solwind isn't running (to start it: solwind start)"_s);
        }
        c.start();
        QTRY_COMPARE(int(c.link()), int(SolwindClient::Link::NotRunning));
        QCOMPARE(link.count(), 1);
        std::optional<SolwindClient::Answer> a;
        c.send(u"fans"_s, u"SetBoost"_s, { -1 }, [&](const auto &x) { a = x; });
        QTRY_VERIFY(a);
        QVERIFY(!a->ok);
        QCOMPARE(a->error, u"Solwind isn't running (to start it: solwind start)"_s);
    }

    void followsAndChanges()
    {
        SolwindClient c;
        c.start();
        auto p = w->solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(c.connected(), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(c.state(u"fans"_s).value(u"Restored"_s).toBool(), 8000);
        QCOMPARE(c.state(u"fans"_s).value(u"WriteBlocked"_s).toMap().value(u"code"_s).toString(), QString());
        QCOMPARE(fan(c, 1).value(u"name"_s).toString(), u"GPU Fan"_s);
        const QString id = fan(c, 0).value(u"id"_s).toString();
        // As JavaScript has it: every number a double, the curve a list of objects
        std::optional<SolwindClient::Answer> a;
        const auto keep = [&](const SolwindClient::Answer &x) { a = x; };
        c.send(u"fans"_s, u"ChangeFan"_s, { id, QVariantMap{ { u"mode"_s, 1.0 }, { u"fixed"_s, 1.0 },
                                                             { u"curve"_s, QVariantList{ QVariantMap{ { u"t"_s, 40.0 }, { u"s"_s, 10.0 } },
                                                                                         QVariantMap{ { u"t"_s, 80.0 }, { u"s"_s, 100.0 } } } } } }, keep);
        QTRY_VERIFY(a);
        QVERIFY2(a->ok, qPrintable(a->error));
        QTRY_COMPARE(fan(c, 0).value(u"state"_s).toString(), u"fixed"_s);
        const QVariantMap st = fan(c, 0).value(u"setting"_s).toMap();
        QCOMPARE(st.value(u"curve"_s).toList().value(1).toMap().value(u"t"_s).toInt(), 80);
        QTRY_COMPARE_WITH_TIMEOUT(w->read(w->hw + u"/pwm1"_s), QByteArray("255"), 8000);
        // Refused: solwindd's own words
        a.reset();
        c.send(u"fans"_s, u"SetSafety"_s, { 40.0 }, keep);
        QTRY_VERIFY(a);
        QVERIFY(!a->ok);
        QCOMPARE(a->errorName, u"solwind.Error.Usage"_s);
        QCOMPARE(a->error, u"the safety limit is 70..95 °C"_s);
        // Calls made back to back: the answers come in their order, each refusal with its own code
        QStringList said;
        const auto note = [&](const SolwindClient::Answer &x) { said << (x.ok ? u"ok"_s : x.code); };
        c.send(u"fans"_s, u"StartService"_s, {}, note);
        c.send(u"keyboard"_s, u"SetSource"_s, { u"theme"_s }, note);
        c.send(u"fans"_s, u"BoostStatus"_s, {}, note);
        QTRY_COMPARE(said, (QStringList{ u"unsupported"_s, u"no-colors"_s, u"ok"_s }));
        QCOMPARE(c.call(u"fans"_s, u"StartService"_s, u""_s, {}).code, u"unsupported"_s);   // (waiting for it, too)
        // An answer that has values
        a.reset();
        c.send(u"fans"_s, u"BoostStatus"_s, {}, keep);
        QTRY_VERIFY(a);
        QCOMPARE(a->values.value(0).toString(), u"Max fan off"_s);
        // Never sent: said right away
        const auto wrong = [&](const QString &o, const QString &m, const QVariantList &args) {
            a.reset();
            c.send(o, m, args, keep);
            return a ? a->error : u"(sent)"_s;
        };
        QCOMPARE(wrong(u"fan"_s, u"SetBoost"_s, { 1 }), u"no such object: fan"_s);
        QCOMPARE(wrong(u"fans"_s, u"SetBost"_s, { 1 }), u"no such method: fans.SetBost"_s);
        QCOMPARE(wrong(u"fans"_s, u"SetBoost"_s, {}), u"SetBoost: 0 arguments given, it takes 1 (x)"_s);
        QCOMPARE(wrong(u"fans"_s, u"SetBoost"_s, { std::nan("") }), u"SetBoost: argument 1 isn't a x"_s);
        // (null and undefined come easily from JavaScript: said as such, wherever they are)
        QCOMPARE(wrong(u"fans"_s, u"SetBoost"_s, { QVariant() }), u"SetBoost: argument 1 has no value (null or undefined)"_s);
        QCOMPARE(wrong(u"fans"_s, u"ChangeFan"_s, { u"#0"_s, QVariantMap{ { u"mode"_s, 1 }, { u"fixed"_s, QVariant::fromValue(nullptr) } } }),
                 u"ChangeFan: fixed has no value (null or undefined)"_s);
        QCOMPARE(wrong(u"fans"_s, u"ChangeFan"_s, { u"#0"_s, 5 }), u"ChangeFan: argument 2 isn't a a{sv}"_s);
        w->quit(*p);
    }

    // solwindd goes: nothing old stays. It comes back: the state, the topics and the graph are taken up again
    void solwinddRestarts()
    {
        SolwindClient c;
        c.watch(u"window"_s, true);
        c.start();
        auto p = w->solwindd();
        const auto fast = [&] {
            const auto a = c.call(u"daemon"_s, u"Status"_s, QString(), {});
            return a.values.value(0).toMap().value(u"sensorsFast"_s).toBool();
        };
        QTRY_VERIFY_WITH_TIMEOUT(c.connected(), 8000);
        QTRY_VERIFY(fast());
        QTRY_VERIFY_WITH_TIMEOUT(c.history().size() >= 2, 10000);
        const QVariantMap last = c.history().last().toMap();
        QVERIFY(last.value(u"t"_s).toLongLong() > c.history().first().toMap().value(u"t"_s).toLongLong());
        QVERIFY(last.contains(u"cpu"_s) && last.contains(u"gpu"_s) && last.contains(u"fan"_s));
        // A client that comes later has the samples from before it
        {
            SolwindClient late;
            late.start();
            QTRY_VERIFY(!late.history().isEmpty());
            QCOMPARE(late.history().first().toMap().value(u"t"_s).toLongLong(), c.history().first().toMap().value(u"t"_s).toLongLong());
        }
        bool toldEmpty = false;
        connect(&c, &SolwindClient::changed, this, [&](const QString &o, const QVariantMap &v) {
            if (o == u"fans"_s && v.contains(u"Fans"_s)) toldEmpty = v.value(u"Fans"_s).toList().isEmpty();
        });
        w->quit(*p);
        QTRY_VERIFY(!c.connected());
        QVERIFY(toldEmpty);
        QCOMPARE(c.state(u"fans"_s).value(u"Fans"_s).toList().size(), 0);
        QCOMPARE(c.state(u"fans"_s).value(u"WriteBlocked"_s).toMap().value(u"code"_s).toString(), u"not-running"_s);
        QCOMPARE(c.history().size(), 0);
        p = w->solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(c.connected(), 8000);
        QTRY_VERIFY(fast());
        QTRY_COMPARE_WITH_TIMEOUT(fan(c, 0).value(u"name"_s).toString(), u"CPU Fan"_s, 8000);
        c.watch(u"window"_s, false);
        w->quit(*p);
    }

    // The state comes as a whole: nobody is shown half of it while "connected" still says no
    void connectsAtOnce()
    {
        SolwindClient c;
        QStringList early;
        connect(&c, &SolwindClient::changed, this, [&](const QString &o) { if (!c.connected()) early << o; });
        connect(&c, &SolwindClient::sampled, this, [&] { if (!c.connected()) early << u"sample"_s; });
        bool whole = false;
        connect(&c, &SolwindClient::linkChanged, this, [&] {
            if (!c.connected()) return;
            whole = early == QStringList{ u"daemon"_s, u"fans"_s, u"sensors"_s, u"keyboard"_s }
                && c.state(u"daemon"_s).value(u"ApiVersion"_s).toInt() >= 3 && c.state(u"keyboard"_s).value(u"WriteBlocked"_s).toMap().value(u"code"_s).toString() != u"not-running"_s;
        });
        c.start();
        auto p = w->solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(c.connected(), 8000);
        QVERIFY2(whole, qPrintable(early.join(u' ')));       // (all four, together, right before "connected")
        w->quit(*p);
    }

    // On, off, on again faster than solwindd answers: the last word counts, also for the next solwindd. After stop()
    // nothing comes back any more
    void topicsAndStop()
    {
        SolwindClient c;
        c.start();
        auto p = w->solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(c.connected(), 8000);
        for (bool on : { true, false, true }) c.watch(u"window"_s, on);
        const auto fast = [&] { return c.call(u"daemon"_s, u"Status"_s, QString(), {}).values.value(0).toMap().value(u"sensorsFast"_s).toBool(); };
        QTest::qWait(100);
        QVERIFY(fast());
        w->quit(*p);
        QTRY_VERIFY(!c.connected());
        p = w->solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(c.connected(), 8000);
        QTRY_VERIFY(fast());
        for (bool on : { false, true, false }) c.send(u"daemon"_s, on ? u"Watch"_s : u"Unwatch"_s, { u"window"_s });
        QTest::qWait(100);
        QVERIFY(!fast());
        c.stop();
        int late = 0;
        c.send(u"fans"_s, u"BoostStatus"_s, {}, [&](const SolwindClient::Answer &) { ++late; });
        c.send(u"fans"_s, u"Nope"_s, {}, [&](const SolwindClient::Answer &) { ++late; });
        QTest::qWait(150);
        QCOMPARE(late, 0);
        w->quit(*p);
    }

    // Solwind was updated and the old solwindd still runs: what it doesn't say yet isn't "not running"
    void olderSolwindd()
    {
        QDBusConnection bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"old"_s);
        OldDaemon d;
        OldFans f;
        OldSensors s;
        OldObject k;
        QVERIFY(bus.registerObject(u"/solwind"_s, &d, QDBusConnection::ExportAllProperties));
        QVERIFY(bus.registerObject(u"/solwind/Fans"_s, &f, QDBusConnection::ExportAllProperties | QDBusConnection::ExportAllSlots));
        QVERIFY(bus.registerObject(u"/solwind/Sensors"_s, &s, QDBusConnection::ExportAllProperties));
        QVERIFY(bus.registerObject(u"/solwind/Keyboard"_s, &k, QDBusConnection::ExportAllProperties));
        QVERIFY(bus.registerService(solwindapi::service));
        SolwindClient c;
        c.start();
        QTRY_VERIFY(c.connected());
        QCOMPARE(c.state(u"daemon"_s).value(u"ApiVersion"_s).toInt(), 2);
        QCOMPARE(c.state(u"keyboard"_s).value(u"Available"_s).toBool(), true);
        const QVariantMap b = c.state(u"keyboard"_s).value(u"WriteBlocked"_s).toMap();
        QCOMPARE(b.value(u"code"_s).toString(), u"old-solwindd"_s);
        QCOMPARE(b.value(u"command"_s).toString(), u"solwind restart"_s);
        QVERIFY(!b.value(u"reason"_s).toString().isEmpty());
        // A refusal from it: the text as ever, no code (it has no LastRefusal)
        std::optional<SolwindClient::Answer> a;
        c.send(u"fans"_s, u"SetBoost"_s, { 5 }, [&](const SolwindClient::Answer &x) { a = x; });
        QTRY_VERIFY(a);
        QCOMPARE(a->errorName, u"solwind.Error.Failed"_s);
        QCOMPARE(a->error, u"the old words"_s);
        QCOMPARE(a->code, QString());
        QVERIFY(bus.unregisterService(solwindapi::service));
        QTRY_VERIFY(!c.connected());
        QCOMPARE(c.state(u"keyboard"_s).value(u"WriteBlocked"_s).toMap().value(u"code"_s).toString(), u"not-running"_s);
        QDBusConnection::disconnectFromBus(u"old"_s);
    }

    // ---------- solwindd --watch: the same for programs without D-Bus, JSON lines both ways ----------
    void watchLines()
    {
        Reader r;
        r.start(w->english());
        QTRY_VERIFY(!r.state().isEmpty());
        QCOMPARE(r.lines.size(), 1);
        QCOMPARE(r.state().keys(), (QStringList{ u"connected"_s, u"daemon"_s, u"fans"_s, u"keyboard"_s, u"sensors"_s }));
        QCOMPARE(r.state().value(u"connected"_s), QJsonValue(false));
        QCOMPARE(r.state().value(u"fans"_s)[u"WriteBlocked"_s][u"code"_s].toString(), u"not-running"_s);
        QCOMPARE(r.state().value(u"fans"_s)[u"Fans"_s].toArray().size(), 0);
        QVERIFY(!r.state().value(u"fans"_s)[u"BoostBlocked"_s].toString().isEmpty());
        QVERIFY(r.state().value(u"fans"_s)[u"Temp"_s].isNull());      // (JSON has no NaN)
        r.say(R"({"call": "daemon.Watch", "args": ["window"]})");
        r.say("{\"call\": \"fans.SetBoost\", \"args\": [5], \"id\": \"early\"}");
        QTRY_VERIFY(!r.answer(u"early"_s).isEmpty());
        QCOMPARE(r.answer(u"early"_s).value(u"ok"_s), QJsonValue(false));
        QVERIFY(r.answer(u"early"_s).value(u"error"_s).toString().contains(u"solwind start"_s));

        auto p = w->solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(r.state().value(u"connected"_s).toBool() && r.state().value(u"fans"_s)[u"Restored"_s].toBool(), 8000);
        // (asked for before solwindd ran, refused then: taken up now)
        r.say(R"({"call": "daemon.Status", "id": "status"})");
        QTRY_VERIFY(!r.answer(u"status"_s).isEmpty());
        QCOMPARE(r.answer(u"status"_s).value(u"value"_s)[u"sensorsFast"_s], QJsonValue(true));
        const QString id = r.state().value(u"fans"_s)[u"Fans"_s][0][u"id"_s].toString();
        QVERIFY(!r.state().contains(u"history"_s));                  // (asked for by name only)
        // A change: the state that has it comes before the answer
        r.lines.clear();
        r.say(QJsonDocument(QJsonObject{ { u"call"_s, u"fans.ChangeFan"_s }, { u"id"_s, 7 },
                                         { u"args"_s, QJsonArray{ id, QJsonObject{ { u"mode"_s, 1 }, { u"fixed"_s, 1 } } } } }).toJson(QJsonDocument::Compact));
        QTRY_VERIFY(!r.answer(7).isEmpty());
        QCOMPARE(r.answer(7).value(u"ok"_s), QJsonValue(true));
        bool before = false;
        for (const QJsonObject &o : r.lines) {
            if (o.contains(u"answer"_s)) break;
            before = o.value(u"fans"_s)[u"Fans"_s][0][u"setting"_s][u"mode"_s].toInt() == 1;
        }
        QVERIFY(before);
        QVERIFY(!r.lines.first().contains(u"keyboard"_s));           // (a line has what changed)
        QTRY_COMPARE_WITH_TIMEOUT(w->read(w->hw + u"/pwm1"_s), QByteArray("255"), 8000);
        // Refused, and lines that are no call
        r.say("{\"call\": \"fans.ChangeFan\", \"args\": [\"#9\", {\"mode\": 0}], \"id\": 8}");
        QTRY_COMPARE(r.answer(8).value(u"error"_s).toString(), u"no fan #9"_s);
        QCOMPARE(r.answer(8).value(u"errorName"_s).toString(), u"solwind.Error.Usage"_s);
        QCOMPARE(r.answer(8).value(u"code"_s), QJsonValue(u""_s));         // (the name says it all)
        r.say(R"({"call": "fans.StartService", "id": 9})");
        QTRY_VERIFY(!r.answer(9).isEmpty());
        QCOMPARE(r.answer(9).value(u"errorName"_s).toString(), u"solwind.Error.Failed"_s);
        QCOMPARE(r.answer(9).value(u"code"_s).toString(), u"unsupported"_s);   // (no service to start)
        r.lines.clear();
        r.say("what");
        QTRY_COMPARE(r.answer(QJsonValue()).value(u"ok"_s), QJsonValue(false));
        // solwindd goes and comes back; the end of stdin changes nothing
        r.p.write(R"({"call": "fans.BoostStatus", "id": "last"})");     // (the last line needs no line end)
        r.p.closeWriteChannel();
        QTRY_COMPARE(r.answer(u"last"_s).value(u"value"_s).toString(), u"Max fan off"_s);
        w->quit(*p);
        QTRY_VERIFY(!r.state().value(u"connected"_s).toBool(true));
        QCOMPARE(r.state().value(u"fans"_s)[u"Fans"_s].toArray().size(), 0);
        p = w->solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(r.state().value(u"connected"_s).toBool(), 8000);
        QCOMPARE(r.p.state(), QProcess::Running);
        w->quit(*p);
        r.p.terminate();
        QVERIFY(r.p.waitForFinished(3000));
    }
    void watchOnlyWhatIsAsked()
    {
        auto p = w->solwindd();
        Reader r;
        r.start(w->english(), { u"keyboard"_s, u"history"_s });
        QTRY_VERIFY_WITH_TIMEOUT(r.state().value(u"history"_s).toArray().size() >= 1, 8000);
        QCOMPARE(r.state().keys(), (QStringList{ u"connected"_s, u"history"_s, u"keyboard"_s }));
        QVERIFY(r.state().value(u"history"_s)[0][u"t"_s].toDouble() > 1e12);
        r.p.terminate();
        QVERIFY(r.p.waitForFinished(3000));
        w->quit(*p);
        Reader wrong;
        wrong.start(w->english(), { u"fan"_s });
        QVERIFY(wrong.p.waitForFinished(3000));
        QCOMPARE(wrong.p.exitCode(), 2);
    }
    // Nobody reads any more (the shell that started it died): it ends, also with nothing to say
    void watchEndsWithItsReader()
    {
        int out[2];
        QCOMPARE(::pipe(out), 0);
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::dup2(out[1], 1);
            ::close(out[0]);
            ::close(out[1]);
            ::execl(SOLWINDD_PATH, SOLWINDD_PATH, "--watch", nullptr);
            ::_exit(127);
        }
        ::close(out[1]);
        char c;
        QCOMPARE(::read(out[0], &c, 1), ssize_t(1));           // (it runs: its first line)
        QCOMPARE(::waitpid(pid, nullptr, WNOHANG), 0);
        ::close(out[0]);
        int status = -1;
        bool ended = false;
        QTRY_VERIFY(ended = ended || ::waitpid(pid, &status, WNOHANG) == pid);
        QVERIFY(WIFEXITED(status) || WTERMSIG(status) == SIGPIPE);
    }
};

QTEST_GUILESS_MAIN(TstClient)
#include "tst_client.moc"
