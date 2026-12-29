// solwindd as a process: D-Bus name, Status/Quit, single instance, clean quit on signals, and (phase 2) the read-only
// Sensors / Fans objects, client hints and change signals. Runs only on a private session bus (ctest starts it
// under dbus-run-session) and in a fake world (fake nbfc, /sys, NBFC files); refuses to run on the user's own bus.
#include "LastRefusal.h"
#include "TestEnv.h"
#include "dbus/ClientHints.h"
#include "dbus/DBusUtil.h"
#include "dbus/DaemonApi.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusContext>
#include <QDBusArgument>
#include <QDBusInterface>
#include <QDBusMetaType>
#include <QDBusReply>
#include <QDir>
#include <QDirIterator>
#include <QMap>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include "core/JsonFan.h"
#include "core/JsonPlugin.h"

#include <csignal>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
const QString service = QString::fromLatin1(DaemonApi::serviceName);
const QString path = QString::fromLatin1(DaemonApi::objectPath);

bool nameOwned() { return QDBusConnection::sessionBus().interface()->isServiceRegistered(service); }

// A property's value as it arrives over D-Bus, with its signature
QVariant getProperty(const QString &objPath, const QString &iface, const QString &name, QString *signature = nullptr)
{
    QDBusMessage m = QDBusMessage::createMethodCall(service, objPath, u"org.freedesktop.DBus.Properties"_s, u"Get"_s);
    m << iface << name;
    const QDBusMessage r = QDBusConnection::sessionBus().call(m);
    if (r.type() != QDBusMessage::ReplyMessage || r.arguments().isEmpty()) return {};
    const QVariant v = r.arguments().first().value<QDBusVariant>().variant();
    if (v.canConvert<QDBusArgument>()) {
        const QDBusArgument a = v.value<QDBusArgument>();
        if (signature) *signature = a.currentSignature();
        if (a.currentSignature() == u"aa{sv}"_s) return QVariant::fromValue(qdbus_cast<VariantMapList>(a));
        if (a.currentSignature() == u"a{sv}"_s) return qdbus_cast<QVariantMap>(a);
        if (a.currentSignature() == u"ad"_s) return QVariant::fromValue(qdbus_cast<DoubleList>(a));
    }
    if (signature) *signature = QString::fromLatin1(QDBusMetaType::typeToSignature(v.metaType()));
    return v;
}
} // namespace

// Refuses every call, as the daemon's objects do
class Refuser : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "test.Refuser")
public:
    ClientHints *hints = nullptr;
public slots:
    Q_SCRIPTABLE void No() { hints->refuse(*this, u"why"_s, u"busy"_s); }
};

class TstDaemon : public QObject
{
    Q_OBJECT

    QTemporaryDir m_home;
    FakeWorld m_world;
    QStringList m_changed;                     // properties named in PropertiesChanged of /solwind/Fans
    int m_sampled = 0;
    QByteArray m_askedCalls;                   // the fake NBFC calls fanCommand asked for (nothingWrittenUnasked leaves them out)

    // A daemon in the fake world, with its own settings folder; `extra` overrides variables
    std::unique_ptr<QProcess> start(const QProcessEnvironment &extra = {}, const QStringList &args = {})
    {
        QProcessEnvironment env = m_world.env();
        env.insert(u"XDG_CONFIG_HOME"_s, m_home.path());
        for (const QString &k : extra.keys()) env.insert(k, extra.value(k));
        auto p = std::make_unique<QProcess>();
        p->setProcessEnvironment(env);
        p->setProgram(QStringLiteral(SOLWINDD_PATH));
        p->setArguments(args);
        p->start();
        return p;
    }
    void startAndWait(std::unique_ptr<QProcess> &p, const QStringList &args = {})
    {
        p = start({}, args);
        QVERIFY(p->waitForStarted(3000));
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
    }
    void expectCleanExit(QProcess &p)
    {
        QVERIFY(p.waitForFinished(5000));
        QCOMPARE(p.exitStatus(), QProcess::NormalExit);
        QCOMPARE(p.exitCode(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!nameOwned(), 3000);
    }

private slots:
    void initTestCase()
    {
        // Never the user's own bus: started by ctest under dbus-run-session, whose bus isn't the login one
        const QString addr = qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS");
        const QString loginBus = qEnvironmentVariable("XDG_RUNTIME_DIR") + u"/bus"_s;
        if (qEnvironmentVariable("SOLWIND_TEST_PRIVATE_BUS") != u"1"_s || addr.isEmpty() || addr.contains(loginBus))
            QSKIP("run through ctest (dbus-run-session): these tests must not touch the user's session bus");
        QVERIFY(QDBusConnection::sessionBus().isConnected());
        QVERIFY(m_home.isValid());
        QVERIFY(!nameOwned());
        DBusUtil::registerTypes();
        m_world.hwmon(0, "coretemp", { { 1, "Package id 0", "52000\n" } });
        m_world.hwmon(1, "hp", {}, { { 1, "3100\n" }, { 2, "3400\n" } });
        m_world.state(true, false, u"TestA"_s, 50, { { u"CPU Fan"_s, false, 44 }, { u"GPU Fan"_s } });
    }

public slots:
    void onFansChanged(const QString &, const QVariantMap &changed, const QStringList &) { m_changed << changed.keys(); }
    void onSampled(const QVariantMap &) { ++m_sampled; }

private slots:

    void versionFlag()
    {
        QProcess p;
        p.start(QStringLiteral(SOLWINDD_PATH), { u"--version"_s });
        QVERIFY(p.waitForFinished(3000));
        QCOMPARE(p.exitCode(), 0);
        QCOMPARE(QString::fromUtf8(p.readAllStandardOutput()).trimmed(), u"solwindd "_s + QStringLiteral(SOLWIND_VERSION));
    }

    void statusAndQuit()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QDBusInterface api(service, path, service);
        QVERIFY(api.isValid());
        const QDBusReply<QVariantMap> st = api.call(u"Status"_s);
        QVERIFY2(st.isValid(), qPrintable(st.error().message()));
        QCOMPARE(st.value().value(u"version"_s).toString(), QStringLiteral(SOLWIND_VERSION));
        QCOMPARE(st.value().value(u"pid"_s).toLongLong(), p->processId());
        QCOMPARE(st.value().value(u"settingsPath"_s).toString(), m_home.path() + u"/solwind/settings.json"_s);
        QCOMPARE(st.value().value(u"settingsLoaded"_s).toBool(), false);
        QCOMPARE(st.value().value(u"sysRoot"_s).toString(), m_world.sysRoot());
        QCOMPARE(api.property("Version").toString(), QStringLiteral(SOLWIND_VERSION));

        const QDBusMessage r = api.call(u"Quit"_s);
        QCOMPARE(r.type(), QDBusMessage::ReplyMessage);       // answered before it went away
        expectCleanExit(*p);
        QVERIFY(!QFile::exists(m_home.path() + u"/solwind/settings.json"_s));   // nothing changed, nothing written
    }

    void secondCopyRefused()
    {
        std::unique_ptr<QProcess> first;
        startAndWait(first);
        auto second = start();
        QVERIFY(second->waitForFinished(5000));
        QCOMPARE(second->exitCode(), 3);
        QVERIFY(QString::fromUtf8(second->readAllStandardError()).contains(u"already running"_s));
        QVERIFY(nameOwned());                                  // the first one is untouched
        QVERIFY(signalProcess(*first, SIGTERM));
        expectCleanExit(*first);
    }

    void signalsQuitCleanly_data()
    {
        QTest::addColumn<int>("signo");
        QTest::newRow("SIGTERM") << int(SIGTERM);
        QTest::newRow("SIGINT") << int(SIGINT);
        QTest::newRow("SIGHUP") << int(SIGHUP);
    }
    void signalsQuitCleanly()
    {
        QFETCH(int, signo);
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QVERIFY(signalProcess(*p, signo));
        expectCleanExit(*p);
        QVERIFY(QString::fromUtf8(p->readAllStandardError()).contains(u"quitting"_s));
    }

    void existingSettingsUntouched()
    {
        const QString file = m_home.path() + u"/solwind/settings.json"_s;
        QDir().mkpath(m_home.path() + u"/solwind"_s);
        const QByteArray text = "{\"version\": 1, \"safety\": 80, \"configs\": {}}";
        { QFile f(file); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(text); }
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QDBusInterface api(service, path, service);
        QCOMPARE(QDBusReply<QVariantMap>(api.call(u"Status"_s)).value().value(u"settingsLoaded"_s).toBool(), true);
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), text);                           // read only: byte for byte the same
        f.remove();
    }

    void busGoneQuits()
    {
        // A bus of its own that the test can take away: the daemon must quit (cleanly, exit 1) rather than run on
        // without its name, where a second copy could take over the fans too
        QProcess bus;
        bus.start(u"dbus-daemon"_s, { u"--session"_s, u"--nofork"_s, u"--print-address=1"_s });
        QVERIFY(bus.waitForStarted(3000));
        QVERIFY(bus.waitForReadyRead(5000));
        const QString addr = QString::fromUtf8(bus.readLine()).trimmed();
        QVERIFY(!addr.isEmpty());
        QProcessEnvironment env;
        env.insert(u"DBUS_SESSION_BUS_ADDRESS"_s, addr);
        auto p = start(env);
        QVERIFY(p->waitForStarted(3000));
        {
            QDBusConnection c = QDBusConnection::connectToBus(addr, u"own-bus"_s);
            QVERIFY(c.isConnected());
            QTRY_VERIFY_WITH_TIMEOUT(c.interface()->isServiceRegistered(service), 5000);
        }
        QDBusConnection::disconnectFromBus(u"own-bus"_s);
        bus.terminate();
        QVERIFY(bus.waitForFinished(3000));
        QVERIFY(p->waitForFinished(5000));
        QCOMPARE(p->exitStatus(), QProcess::NormalExit);
        QCOMPARE(p->exitCode(), 1);
        QVERIFY(QString::fromUtf8(p->readAllStandardError()).contains(u"went away"_s));
    }

    // ---------- phase 2: reading ----------
    // solwind fan (solwindd --fan): one fan's setting or the Global one changed from what it is now, the parts not given
    // kept; solwindd refuses what is out of range; a fan set under the Global setting is said
    void fanCommand()
    {
        // (its own settings: the other tests start from none)
        const qsizetype callsBefore = m_world.calls().size();
        QTemporaryDir home;
        QProcessEnvironment own;
        own.insert(u"XDG_CONFIG_HOME"_s, home.path());
        std::unique_ptr<QProcess> p = start(own);
        QVERIFY(p->waitForStarted(3000));
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
        const QString fans = u"/solwind/Fans"_s;
        QTRY_VERIFY_WITH_TIMEOUT(getProperty(fans, u"solwind.Fans"_s, u"Running"_s).toBool(), 5000);
        QString lang = u"en"_s;
        auto run = [&](const QStringList &args, QString *out = nullptr, QString *err = nullptr) {
            QProcess c;
            QProcessEnvironment env = m_world.env();
            env.insert(u"SOLWIND_LANG"_s, lang);              // (as bin/solwind gives it)
            c.setProcessEnvironment(env);
            c.start(QStringLiteral(SOLWINDD_PATH), QStringList{ u"--fan"_s } + args);
            c.waitForFinished(10000);
            if (out) *out = QString::fromUtf8(c.readAllStandardOutput()).trimmed();
            if (err) *err = QString::fromUtf8(c.readAllStandardError()).trimmed();
            return c.exitCode();
        };
        auto setting = [&](int i) { return getProperty(fans, u"solwind.Fans"_s, u"FanSettings"_s).value<VariantMapList>().value(i); };
        auto curveOf = [&](const QVariantMap &m) {
            QStringList pts;
            const QVariant c = m.value(u"curve"_s);
            const VariantMapList l = c.canConvert<QDBusArgument>() ? qdbus_cast<VariantMapList>(c.value<QDBusArgument>()) : c.value<VariantMapList>();
            for (const QVariantMap &pt : l) pts << u"%1:%2"_s.arg(pt.value(u"t"_s).toInt()).arg(pt.value(u"s"_s).toInt());
            return pts.join(u' ');
        };
        const QString defaultCurve = curveOf(setting(0));
        QString out, err;
        QCOMPARE(run({ u"1"_s, u"fixed"_s, u"40"_s }, &out), 0);
        QCOMPARE(out, u"Fan 1: fixed 40%"_s);
        QTRY_COMPARE_WITH_TIMEOUT(setting(0).value(u"mode"_s).toInt(), 1, 3000);
        QCOMPARE(setting(0).value(u"fixed"_s).toDouble(), 0.4);
        QCOMPARE(curveOf(setting(0)), defaultCurve);              // (kept)
        QCOMPARE(run({ u"2"_s, u"curve"_s, u"45:20"_s, u"60:50"_s, u"80:100"_s, u"--source"_s, u"gpu"_s }, &out), 0);
        QCOMPARE(out, u"Fan 2: curve 45:20 60:50 80:100 (source gpu)"_s);
        QTRY_COMPARE_WITH_TIMEOUT(setting(1).value(u"mode"_s).toInt(), 2, 3000);
        QCOMPARE(curveOf(setting(1)), u"45:20 60:50 80:100"_s);
        QCOMPARE(setting(1).value(u"src"_s).toString(), u"gpu"_s);
        QCOMPARE(run({ u"1"_s, u"curve"_s }), 0);                  // the curve it has
        QTRY_COMPARE_WITH_TIMEOUT(setting(0).value(u"mode"_s).toInt(), 2, 3000);
        QCOMPARE(curveOf(setting(0)), defaultCurve);
        QCOMPARE(setting(0).value(u"fixed"_s).toDouble(), 0.4);    // (kept)
        lang = u"tr"_s;
        QCOMPARE(run({ u"1"_s, u"fixed"_s, u"35"_s }, &out), 0);
        QCOMPARE(out, u"Fan 1: sabit %35"_s);                       // (the percent sign first)
        QCOMPARE(run({ u"1"_s, u"auto"_s }, &out), 0);
        QCOMPARE(out, u"Fan 1: otomatik"_s);
        QCOMPARE(run({ u"3"_s, u"auto"_s }, nullptr, &err), 2);
        QCOMPARE(err, u"fan 3 yok: 2 fan var (1 ile 2 arası)"_s);
        lang = u"en"_s;
        QTRY_COMPARE_WITH_TIMEOUT(setting(0).value(u"mode"_s).toInt(), 0, 3000);
        // refused
        QCOMPARE(run({ u"3"_s, u"auto"_s }, nullptr, &err), 2);
        QCOMPARE(err, u"no fan 3: there are 2 (1 to 2)"_s);
        QCOMPARE(run({ u"1"_s, u"fixed"_s, u"140"_s }), 2);
        QCOMPARE(run({ u"1"_s, u"curve"_s, u"45:20"_s, u"40:50"_s }, nullptr, &err), 2);   // (solwindd's check)
        QVERIFY2(err.contains(u"rise"_s), qPrintable(err));
        QCOMPARE(run({ u"1"_s, u"curve"_s, u"45-20"_s, u"60:50"_s }), 2);
        QCOMPARE(run({ u"0"_s, u"auto"_s }), 2);
        QCOMPARE(run({ u"1"_s, u"loud"_s }), 2);
        QCOMPARE(setting(0).value(u"mode"_s).toInt(), 0);          // (nothing changed by those)
        // Global
        QCOMPARE(run({ u"all"_s, u"fixed"_s, u"60"_s }, &out), 0);
        QCOMPARE(out, u"Global setting (every fan): fixed 60%"_s);
        QTRY_VERIFY_WITH_TIMEOUT(getProperty(fans, u"solwind.Fans"_s, u"GlobalOn"_s).toBool(), 3000);
        QCOMPARE(getProperty(fans, u"solwind.Fans"_s, u"Global"_s).toMap().value(u"fixed"_s).toDouble(), 0.6);
        QCOMPARE(run({ u"1"_s, u"fixed"_s, u"30"_s }, nullptr, &err), 0);
        QVERIFY2(err.contains(u"it left the Global setting"_s), qPrintable(err));   // (it ruled fan 1 too: off now, and fan 2 keeps it)
        QTRY_VERIFY_WITH_TIMEOUT(!getProperty(fans, u"solwind.Fans"_s, u"GlobalOn"_s).toBool(), 3000);
        QCOMPARE(setting(0).value(u"fixed"_s).toDouble(), 0.3);
        QCOMPARE(setting(1).value(u"fixed"_s).toDouble(), 0.6);
        QCOMPARE(run({ u"all"_s, u"auto"_s }), 0);
        QCOMPARE(run({ u"all"_s, u"off"_s }, &out), 0);
        QCOMPARE(out, u"Global setting off: every fan follows its own setting"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!getProperty(fans, u"solwind.Fans"_s, u"GlobalOn"_s).toBool(), 3000);
        // Fans "id" and SetFanById (API 2): NBFC's fans give no id of their own, so they are known by position
        const VariantMapList list = getProperty(fans, u"solwind.Fans"_s, u"Fans"_s).value<VariantMapList>();
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].value(u"id"_s).toString(), u"#0"_s);
        QCOMPARE(list[1].value(u"id"_s).toString(), u"#1"_s);
        QVERIFY(list[0].contains(u"follows"_s) && list[0].contains(u"linked"_s));
        QCOMPARE(list[0].value(u"linked"_s).toBool(), false);   // (NBFC: no shared mode file of Solwind's)
        QVERIFY(!setting(1).contains(u"id"_s));                      // (FanSettings go back to SetFan as they are)
        QDBusInterface api(service, fans, u"solwind.Fans"_s);
        QVariantMap st{ { u"mode"_s, 1 }, { u"fixed"_s, 0.55 } };
        QDBusMessage r = api.call(u"SetFanById"_s, u"#1"_s, st);
        QVERIFY2(r.type() == QDBusMessage::ReplyMessage, qPrintable(r.errorMessage()));
        QTRY_COMPARE_WITH_TIMEOUT(setting(1).value(u"fixed"_s).toDouble(), 0.55, 3000);
        r = api.call(u"SetFanById"_s, u"json:x:y:pwm1"_s, st);
        QCOMPARE(r.errorName(), u"solwind.Error.Usage"_s);
        QCOMPARE(r.errorMessage(), u"no fan json:x:y:pwm1"_s);
        r = api.call(u"SetFanById"_s, u"#1"_s, QVariantMap{ { u"mode"_s, 1 }, { u"fixed"_s, 1.5 } });
        QCOMPARE(r.errorName(), u"solwind.Error.Usage"_s);          // (SetFan's checks)
        auto follows = [&](int i) {
            return getProperty(fans, u"solwind.Fans"_s, u"Fans"_s).value<VariantMapList>().value(i).value(u"follows"_s).toString();
        };
        QTRY_COMPARE_WITH_TIMEOUT(follows(1), QString(), 3000);     // Fixed follows no temperature
        QCOMPARE(api.call(u"SetFanById"_s, u"#1"_s, QVariantMap{ { u"mode"_s, 2 } }).type(), QDBusMessage::ReplyMessage);
        QTRY_COMPARE_WITH_TIMEOUT(follows(1), u"cpu"_s, 5000);      // a Curve on the CPU (the default source)
        QCOMPARE(api.call(u"SetFanById"_s, u"#1"_s, QVariantMap{ { u"mode"_s, 0 } }).type(), QDBusMessage::ReplyMessage);
        QTRY_COMPARE_WITH_TIMEOUT(setting(1).value(u"mode"_s).toInt(), 0, 3000);
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
        m_askedCalls = m_world.calls().mid(callsBefore);
        // (the fake NBFC as the other tests know it: these speeds went to it)
        m_world.state(true, false, u"TestA"_s, 50, { { u"CPU Fan"_s, false, 44 }, { u"GPU Fan"_s } });
    }

    // Daemon.ProbePlugins (API 2): the drafts of solwind plugin probe for a client (a "add your laptop" page)
    void probeOverDBus()
    {
        const QString hw = m_world.sysRoot() + u"/sys/class/hwmon/hwmon1"_s;
        const QStringList added{ hw + u"/pwm1"_s, hw + u"/pwm1_enable"_s, hw + u"/pwm2"_s };
        FakeWorld::writeAt(added[0], "128\n");
        FakeWorld::writeAt(added[1], "2\n");
        FakeWorld::writeAt(added[2], "128\n");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QDBusMessage m = QDBusMessage::createMethodCall(service, path, u"solwind.Daemon"_s, u"ProbePlugins"_s);
        const QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 10000);
        for (const QString &f : added) QFile::remove(f);              // (the other tests know hwmon1 without them)
        QCOMPARE(r.type(), QDBusMessage::ReplyMessage);
        QCOMPARE(r.signature(), u"aa{sv}as"_s);
        const VariantMapList drafts = qdbus_cast<VariantMapList>(r.arguments().at(0).value<QDBusArgument>());
        const auto fan = std::find_if(drafts.begin(), drafts.end(), [](const QVariantMap &d) { return d.value(u"kind"_s) == u"fan"_s; });
        QVERIFY(fan != drafts.end());
        QVERIFY2(fan->value(u"id"_s).toString().endsWith(u"/hp-fan"_s), qPrintable(fan->value(u"id"_s).toString()));
        QCOMPARE(fan->value(u"dir"_s).toString(), hw);
        QString why;
        QVERIFY2(JsonPlugin::parse(fan->value(u"json"_s).toString().toUtf8(), fan->value(u"id"_s).toString(), &why), qPrintable(why));
        QVERIFY(fan->value(u"verify"_s).toStringList().join(u'\n').contains(u"minPercent"_s));
        QVERIFY(!fan->value(u"read"_s).toStringList().isEmpty());
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
    }

    void readingsOverDBus()
    {
        const QString igpu = u"0000:00:02.0"_s;
        m_world.pci(igpu, "0x8086", "0x030000", "active");
        m_world.drmNodes(igpu, { u"renderD128"_s });
        m_world.write(u"lspci/0000:00:02.0"_s, "Device:\tRaptor Lake-P [Iris Xe Graphics]\n");
        m_world.fd(100, 3, "/dev/dri/renderD128", "drm-driver:\ti915\ndrm-client-id:\t7\ndrm-engine-render:\t5000 ns\n");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        const QString fans = u"/solwind/Fans"_s, sens = u"/solwind/Sensors"_s;
        QString sig;
        QTRY_VERIFY_WITH_TIMEOUT(getProperty(fans, u"solwind.Fans"_s, u"Running"_s).toBool(), 5000);
        const auto f = getProperty(fans, u"solwind.Fans"_s, u"Fans"_s, &sig).value<VariantMapList>();
        QCOMPARE(sig, u"aa{sv}"_s);
        QCOMPARE(f.size(), 2);
        QCOMPARE(f[0].value(u"name"_s).toString(), u"CPU Fan"_s);
        QCOMPARE(f[0].value(u"target"_s).toDouble(), 44.0);
        QCOMPARE(f[0].value(u"auto"_s).toBool(), false);
        QCOMPARE(getProperty(fans, u"solwind.Fans"_s, u"ConfigId"_s).toString(), u"TestA"_s);
        // (API 2) why it can't write: here it can
        const QVariantMap wb = getProperty(fans, u"solwind.Fans"_s, u"WriteBlocked"_s, &sig).toMap();
        QCOMPARE(sig, u"a{sv}"_s);
        QCOMPARE(wb.value(u"code"_s).toString(), QString());
        QVERIFY(wb.contains(u"reason"_s) && wb.contains(u"command"_s) && wb.contains(u"action"_s));
        QCOMPARE(getProperty(fans, u"solwind.Fans"_s, u"Temp"_s).toDouble(), 50.0);
        // Notifications are on by default, so the sensors are read even with no client (the critical warning)
        QTRY_COMPARE_WITH_TIMEOUT(getProperty(sens, u"solwind.Sensors"_s, u"Cpu"_s).toDouble(), 52.0, 8000);
        const auto r = getProperty(sens, u"solwind.Sensors"_s, u"Readings"_s, &sig).value<VariantMapList>();
        QCOMPARE(sig, u"aa{sv}"_s);
        QCOMPARE(r[0].value(u"label"_s).toString(), u"CPU"_s);
        QVERIFY(r[0].contains(u"usage"_s));
        // The iGPU's usage is looked for only while a client watches the fans
        const auto igpuUsage = [&] {
            for (const QVariantMap &row : getProperty(sens, u"solwind.Sensors"_s, u"Readings"_s).value<VariantMapList>())
                if (row.value(u"label"_s) == u"iGPU"_s) return row.value(u"usage"_s).toDouble();
            return -1.0;                                      // no such row
        };
        QVERIFY(std::isnan(igpuUsage()));
        QDBusInterface api(service, path, service);
        QCOMPARE(api.call(u"Watch"_s, u"fans"_s).type(), QDBusMessage::ReplyMessage);
        QTRY_COMPARE_WITH_TIMEOUT(igpuUsage(), 0.0, 12000);   // known, and idle
        QCOMPARE(api.call(u"Unwatch"_s, u"fans"_s).type(), QDBusMessage::ReplyMessage);
        QTRY_VERIFY_WITH_TIMEOUT(std::isnan(igpuUsage()), 8000);
        QDir(m_world.sysRoot() + u"/sys/bus/pci/devices/"_s + igpu).removeRecursively();
        QDir(m_world.sysRoot() + u"/proc"_s).removeRecursively();
        QCOMPARE(getProperty(sens, u"solwind.Sensors"_s, u"Rpms"_s, &sig).value<DoubleList>(), (DoubleList{ 3100, 3400 }));
        QCOMPARE(sig, u"ad"_s);
        // RPM next to NBFC's fans (the driver has as many fans as NBFC)
        QTRY_COMPARE_WITH_TIMEOUT(getProperty(fans, u"solwind.Fans"_s, u"Fans"_s).value<VariantMapList>()[1].value(u"rpm"_s).toDouble(), 3400.0, 8000);
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
    }

    void changesAreSignalled()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QDBusConnection bus = QDBusConnection::sessionBus();
        QVERIFY(bus.connect(service, u"/solwind/Fans"_s, u"org.freedesktop.DBus.Properties"_s, u"PropertiesChanged"_s,
                            this, SLOT(onFansChanged(QString,QVariantMap,QStringList))));
        QVERIFY(bus.connect(service, u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Sampled"_s, this, SLOT(onSampled(QVariantMap))));
        QDBusInterface api(service, path, service);
        QVERIFY(api.call(u"Watch"_s, u"window"_s).type() == QDBusMessage::ReplyMessage);   // NBFC every 2 s
        // The first read and what it changed (ConfigId among it) are over before anything is counted: signals of one
        // connection arrive in order, so once a second read's sample is here, the first read's changes came before it
        QTRY_VERIFY_WITH_TIMEOUT(m_sampled >= 2, 10000);
        m_changed.clear();
        m_sampled = 0;
        m_world.state(true, false, u"TestA"_s, 50, { { u"CPU Fan"_s, false, 61 }, { u"GPU Fan"_s } });
        QTRY_VERIFY_WITH_TIMEOUT(m_changed.contains(u"Fans"_s), 6000);
        QVERIFY(!m_changed.contains(u"ConfigId"_s));          // only what changed
        QTRY_VERIFY_WITH_TIMEOUT(m_sampled >= 1, 5000);
        const QDBusReply<VariantMapList> h = QDBusInterface(service, u"/solwind/Fans"_s, u"solwind.Fans"_s).call(u"History"_s);
        QVERIFY2(h.isValid(), qPrintable(h.error().message()));
        QVERIFY(h.value().size() >= 1);
        QCOMPARE(h.value().last().value(u"cpu"_s).toDouble(), 50.0);
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
        bus.disconnect(service, u"/solwind/Fans"_s, u"org.freedesktop.DBus.Properties"_s, u"PropertiesChanged"_s,
                       this, SLOT(onFansChanged(QString,QVariantMap,QStringList)));
        bus.disconnect(service, u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Sampled"_s, this, SLOT(onSampled(QVariantMap)));
    }

    void watchTopics()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QDBusInterface api(service, path, service);
        auto status = [&] { return QDBusReply<QVariantMap>(api.call(u"Status"_s)).value(); };
        QCOMPARE(status().value(u"mode"_s).toString(), u"control"_s);
        QCOMPARE(status().value(u"nbfcPollMs"_s).toInt(), 5000);
        QCOMPARE(status().value(u"fanPollMs"_s).toInt(), 5000);
        QCOMPARE(status().value(u"sensorsFast"_s).toBool(), false);
        const QDBusMessage bad = api.call(u"Watch"_s, u"bogus"_s);
        QCOMPARE(bad.type(), QDBusMessage::ErrorMessage);
        QCOMPARE(bad.errorName(), u"org.freedesktop.DBus.Error.InvalidArgs"_s);
        {
            // A second client asks for the window pace, then goes away without saying so
            QDBusConnection other = QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"other-client"_s);
            QDBusInterface api2(service, path, service, other);
            QCOMPARE(api2.call(u"Watch"_s, u"window"_s).type(), QDBusMessage::ReplyMessage);
            QCOMPARE(status().value(u"nbfcPollMs"_s).toInt(), 2000);
            QCOMPARE(status().value(u"sensorsFast"_s).toBool(), true);
        }
        QDBusConnection::disconnectFromBus(u"other-client"_s);
        QTRY_COMPARE_WITH_TIMEOUT(status().value(u"nbfcPollMs"_s).toInt(), 5000, 3000);    // forgotten by itself
        QCOMPARE(api.call(u"Watch"_s, u"window"_s).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(status().value(u"nbfcPollMs"_s).toInt(), 2000);
        QCOMPARE(api.call(u"Unwatch"_s, u"window"_s).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(status().value(u"nbfcPollMs"_s).toInt(), 5000);
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
    }

    void recommendOverDBus()
    {
        m_world.write(u"recommend.txt"_s, "TestB  x\n");
        FakeWorld::writeAt(m_world.nbfcRoot() + u"/usr/share/nbfc/configs/TestB.json"_s, "{}");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QDBusInterface fans(service, u"/solwind/Fans"_s, u"solwind.Fans"_s);
        QTRY_VERIFY_WITH_TIMEOUT(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Configs"_s).toStringList().contains(u"TestB"_s), 5000);
        const QDBusMessage r = fans.call(u"Recommend"_s);
        QCOMPARE(r.type(), QDBusMessage::ReplyMessage);
        QCOMPARE(r.arguments().value(0).toBool(), true);
        QCOMPARE(r.arguments().value(1).toStringList(), QStringList{ u"TestB"_s });
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
    }

    // ---------- plugins ----------
    void pluginsOfThisBuild()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        const VariantMapList list = qvariant_cast<VariantMapList>(getProperty(path, service, u"Plugins"_s));
        QStringList ids, loaded;
        for (const QVariantMap &m : list) {
            ids << m.value(u"id"_s).toString();
            loaded << m.value(u"file"_s).toString();
        }
        // Every file of the build's plugin folder, so a new plugin needs no change here
        QStringList files;
        QDirIterator it(QStringLiteral(PLUGINS_DIR), { u"*.plugin.json"_s }, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) files << it.next();
        files.sort();
        loaded.sort();
        QCOMPARE(loaded, files);
        // (by priority: HP's zone plugins are asked before the single light, as the old built-in order)
        const qsizetype zones = ids.indexOf(u"HP/hp-wmi-keyboard-zones"_s), rgbZones = ids.indexOf(u"HP/hp-wmi-rgb-zones"_s);
        QVERIFY(zones >= 0 && zones < rgbZones && rgbZones < ids.indexOf(u"HP/hp-wmi-keyboard"_s));
        const QVariantMap nbfc = list.value(ids.indexOf(u"NBFC/nbfc"_s));
        QCOMPARE(nbfc.value(u"kind"_s).toString(), u"fan"_s);
        QCOMPARE(nbfc.value(u"brand"_s).toString(), u"NBFC"_s);
        QCOMPARE(nbfc.value(u"file"_s).toString(), QStringLiteral(PLUGINS_DIR) + u"/NBFC/nbfc.plugin.json"_s);
        QCOMPARE(list[zones].value(u"kind"_s).toString(), u"keyboard"_s);
        // (only one fan plugin drives the fans: NBFC's priority comes first)
        for (const QVariantMap &m : list)
            QCOMPARE(m.value(u"used"_s).toBool(), m.value(u"kind"_s).toString() == u"keyboard"_s || m.value(u"id"_s).toString() == u"NBFC/nbfc"_s);
        QCOMPARE(qvariant_cast<VariantMapList>(getProperty(path, service, u"PluginFailures"_s)).size(), 0);
        QCOMPARE(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Plugin"_s).toString(), u"NBFC/nbfc"_s);
        QCOMPARE(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"HasService"_s).toBool(), true);
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
    }

    // No plugin installed: it runs, reads the sensors, refuses every fan change and says why; NBFC is never run
    void withoutPlugins()
    {
        QTemporaryDir none;
        const QString led = m_world.sysRoot() + u"/sys/class/leds/hp::kbd_backlight"_s;
        FakeWorld::writeAt(led + u"/brightness"_s, "200\n");
        FakeWorld::writeAt(led + u"/max_brightness"_s, "255\n");
        FakeWorld::writeAt(led + u"/multi_index"_s, "red green blue\n");
        FakeWorld::writeAt(led + u"/multi_intensity"_s, "10 20 30\n");
        const QString drv = m_world.sysRoot() + u"/sys/bus/platform/drivers/hp-wmi"_s;
        QDir().mkpath(drv);
        QDir().mkpath(led + u"/device"_s);
        QFile::link(drv, led + u"/device/driver"_s);
        const qsizetype nbfcRuns = m_world.calls().count("nbfc ");

        QProcessEnvironment env;
        env.insert(u"SOLWIND_PLUGIN_PATH"_s, none.path());
        auto p = start(env);
        QVERIFY(p->waitForStarted(3000));
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
        const QString fansPath = u"/solwind/Fans"_s, fansIface = u"solwind.Fans"_s;
        QCOMPARE(qvariant_cast<VariantMapList>(getProperty(path, service, u"Plugins"_s)).size(), 0);
        QCOMPARE(getProperty(fansPath, fansIface, u"Plugin"_s).toString(), QString());
        QCOMPARE(getProperty(fansPath, fansIface, u"HasService"_s).toBool(), false);
        QCOMPARE(getProperty(fansPath, fansIface, u"Running"_s).toBool(), false);
        QCOMPARE(qvariant_cast<VariantMapList>(getProperty(fansPath, fansIface, u"Fans"_s)).size(), 0);
        QCOMPARE(getProperty(fansPath, fansIface, u"BoostBlocked"_s).toString(), u"No fan plugin is installed"_s);
        QDBusInterface fans(service, fansPath, fansIface);
        QDBusMessage r = fans.call(u"SetBoost"_s, qlonglong(5));
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(r.errorMessage(), u"No fan plugin is installed"_s);
        QCOMPARE(codeOf(r), u"no-plugin"_s);                               // (Daemon.LastRefusal, docs/DBUS.md)
        for (const auto &[method, args] : QList<std::pair<QString, QVariantList>>{
                 { u"SetFan"_s, { 0, QVariantMap{ { u"mode"_s, 0 } } } }, { u"SetGlobalOn"_s, { true } },
                 { u"ApplyProfile"_s, { u"quiet"_s, false } }, { u"SaveProfile"_s, { u"Mine"_s } } })
            QCOMPARE(codeOf(fans.callWithArgumentList(QDBus::Block, method, args)), u"no-plugin"_s);
        r = fans.call(u"StartService"_s);
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(r.errorMessage(), u"This fan plugin has no service to control"_s);
        QCOMPARE(codeOf(r), u"no-plugin"_s);
        r = fans.call(u"Recommend"_s);
        QCOMPARE(r.type(), QDBusMessage::ReplyMessage);
        QCOMPARE(r.arguments().value(0).toBool(), false);
        r = fans.call(u"StatusText"_s);
        QCOMPARE(r.arguments().value(0).toString(), u"No fan plugin is installed"_s);
        // The light is there, but nothing takes it
        const QString kbdPath = u"/solwind/Keyboard"_s, kbdIface = u"solwind.Keyboard"_s;
        QTRY_VERIFY_WITH_TIMEOUT(getProperty(kbdPath, kbdIface, u"Ready"_s).toBool(), 5000);
        QCOMPARE(getProperty(kbdPath, kbdIface, u"Available"_s).toBool(), false);
        QCOMPARE(getProperty(kbdPath, kbdIface, u"Notes"_s).toStringList(), QStringList{ u"no-plugin"_s });
        const QVariantMap blocked = getProperty(kbdPath, kbdIface, u"WriteBlocked"_s).toMap();
        QCOMPARE(blocked.value(u"code"_s).toString(), u"no-plugin"_s);
        QCOMPARE(blocked.value(u"command"_s).toString(), u"solwind plugins"_s);
        r = QDBusInterface(service, kbdPath, kbdIface).call(u"StatusText"_s);
        QCOMPARE(r.arguments().value(0).toString(),
                 u"Found the keyboard light hp::kbd_backlight (driver hp-wmi), but no installed plugin supports it."_s);
        r = QDBusInterface(service, kbdPath, kbdIface).call(u"SetColor"_s, u"#00ff00"_s);
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(codeOf(r), u"no-plugin"_s);                               // (as WriteBlocked says)
        // (readings go on without a fan plugin)
        QDBusInterface daemon(service, path, service);
        QVERIFY(daemon.call(u"Watch"_s, u"fans"_s).type() == QDBusMessage::ReplyMessage);
        QTRY_VERIFY_WITH_TIMEOUT(getProperty(u"/solwind/Sensors"_s, u"solwind.Sensors"_s, u"Cpu"_s).toDouble() == 52, 8000);

        QCOMPARE(daemon.call(u"Quit"_s).type(), QDBusMessage::ReplyMessage);
        expectCleanExit(*p);
        QCOMPARE(m_world.calls().count("nbfc "), nbfcRuns);     // NBFC never run
        QFile light(led + u"/multi_intensity"_s);
        QVERIFY(light.open(QIODevice::ReadOnly));
        QCOMPARE(light.readAll(), QByteArray("10 20 30\n"));    // nothing written to it
        QVERIFY(QDir(m_world.sysRoot() + u"/sys/class/leds"_s).removeRecursively());
    }

    // What isn't loaded, and why: not a plugin, built for another SDK, no kind, a link, a file or a folder others can
    // change, the same plugin a second time (the first folder wins); a fan plugin file that makes no fan plugin, one that
    // throws while making it
    void pluginFolderChecks()
    {
        QTemporaryDir d;
        const QString root = d.path();
        const QString built = QStringLiteral(PLUGINS_DIR);
        FakeWorld::writeAt(root + u"/HP/old.so"_s, "a C++ plugin of Solwind 1.2");
        QDir().mkpath(root + u"/Links"_s);
        QVERIFY(QFile::link(built + u"/HP/hp-wmi-keyboard-zones.plugin.json"_s, root + u"/Links/zones.plugin.json"_s));
        QDir().mkpath(root + u"/GW"_s);
        QVERIFY(QFile::copy(built + u"/HP/hp-wmi-keyboard-zones.plugin.json"_s, root + u"/GW/zones.plugin.json"_s));
        QVERIFY(QFile::setPermissions(root + u"/GW/zones.plugin.json"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::WriteGroup));
        QDir().mkpath(root + u"/Open"_s);
        QVERIFY(QFile::copy(built + u"/NBFC/nbfc.plugin.json"_s, root + u"/Open/nbfc.plugin.json"_s));
        QVERIFY(QFile::setPermissions(root + u"/Open"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                                         | QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup));
        // (a folder others can change, above the plugin's own folder)
        QDir().mkpath(root + u"/Shared/HP"_s);
        QVERIFY(QFile::copy(built + u"/HP/hp-wmi-rgb-zones.plugin.json"_s, root + u"/Shared/HP/hp-wmi-rgb-zones.plugin.json"_s));
        QVERIFY(QFile::setPermissions(root + u"/Shared"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                                           | QFile::ReadOther | QFile::WriteOther | QFile::ExeOther));
        // One that is fine, one that says another id than its place, one with a typo, one others can change
        FakeWorld::writeAt(root + u"/Json/kbd.plugin.json"_s, R"({"solwind": 1, "id": "Json/kbd", "kind": "keyboard",
            "version": "2.0.0", "priority": 200, "keyboard": {"backend": "led-mono", "lights": "named", "name": "x::kbd_backlight"}})");
        FakeWorld::writeAt(root + u"/Json/wrongid.plugin.json"_s, R"({"solwind": 1, "id": "Json/other", "kind": "keyboard", "version": "1"})");
        FakeWorld::writeAt(root + u"/Json/typo.plugin.json"_s, R"({"solwind": 1, "id": "Json/typo", "kind": "keyboard", "versoin": "1"})");
        FakeWorld::writeAt(root + u"/Json/open.plugin.json"_s, "{}");
        QVERIFY(QFile::setPermissions(root + u"/Json/open.plugin.json"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::WriteOther));
        QProcessEnvironment env;
        env.insert(u"SOLWIND_PLUGIN_PATH"_s, root);
        auto p = start(env);
        QVERIFY(p->waitForStarted(3000));
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
        const VariantMapList list = qvariant_cast<VariantMapList>(getProperty(path, service, u"Plugins"_s));
        QCOMPARE(list.size(), 1);
        QCOMPARE(list[0].value(u"id"_s).toString(), u"Json/kbd"_s);
        QCOMPARE(list[0].value(u"format"_s).toString(), u"json"_s);
        QCOMPARE(list[0].value(u"version"_s).toString(), u"2.0.0"_s);
        QCOMPARE(list[0].value(u"file"_s).toString(), root + u"/Json/kbd.plugin.json"_s);
        QCOMPARE(list[0].value(u"used"_s).toBool(), true);
        QMap<QString, QString> why;
        for (const QVariantMap &m : qvariant_cast<VariantMapList>(getProperty(path, service, u"PluginFailures"_s)))
            why.insert(m.value(u"file"_s).toString().mid(root.size() + 1), m.value(u"why"_s).toString());
        QCOMPARE(why.value(u"HP/old.so"_s), u"a C++ plugin: Solwind 1.3.0 and newer only take JSON ones (solwind plugin update)"_s);
        QCOMPARE(why.value(u"Open/nbfc.plugin.json"_s), u"others can change its folder "_s + root + u"/Open"_s);
        QCOMPARE(why.value(u"Shared/HP/hp-wmi-rgb-zones.plugin.json"_s), u"others can change its folder "_s + root + u"/Shared"_s);
        QCOMPARE(why.value(u"Links/zones.plugin.json"_s), u"a link (install the file itself)"_s);
        QCOMPARE(why.value(u"GW/zones.plugin.json"_s), u"others can change it"_s);
        QCOMPARE(why.value(u"Json/wrongid.plugin.json"_s), u"its id \"Json/other\" isn't its place in the plugin folder (Json/wrongid)"_s);
        QCOMPARE(why.value(u"Json/typo.plugin.json"_s), u"the file: unknown field \"versoin\""_s);
        QCOMPARE(why.value(u"Json/open.plugin.json"_s), u"others can change it"_s);
        QCOMPARE(why.size(), 8);
        QCOMPARE(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Plugin"_s).toString(), QString());
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
    }

    void nothingWrittenUnasked()
    {
        // Whatever ran in these tests (no saved settings, no change asked for): no command that changes NBFC, and no
        // settings file
        QByteArray c = m_world.calls();
        if (!m_askedCalls.isEmpty()) c.replace(m_askedCalls, "");   // (asked for: fanCommand)
        QVERIFY(c.contains("systemctl is-enabled nbfc_service"));   // the daemons' calls are in this log
        QVERIFY2(!c.contains("nbfc set") && !c.contains("nbfc start") && !c.contains("nbfc stop")
                 && !c.contains("nbfc restart") && !c.contains("config -s"), c.constData());
        QVERIFY(!QFile::exists(m_home.path() + u"/solwind/settings.json"_s));
    }

    // The interfaces as clients see them are the ones in docs/dbus/*.xml (for code generators, and so a change to the
    // API is never made by accident). After a deliberate change: SOLWIND_UPDATE_DBUS_XML=1 writes them again.
    void introspectionMatchesTheDocs()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        const bool update = qEnvironmentVariable("SOLWIND_UPDATE_DBUS_XML") == u"1"_s;
        static const QRegularExpression iface(u"<interface name=\"(solwind\\.[A-Za-z]+)\">.*?</interface>"_s,
                                              QRegularExpression::DotMatchesEverythingOption);
        QStringList seen;
        for (const QString &obj : { u"/solwind"_s, u"/solwind/Sensors"_s, u"/solwind/Fans"_s, u"/solwind/Keyboard"_s }) {
            const QDBusReply<QString> xml = QDBusInterface(service, obj, u"org.freedesktop.DBus.Introspectable"_s).call(u"Introspect"_s);
            QVERIFY2(xml.isValid(), qPrintable(obj));
            const QRegularExpressionMatch m = iface.match(xml.value());
            QVERIFY2(m.hasMatch(), qPrintable(obj));
            const QString file = QStringLiteral(DBUS_XML_DIR) + u'/' + m.captured(1) + u".xml"_s;
            const QByteArray text = "<!-- " + obj.toUtf8() + ", generated from solwindd: see backend/tests/tst_daemon.cpp -->\n"
                                  + m.captured(0).toUtf8() + '\n';
            seen << m.captured(1);
            if (update) { FakeWorld::writeAt(file, text); continue; }
            QFile f(file);
            QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(file + u" is missing: SOLWIND_UPDATE_DBUS_XML=1"_s));
            QVERIFY2(f.readAll() == text, qPrintable(m.captured(1) + u" differs from "_s + file
                                                     + u" (a deliberate change: SOLWIND_UPDATE_DBUS_XML=1, and docs/DBUS.md)"_s));
        }
        QCOMPARE(seen, (QStringList{ u"solwind.Daemon"_s, u"solwind.Sensors"_s, u"solwind.Fans"_s, u"solwind.Keyboard"_s }));
        QCOMPARE(QDBusInterface(service, path, service).property("ApiVersion").toUInt(), DaemonApi::currentApiVersion);
        QDBusInterface(service, path, service).call(u"Quit"_s);
        expectCleanExit(*p);
    }

    // An untested fan plugin (here a JSON one) only reads: a change is refused, saying how to test it; with the marker
    // of `solwind plugin test` it writes, and Trust and Plugins say so. Own settings folder: nothing of the others'.
    void untestedPluginRefusesUntilTested()
    {
        QTemporaryDir d, cfg;
        const QString hw = m_world.sysRoot() + u"/sys/class/hwmon/hwmon7"_s;
        FakeWorld::writeAt(hw + u"/pwm1_enable"_s, "2\n");
        FakeWorld::writeAt(hw + u"/pwm1"_s, "0\n");
        FakeWorld::writeAt(d.path() + u"/Test/jfan.plugin.json"_s, R"({"solwind": 1, "id": "Test/jfan", "kind": "fan", "version": "1",
            "fan": {"trust": "untested", "hwmon": {"name": "jfan"}, "mode": {"file": "pwm1_enable", "manual": 1, "auto": 2},
                    "fans": [{"name": "Fan", "pwm": "pwm1"}], "minPercent": 20}})");
        QProcessEnvironment env;
        env.insert(u"SOLWIND_PLUGIN_PATH"_s, d.path());
        env.insert(u"XDG_CONFIG_HOME"_s, cfg.path());
        auto read = [](const QString &f) { QFile x(f); return x.open(QIODevice::ReadOnly) ? x.readAll().trimmed() : QByteArray(); };
        QDBusInterface fans(service, u"/solwind/Fans"_s, u"solwind.Fans"_s);
        QVariantMap st{ { u"mode"_s, 1 }, { u"fixed"_s, 0.6 } };
        const auto blocked = [&] { return qdbus_cast<QVariantMap>(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"WriteBlocked"_s)); };
        {
            // Its driver isn't there (yet): not "no fan plugin is installed", and a restart is what a late driver needs
            auto p = start(env);
            QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
            QCOMPARE(blocked().value(u"code"_s).toString(), u"no-plugin"_s);
            QCOMPARE(blocked().value(u"command"_s).toString(), u"solwind restart"_s);
            const QDBusMessage r = fans.call(u"SetFan"_s, 0, st);
            QVERIFY2(r.errorMessage().contains(u"Test/jfan"_s) && r.errorMessage().contains(u"solwind restart"_s), qPrintable(r.errorMessage()));
            QVERIFY(signalProcess(*p, SIGTERM));
            expectCleanExit(*p);
        }
        FakeWorld::writeAt(hw + u"/name"_s, "jfan\n");
        if (geteuid() != 0) {
            // The driver's files are root's, as on a real laptop: a test wouldn't make it write, the fan helper would
            QVERIFY(QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner));
            auto p = start(env);
            QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Restored"_s).toBool(), 8000);
            QCOMPARE(blocked().value(u"code"_s).toString(), u"untested"_s);
            QCOMPARE(blocked().value(u"command"_s).toString(), u"solwind helper install Test/jfan"_s);
            QCOMPARE(fans.call(u"SetFan"_s, 0, st).errorMessage(), blocked().value(u"reason"_s).toString());
            QVERIFY(signalProcess(*p, SIGTERM));
            expectCleanExit(*p);
            QVERIFY(QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner | QFile::WriteOwner));
        }
        {
            auto p = start(env);
            QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Restored"_s).toBool(), 8000);
            QCOMPARE(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Trust"_s).toString(), u"untested"_s);
            const QDBusMessage r = fans.call(u"SetFan"_s, 0, st);
            QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
            QVERIFY2(r.errorMessage().contains(u"solwind plugin test Test/jfan"_s), qPrintable(r.errorMessage()));
            QCOMPARE(codeOf(r), u"untested"_s);
            QCOMPARE(codeOf(fans.call(u"StartService"_s)), u"unsupported"_s);
            QCOMPARE(read(hw + u"/pwm1_enable"_s), QByteArray("2"));
            const QVariantMap f = getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Fans"_s).value<VariantMapList>().value(0);
            QCOMPARE(f.value(u"min"_s).toInt(), 20);           // the plugin's minPercent
            QCOMPARE(f.value(u"state"_s).toString(), u"auto"_s);
            QVERIFY(signalProcess(*p, SIGTERM));
            expectCleanExit(*p);
        }
        FakeWorld::writeAt(d.path() + u"/Test/jfan.testing"_s, "");
        auto p = start(env);
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Restored"_s).toBool(), 8000);
        QCOMPARE(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Trust"_s).toString(), u"testing"_s);
        const VariantMapList list = qvariant_cast<VariantMapList>(getProperty(path, service, u"Plugins"_s));
        QVERIFY(list.size() == 1 && list[0].value(u"testing"_s).toBool());
        // (written only with a hand-back recorded first)
        QVERIFY(read(m_world.runtime() + u"/solwind/fan-hand-back"_s).contains(QFile::encodeName(hw + u"/pwm1_enable"_s)));
        QCOMPARE(fans.call(u"SetFan"_s, 0, st).type(), QDBusMessage::ReplyMessage);
        QTRY_COMPARE_WITH_TIMEOUT(read(hw + u"/pwm1_enable"_s), QByteArray("1"), 8000);
        QCOMPARE(read(hw + u"/pwm1"_s), QByteArray("153"));
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
        QCOMPARE(read(hw + u"/pwm1_enable"_s), QByteArray("2"));   // handed back when it quit
        QVERIFY(QDir(hw).removeRecursively());
    }

    // A driver that only does automatic and max fan (msi-ec's cooler boost): a speed is "unsupported", not "not now"
    void maxFanOnlyRefusesSpeeds()
    {
        QTemporaryDir d, cfg;
        const QString boost = m_world.sysRoot() + u"/sys/devices/platform/msi-ec/cooler_boost"_s;
        FakeWorld::writeAt(boost, "off\n");
        FakeWorld::writeAt(d.path() + u"/Test/full.plugin.json"_s, R"({"solwind": 1, "id": "Test/full", "kind": "fan", "version": "1",
            "fan": {"trust": "untested", "platform": "msi-ec", "zeroIsAutomatic": true,
                    "fans": [{"name": "All fans", "pwm": "cooler_boost"}]}})");
        FakeWorld::writeAt(d.path() + u"/Test/full.testing"_s, "");
        QProcessEnvironment env;
        env.insert(u"SOLWIND_PLUGIN_PATH"_s, d.path());
        env.insert(u"XDG_CONFIG_HOME"_s, cfg.path());
        auto p = start(env);
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(getProperty(u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Restored"_s).toBool(), 8000);
        QDBusInterface fans(service, u"/solwind/Fans"_s, u"solwind.Fans"_s);
        for (const auto &[method, args] : QList<std::pair<QString, QVariantList>>{
                 { u"ChangeAllFans"_s, { QVariantMap{ { u"mode"_s, 1 } } } }, { u"ApplyProfile"_s, { u"quiet"_s, false } } }) {
            const QDBusMessage r = fans.callWithArgumentList(QDBus::Block, method, args);
            QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
            QCOMPARE(codeOf(r), u"unsupported"_s);
        }
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
        QVERIFY(QDir(QFileInfo(boost).path()).removeRecursively());
    }

    // Daemon.LastRefusal is about the asking connection's own calls; the error stays as it was (the text, nothing else)
    void lastRefusalIsTheCallersOwn()
    {
        QTemporaryDir none, cfg;
        QProcessEnvironment env;
        env.insert(u"SOLWIND_PLUGIN_PATH"_s, none.path());
        env.insert(u"XDG_CONFIG_HOME"_s, cfg.path());
        auto p = start(env);
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
        {
            QDBusConnection other = QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"refused-client"_s);
            QCOMPARE(lastRefusal(), QVariantMap());                       // never refused
            QDBusInterface fans(service, u"/solwind/Fans"_s, u"solwind.Fans"_s);
            const QDBusMessage mine = fans.call(u"SetBoost"_s, qlonglong(5));
            QCOMPARE(mine.errorName(), u"solwind.Error.Failed"_s);
            QCOMPARE(mine.arguments(), QVariantList{ mine.errorMessage() });
            const QVariantMap kept{ { u"code"_s, u"no-plugin"_s }, { u"reason"_s, mine.errorMessage() } };
            QCOMPARE(lastRefusal(), kept);
            QCOMPARE(lastRefusal(other), QVariantMap());
            const QDBusMessage theirs = QDBusInterface(service, u"/solwind/Keyboard"_s, u"solwind.Keyboard"_s, other)
                                            .call(u"SetSource"_s, u"theme"_s);
            QCOMPARE(codeOf(theirs, other), u"no-colors"_s);
            QCOMPARE(lastRefusal(), kept);
            // Neither a wrong argument nor a call that is taken changes it
            QCOMPARE(fans.call(u"SetSafety"_s, 20).errorName(), u"solwind.Error.Usage"_s);
            QCOMPARE(fans.call(u"SetBoost"_s, qlonglong(0)).type(), QDBusMessage::ReplyMessage);
            QCOMPARE(lastRefusal(), kept);
        }
        QDBusConnection::disconnectFromBus(u"refused-client"_s);
        QVERIFY(signalProcess(*p, SIGTERM));
        expectCleanExit(*p);
    }

    // What is kept about a client goes with its connection, whether it also watched something or not
    void refusalsAreDroppedWithTheConnection()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        ClientHints hints(bus);
        Refuser refuser;
        refuser.hints = &hints;
        QVERIFY(bus.registerObject(u"/refuser"_s, &refuser, QDBusConnection::ExportScriptableSlots));
        for (const bool watched : { false, true }) {
            QString name;
            {
                QDBusConnection client = QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"gone-client"_s);
                name = client.baseService();
                if (watched) hints.watch(name, u"fans"_s);
                client.asyncCall(QDBusMessage::createMethodCall(bus.baseService(), u"/refuser"_s, u"test.Refuser"_s, u"No"_s));
                QTRY_VERIFY(!hints.lastRefusal(name).isEmpty());
                if (watched) hints.unwatch(name, u"fans"_s);                // (still followed, for the refusal)
            }
            QDBusConnection::disconnectFromBus(u"gone-client"_s);
            QTRY_COMPARE(hints.lastRefusal(name), QVariantMap());
        }
        bus.unregisterObject(u"/refuser"_s);
    }

    // systemd's watchdog (WatchdogSec=): "WATCHDOG=1" to $NOTIFY_SOCKET while the main thread runs; not for a
    // WATCHDOG_PID of another process
    void watchdogPings()
    {
        const QByteArray sock = QFile::encodeName(m_home.path() + u"/notify"_s);
        const int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        QVERIFY(fd >= 0);
        sockaddr_un a = {};
        a.sun_family = AF_UNIX;
        std::memcpy(a.sun_path, sock.constData(), size_t(sock.size()));
        QCOMPARE(::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a), 0);
        auto received = [&] {
            QByteArray all;
            char buf[256];
            ssize_t n;
            while ((n = ::recv(fd, buf, sizeof buf, 0)) > 0) all += QByteArray(buf, n) + '|';
            return all;
        };
        QProcessEnvironment env;
        env.insert(u"NOTIFY_SOCKET"_s, QFile::decodeName(sock));
        env.insert(u"WATCHDOG_USEC"_s, u"600000"_s);           // a ping every 200 ms
        auto p = start(env);
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
        QByteArray got;
        QTRY_VERIFY_WITH_TIMEOUT((got += received()).count("WATCHDOG=1|") >= 3, 3000);
        QCOMPARE(got.replace("WATCHDOG=1|", ""), QByteArray());
        QDBusInterface(service, path, service).call(u"Quit"_s);
        expectCleanExit(*p);

        env.insert(u"WATCHDOG_PID"_s, u"1"_s);
        p = start(env);
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
        QTest::qWait(700);
        QCOMPARE(received(), QByteArray());
        QDBusInterface(service, path, service).call(u"Quit"_s);
        expectCleanExit(*p);
        ::close(fd);
    }

    // No place to record the fans' hand-back: a crash would leave them at a manual speed, so it doesn't start
    void noHandBackNoControl()
    {
        QProcessEnvironment env;
        env.insert(u"XDG_RUNTIME_DIR"_s, QString());
        auto p = start(env);
        QVERIFY(p->waitForFinished(8000));
        QCOMPARE(p->exitCode(), 1);
        QVERIFY(QString::fromUtf8(p->readAllStandardError()).contains(u"couldn't be recorded (XDG_RUNTIME_DIR isn't set); not starting"_s));
        QVERIFY(!nameOwned());
    }

    void noSessionBus()
    {
        QProcessEnvironment env;
        env.insert(u"DBUS_SESSION_BUS_ADDRESS"_s, u"unix:path="_s + m_home.path() + u"/no-bus"_s);
        auto p = start(env);
        QVERIFY(p->waitForFinished(5000));
        QCOMPARE(p->exitCode(), 1);
        QVERIFY(QString::fromUtf8(p->readAllStandardError()).contains(u"no D-Bus session bus"_s));
    }
};

QTEST_GUILESS_MAIN(TstDaemon)
#include "tst_daemon.moc"
