// solwindd in control mode, end to end: the process on a private D-Bus session (dbus-run-session), the fake nbfc,
// a fake notification server in this test process. Restoring saved settings, the D-Bus control methods and their
// errors, max fan, quitting (D-Bus, SIGTERM) with the fans handed back, notifications.
// Nothing real is touched.
#include "LastRefusal.h"
#include "TestEnv.h"
#include "dbus/DBusUtil.h"
#include "dbus/DaemonApi.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMetaType>
#include <QDBusReply>
#include <QProcess>

#include <cmath>
#include <csignal>
#include <memory>
#include <sys/stat.h>

using namespace Qt::StringLiterals;

namespace {
const QString service = QString::fromLatin1(DaemonApi::serviceName);
bool nameOwned() { return QDBusConnection::sessionBus().interface()->isServiceRegistered(service); }
} // namespace

// org.freedesktop.Notifications, as far as the daemon uses it
class FakeNotifications : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")
public:
    struct Sent { QString app, summary, body, icon; int urgency; };
    QList<Sent> sent;
public slots:
    uint Notify(const QString &app, uint, const QString &, const QString &summary, const QString &body, const QStringList &,
                const QVariantMap &hints, int)
    {
        sent.append({ app, summary, body, hints.value(u"image-path"_s).toString(), hints.value(u"urgency"_s).toInt() });
        return uint(sent.size());
    }
};

class TstControlD : public QObject
{
    Q_OBJECT

    std::unique_ptr<FakeWorld> w;
    bool fakeUdev = true;       // (off: the real rules' folders, only read; giving the permission is refused then)
    FakeNotifications notes;
    QString runtime;

    QByteArray fanState() const
    {
        QFile f(w->cct() + u"/state.json"_s);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    QJsonArray stateFans() const { return QJsonDocument::fromJson(fanState()).object().value(u"fans"_s).toArray(); }
    bool fanIs(int i, bool autoControl, double target = -1) const
    {
        const QJsonObject f = stateFans().at(i).toObject();
        return f.value(u"auto"_s).toBool() == autoControl && (target < 0 || f.value(u"target"_s).toDouble() == target);
    }
    void settings(const QByteArray &json) const { FakeWorld::writeAt(w->settingsHome() + u"/solwind/settings.json"_s, json); }

    std::unique_ptr<QProcess> start(const QStringList &args = {})
    {
        QProcessEnvironment env = w->env();
        env.insert(u"XDG_RUNTIME_DIR"_s, runtime);
        env.insert(u"LANG"_s, u"en_US.UTF-8"_s);
        if (fakeUdev) env.insert(u"SOLWIND_UDEV_ROOT"_s, w->cct() + u"/udev"_s);
        auto p = std::make_unique<QProcess>();
        p->setProcessEnvironment(env);
        p->setProcessChannelMode(QProcess::ForwardedErrorChannel);
        p->start(QStringLiteral(SOLWINDD_PATH), args);
        return p;
    }
    void startAndWait(std::unique_ptr<QProcess> &p, const QStringList &args = {})
    {
        p = start(args);
        QVERIFY(p->waitForStarted(3000));
        QTRY_VERIFY_WITH_TIMEOUT(nameOwned(), 5000);
    }
    QDBusMessage call(const QString &method, const QVariantList &args = {})
    {
        QDBusMessage m = QDBusMessage::createMethodCall(service, u"/solwind/Fans"_s, u"solwind.Fans"_s, method);
        m.setArguments(args);
        return QDBusConnection::sessionBus().call(m, QDBus::Block, 10000);
    }
    QVariant prop(const QString &name)
    {
        QDBusMessage m = QDBusMessage::createMethodCall(service, u"/solwind/Fans"_s, u"org.freedesktop.DBus.Properties"_s, u"Get"_s);
        m << u"solwind.Fans"_s << name;
        const QDBusMessage r = QDBusConnection::sessionBus().call(m);
        return r.arguments().value(0).value<QDBusVariant>().variant();
    }
    QVariant dprop(const QString &name)
    {
        QDBusMessage m = QDBusMessage::createMethodCall(service, u"/solwind"_s, u"org.freedesktop.DBus.Properties"_s, u"Get"_s);
        m << service << name;
        return QDBusConnection::sessionBus().call(m).arguments().value(0).value<QDBusVariant>().variant();
    }
    QDBusMessage dcall(const QString &method, const QVariantList &args = {})
    {
        QDBusMessage m = QDBusMessage::createMethodCall(service, u"/solwind"_s, service, method);
        m.setArguments(args);
        return QDBusConnection::sessionBus().call(m, QDBus::Block, 10000);
    }
    QDBusMessage kcall(const QString &method, const QVariantList &args = {})
    {
        QDBusMessage m = QDBusMessage::createMethodCall(service, u"/solwind/Keyboard"_s, u"solwind.Keyboard"_s, method);
        m.setArguments(args);
        return QDBusConnection::sessionBus().call(m, QDBus::Block, 10000);
    }
    QVariant kprop(const QString &name)
    {
        QDBusMessage m = QDBusMessage::createMethodCall(service, u"/solwind/Keyboard"_s, u"org.freedesktop.DBus.Properties"_s, u"Get"_s);
        m << u"solwind.Keyboard"_s << name;
        return QDBusConnection::sessionBus().call(m).arguments().value(0).value<QDBusVariant>().variant();
    }
    QVariantMap kblocked() { return qdbus_cast<QVariantMap>(kprop(u"WriteBlocked"_s).value<QDBusArgument>()); }
    // A fake RGB keyboard light of the hp-wmi driver (writable, or not)
    QString kbdLight(bool writable = true)
    {
        const QString d = w->sysRoot() + u"/sys/class/leds/hp::kbd_backlight"_s;
        const QList<std::pair<const char *, const char *>> files{ { "brightness", "200" }, { "max_brightness", "255" },
            { "multi_index", "red green blue" }, { "multi_intensity", "10 20 30" }, { "multi_max_intensity", "255 255 255" } };
        for (const auto &[f, v] : files) {
            FakeWorld::writeAt(d + u'/' + QString::fromLatin1(f), QByteArray(v) + '\n');
            const bool rw = writable && (QByteArray(f) == "brightness" || QByteArray(f) == "multi_intensity");
            QFile(d + u'/' + QString::fromLatin1(f)).setPermissions(rw ? QFile::ReadOwner | QFile::WriteOwner : QFile::ReadOwner);
        }
        QDir().mkpath(w->sysRoot() + u"/sys/bus/platform/drivers/hp-wmi"_s);
        QDir().mkpath(d + u"/device"_s);
        QFile::link(w->sysRoot() + u"/sys/bus/platform/drivers/hp-wmi"_s, d + u"/device/driver"_s);
        return d;
    }
    // HP's four zone lights (hp-wmi 0.0.4's names), in the order detection finds them
    QStringList zoneLights(bool writable = true)
    {
        QStringList out;
        for (const char *zone : { "center", "left", "right", "wasd" }) {
            const QString d = w->sysRoot() + u"/sys/class/leds/hp::kbd_zoned_backlight-"_s + QString::fromLatin1(zone);
            const QList<std::pair<const char *, const char *>> files{ { "brightness", "200" }, { "max_brightness", "255" },
                { "multi_index", "red green blue" }, { "multi_intensity", "10 20 30" }, { "multi_max_intensity", "255 255 255" } };
            for (const auto &[f, v] : files) {
                FakeWorld::writeAt(d + u'/' + QString::fromLatin1(f), QByteArray(v) + '\n');
                const bool rw = writable && (QByteArray(f) == "brightness" || QByteArray(f) == "multi_intensity");
                QFile(d + u'/' + QString::fromLatin1(f)).setPermissions(rw ? QFile::ReadOwner | QFile::WriteOwner : QFile::ReadOwner);
            }
            QDir().mkpath(w->sysRoot() + u"/sys/bus/platform/drivers/hp-wmi"_s);
            QDir().mkpath(d + u"/device"_s);
            QFile::link(w->sysRoot() + u"/sys/bus/platform/drivers/hp-wmi"_s, d + u"/device/driver"_s);
            out << d;
        }
        return out;
    }
    static QString content(const QString &path)
    {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).trimmed() : QString();
    }
    void expectExit(QProcess &p, int code)
    {
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitStatus(), QProcess::NormalExit);
        QCOMPARE(p.exitCode(), code);
        QTRY_VERIFY_WITH_TIMEOUT(!nameOwned(), 3000);
    }
    QVariantMap st(int mode, double fixed = 0.5)
    {
        return { { u"mode"_s, mode }, { u"fixed"_s, fixed } };
    }

private slots:
    void initTestCase()
    {
        const QString addr = qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS");
        const QString loginBus = qEnvironmentVariable("XDG_RUNTIME_DIR") + u"/bus"_s;
        if (qEnvironmentVariable("SOLWIND_TEST_PRIVATE_BUS") != u"1"_s || addr.isEmpty() || addr.contains(loginBus))
            QSKIP("run through ctest (dbus-run-session): these tests must not touch the user's session bus");
        DBusUtil::registerTypes();
        QDBusConnection bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject(u"/org/freedesktop/Notifications"_s, &notes, QDBusConnection::ExportAllSlots));
        QVERIFY(bus.registerService(u"org.freedesktop.Notifications"_s));
    }
    void init()
    {
        fakeUdev = true;
        w = std::make_unique<FakeWorld>();
        w->state(true, false, u"TestA"_s, 50, { { u"CPU Fan"_s }, { u"GPU Fan"_s } });
        runtime = w->cct() + u"/run"_s;
        QDir().mkpath(runtime + u"/quickshell/by-pid"_s);
        QDir().mkpath(runtime + u"/quickshell/by-id"_s);
        FakeWorld::writeAt(runtime + u"/quickshell/by-pid/12345"_s, "");   // left over from an instance that crashed
        ::chmod(QFile::encodeName(runtime).constData(), 0700);
        notes.sent.clear();
        QVERIFY(!nameOwned());
    }

    void restoresAndQuitsHandingBack()
    {
        settings("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 40), 8000);    // the saved fixed 40% on fan 0
        QVERIFY(fanIs(1, true));                                // fan 1 has nothing saved: left alone
        QTRY_COMPARE_WITH_TIMEOUT(prop(u"Restored"_s).toBool(), true, 3000);
        QCOMPARE(prop(u"Controlling"_s).toBool(), true);
        QDBusInterface api(service, u"/solwind"_s, service);
        QCOMPARE(QDBusReply<QVariantMap>(api.call(u"Status"_s)).value().value(u"mode"_s).toString(), u"control"_s);
        QCOMPARE(QDBusReply<QVariantMap>(api.call(u"Status"_s)).value().value(u"nbfcPollMs"_s).toInt(), 2000);   // fast while driving
        api.call(u"Quit"_s);
        expectExit(*p, 0);
        QVERIFY2(fanIs(0, true) && fanIs(1, true), fanState().constData());   // handed back before it went
        QVERIFY(w->calls().contains("nbfc set -a ok"));
    }
    void sigtermHandsBack()
    {
        settings("{\"configs\":{\"TestA\":{\"global\":{\"on\":true,\"st\":{\"mode\":1,\"fixed\":0.6}}}}}");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 60) && fanIs(1, false, 60), 8000);
        QVERIFY(signalProcess(*p, SIGTERM));
        expectExit(*p, 0);
        QVERIFY(fanIs(0, true) && fanIs(1, true));
    }
    // A crash: the fans stay where solwindd left them until the systemd unit runs `solwindd --hand-back`, which runs
    // what the fan plugin recorded at start (NBFC: nbfc set -a). Not after exit 3, not from a file others could change;
    // without a fan plugin nothing is recorded and nothing is run.
    void handBackAfterACrash()
    {
        const QString file = runtime + u"/solwind/fan-hand-back"_s;
        auto handBack = [&](const QString &exitStatus = QString()) {
            QProcessEnvironment env = w->env();
            env.insert(u"XDG_RUNTIME_DIR"_s, runtime);
            if (!exitStatus.isEmpty()) env.insert(u"EXIT_STATUS"_s, exitStatus);
            QProcess h;
            h.setProcessEnvironment(env);
            h.start(QStringLiteral(SOLWINDD_PATH), { u"--hand-back"_s });
            return h.waitForFinished(20000) && h.exitStatus() == QProcess::NormalExit ? h.exitCode() : -1;
        };
        settings("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 40), 8000);
        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("nbfc\nset\n-a\n"));
        f.close();
        QCOMPARE(int(QFileInfo(file).permissions() & (QFile::WriteGroup | QFile::WriteOther | QFile::ReadOther)), 0);
        QVERIFY(signalProcess(*p, SIGKILL));                    // a crash: nothing handed back by it
        QVERIFY(p->waitForFinished(5000));
        QTRY_VERIFY_WITH_TIMEOUT(!nameOwned(), 3000);
        QVERIFY(fanIs(0, false, 40));
        QCOMPARE(handBack(u"3"_s), 0);                           // exit 3: it didn't start, nothing is run
        QVERIFY(fanIs(0, false, 40));
        QVERIFY(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadOther | QFile::WriteOther));
        QCOMPARE(handBack(), 1);                                 // others could have changed it
        QVERIFY(fanIs(0, false, 40));
        QVERIFY(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner));
        QCOMPARE(handBack(), 0);
        QVERIFY2(fanIs(0, true) && fanIs(1, true), fanState().constData());

        // Without a fan plugin: the file goes, nothing is run
        QTemporaryDir none;
        w->pluginPath = none.path();
        startAndWait(p);
        QVERIFY(!QFile::exists(file));
        QVERIFY(signalProcess(*p, SIGKILL));
        QVERIFY(p->waitForFinished(5000));
        QTRY_VERIFY_WITH_TIMEOUT(!nameOwned(), 3000);
        const qsizetype calls = w->calls().count("nbfc set");
        QCOMPARE(handBack(), 0);
        QCOMPARE(w->calls().count("nbfc set"), calls);
    }
    void controlMethods()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"Restored"_s).toBool(), 8000);
        // SetFan: checked like the editor
        QDBusMessage r = call(u"SetFan"_s, { 0, st(1, 0.45) });
        QCOMPARE(r.type(), QDBusMessage::ReplyMessage);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 45), 6000);
        const QVariantMap badCurve{ { u"mode"_s, 2 }, { u"curve"_s, QVariant::fromValue(VariantMapList{ { { u"t"_s, 50 }, { u"s"_s, 10 } },
                                                                                                   { { u"t"_s, 50 }, { u"s"_s, 20 } } }) } };
        r = call(u"SetFan"_s, { 0, badCurve });
        QCOMPARE(r.errorName(), u"solwind.Error.Usage"_s);
        QCOMPARE(r.errorMessage(), u"curve points rise in temperature, at least 1 °C apart"_s);
        const QVariantMap goodCurve{ { u"mode"_s, 2 }, { u"src"_s, u"max"_s }, { u"hyst"_s, 2 },
                                     { u"curve"_s, QVariant::fromValue(VariantMapList{ { { u"t"_s, 40 }, { u"s"_s, 20 } },
                                                                                      { { u"t"_s, 60 }, { u"s"_s, 60 } } }) } };
        r = call(u"SetFan"_s, { 1, goodCurve });
        QCOMPARE(r.type(), QDBusMessage::ReplyMessage);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(1, false, 40), 6000);    // 50 °C on the curve: 40%
        const auto fs = prop(u"FanSettings"_s).value<QDBusArgument>();
        QCOMPARE(fs.currentSignature(), u"aa{sv}"_s);
        QCOMPARE(call(u"SetFan"_s, { 5, st(0) }).errorName(), u"solwind.Error.Usage"_s);   // no such fan
        QCOMPARE(call(u"SetFan"_s, { 0, QVariantMap{ { u"what"_s, 1 } } }).errorMessage(), u"unknown field: what"_s);
        // Profiles
        r = call(u"ApplyProfile"_s, { u"Quiet"_s, false });
        QCOMPARE(r.arguments().value(0).toString(), u"Applied: Quiet"_s);
        QCOMPARE(prop(u"ActiveProfile"_s).toString(), u"quiet"_s);
        QCOMPARE(prop(u"GlobalOn"_s).toBool(), true);
        r = call(u"ApplyProfile"_s, { u"nope"_s, false });
        QCOMPARE(r.errorName(), u"solwind.Error.Usage"_s);
        QVERIFY(r.errorMessage().startsWith(u"Profile not found: nope\n"_s));
        QCOMPARE(call(u"SaveProfile"_s, { u"Mine"_s }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(prop(u"ActiveProfile"_s).toString(), u"Mine"_s);
        QCOMPARE(call(u"SaveProfile"_s, { u"Balanced"_s }).errorName(), u"solwind.Error.Usage"_s);
        QCOMPARE(call(u"RemoveProfile"_s, { u"Mine"_s }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(prop(u"ActiveProfile"_s).toString(), QString());      // it was the active one (as Settings.qml)
        QCOMPARE(call(u"ApplyProfile"_s, { u"quiet"_s, false }).type(), QDBusMessage::ReplyMessage);
        // Max fan, the safety limit
        QCOMPARE(call(u"SetBoost"_s, { qlonglong(-1) }).type(), QDBusMessage::ReplyMessage);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 100) && fanIs(1, false, 100), 6000);
        QCOMPARE(prop(u"BoostUntil"_s).toLongLong(), -1);
        QCOMPARE(call(u"SetBoost"_s, { qlonglong(0) }).type(), QDBusMessage::ReplyMessage);
        QTRY_VERIFY_WITH_TIMEOUT(!fanIs(0, false, 100), 6000);
        QCOMPARE(call(u"SetSafety"_s, { 69 }).errorName(), u"solwind.Error.Usage"_s);
        QCOMPARE(call(u"SetSafety"_s, { 96 }).errorName(), u"solwind.Error.Usage"_s);
        QCOMPARE(call(u"SetSafety"_s, { 95 }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(call(u"SetSafety"_s, { 80 }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(prop(u"Safety"_s).toDouble(), 80.0);
        // Refused while NBFC is read-only
        w->state(true, true, u"TestA"_s, 50, { { u"CPU Fan"_s }, { u"GPU Fan"_s } });
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"ReadOnly"_s).toBool(), 6000);
        r = call(u"SetFan"_s, { 0, st(1, 0.3) });
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(r.errorMessage(), u"NBFC is in read-only mode, fan speeds can't be written"_s);
        QCOMPARE(codeOf(r), u"service-read-only"_s);
        r = call(u"SetBoost"_s, { qlonglong(5) });
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(codeOf(r), u"service-read-only"_s);
        // Saved
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
        QFile f(w->settingsHome() + u"/solwind/settings.json"_s);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject d = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(d.value(u"safety"_s).toDouble(), 80.0);
        QCOMPARE(d.value(u"configs"_s).toObject().value(u"TestA"_s).toObject().value(u"active"_s).toString(), u"quiet"_s);
    }
    // What a client needs for a fan card (API 3): Fans says in one place what each fan runs by and does, and ChangeFan /
    // ChangeAllFans take only what changes
    void changingOneThing()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"Restored"_s).toBool(), 8000);
        auto fan = [&](int i) { return qdbus_cast<VariantMapList>(prop(u"Fans"_s).value<QDBusArgument>()).value(i); };
        auto setting = [&](int i) { return qdbus_cast<QVariantMap>(fan(i).value(u"setting"_s).value<QDBusArgument>()); };
        auto points = [&](const QVariantMap &st) { return qdbus_cast<VariantMapList>(st.value(u"curve"_s).value<QDBusArgument>()).size(); };
        QCOMPARE(fan(0).value(u"state"_s).toString(), u"auto"_s);
        QCOMPARE(setting(0).value(u"mode"_s).toInt(), 0);
        QCOMPARE(fan(0).value(u"min"_s).toInt(), 0);               // (NBFC's plugin gives none)
        QCOMPARE(call(u"ApplyProfile"_s, { u"quiet"_s, false }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(fan(0).value(u"state"_s).toString(), u"curve"_s);   // (its own setting is still Auto)
        QCOMPARE(setting(0).value(u"mode"_s).toInt(), 2);
        QCOMPARE(fan(0).value(u"followsTemp"_s).toDouble(), 50.0);
        // A slider on fan 1: this fan alone, the other keeps the profile's curve
        QDBusMessage r = call(u"ChangeFan"_s, { u"#0"_s, QVariantMap{ { u"mode"_s, 1 }, { u"fixed"_s, 0.55 } } });
        QVERIFY2(r.type() == QDBusMessage::ReplyMessage, qPrintable(r.errorMessage()));
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 55), 6000);
        QCOMPARE(prop(u"GlobalOn"_s).toBool(), false);
        QCOMPARE(fan(0).value(u"state"_s).toString(), u"fixed"_s);
        QCOMPARE(fan(1).value(u"state"_s).toString(), u"curve"_s);
        QCOMPARE(setting(0).value(u"hyst"_s).toInt(), 4);          // Quiet's: what wasn't given stays
        QCOMPARE(points(setting(0)), 5);
        QCOMPARE(call(u"ChangeFan"_s, { u"#0"_s, QVariantMap{ { u"fixed"_s, 0.65 } } }).type(), QDBusMessage::ReplyMessage);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 65), 6000);
        QCOMPARE(setting(0).value(u"mode"_s).toInt(), 1);
        // Every fan at once
        QCOMPARE(call(u"ChangeAllFans"_s, { QVariantMap{ { u"mode"_s, 1 }, { u"fixed"_s, 0.7 } } }).type(), QDBusMessage::ReplyMessage);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 70) && fanIs(1, false, 70), 6000);
        QCOMPARE(prop(u"GlobalOn"_s).toBool(), true);
        QCOMPARE(call(u"SetBoost"_s, { qlonglong(-1) }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(fan(1).value(u"state"_s).toString(), u"boost"_s);
        QCOMPARE(call(u"SetBoost"_s, { qlonglong(0) }).type(), QDBusMessage::ReplyMessage);
        // Refused as SetFan refuses, and changing nothing
        const auto refused = [&](const QString &id, const QVariantMap &m, const QString &why) {
            const QDBusMessage e = call(u"ChangeFan"_s, { id, m });
            QCOMPARE(e.errorName(), u"solwind.Error.Usage"_s);
            QCOMPARE(e.errorMessage(), why);
            QCOMPARE(e.arguments().size(), 1);                  // (the name says it all: no code)
        };
        refused(u"#7"_s, { { u"mode"_s, 0 } }, u"no fan #7"_s);
        refused(u"#0"_s, { { u"fixed"_s, 1.5 } }, u"fixed must be a number from 0 to 1"_s);
        refused(u"#0"_s, { { u"speed"_s, 40 } }, u"unknown field: speed"_s);
        refused(u"#0"_s, {}, u"nothing to change was given"_s);
        QCOMPARE(prop(u"GlobalOn"_s).toBool(), true);
        w->state(true, true, u"TestA"_s, 50, { { u"CPU Fan"_s }, { u"GPU Fan"_s } });
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"ReadOnly"_s).toBool(), 6000);
        QCOMPARE(call(u"ChangeFan"_s, { u"#0"_s, QVariantMap{ { u"mode"_s, 0 } } }).errorName(), u"solwind.Error.Failed"_s);
        r = call(u"ChangeAllFans"_s, { QVariantMap{ { u"mode"_s, 0 } } });
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(codeOf(r), u"service-read-only"_s);
        QTRY_COMPARE(fan(0).value(u"state"_s).toString(), u"auto"_s);   // (Solwind doesn't drive it now)
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    // What the UI (phase 5) uses besides the terminal's methods: the settings it shows, the status texts, the
    // profile names it can't take
    void clientSurface()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"Restored"_s).toBool(), 8000);
        QCOMPARE(dprop(u"Language"_s).toString(), u"en"_s);         // (LANG=en_US.UTF-8, nothing saved)
        QCOMPARE(dprop(u"SavedLanguage"_s).toString(), QString());
        QCOMPARE(dprop(u"Mode"_s).toString(), u"control"_s);
        QVERIFY(dprop(u"NotifyEnabled"_s).toBool() && dprop(u"NotifyProfile"_s).toBool() && dprop(u"TrayEnabled"_s).toBool());
        QCOMPARE(dcall(u"SetUi"_s, { u"window"_s, false }).errorName(), u"solwind.Error.Usage"_s);
        QCOMPARE(dcall(u"SetUi"_s, { u"tray"_s, false }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(dcall(u"SetNotify"_s, { u"profile"_s, false }).type(), QDBusMessage::ReplyMessage);
        QVERIFY(!dprop(u"TrayEnabled"_s).toBool() && !dprop(u"NotifyProfile"_s).toBool() && dprop(u"NotifyEnabled"_s).toBool());

        const QStringList lines = call(u"StatusText"_s).arguments().value(0).toString().split(u'\n');
        QCOMPARE(lines.size(), 7);
        QCOMPARE(lines.mid(0, 3), (QStringList{ u"NBFC service: running"_s, u"Config: TestA"_s, u"Profile: custom settings"_s }));
        QVERIFY2(lines[3].startsWith(u"CPU: 50.0°C   GPU: "_s), qPrintable(lines[3]));
        QCOMPARE(lines.mid(4), (QStringList{ u"Global: off"_s, u"Fan 1 (CPU Fan): Auto · driver auto · current 30% · target 30%"_s,
                                             u"Fan 2 (GPU Fan): Auto · driver auto · current 30% · target 30%"_s }));
        QCOMPARE(call(u"CurrentProfile"_s).arguments().value(0).toString(), u"custom settings"_s);
        QCOMPARE(call(u"BoostStatus"_s).arguments().value(0).toString(), u"Max fan off"_s);
        QCOMPARE(call(u"SetBoost"_s, { qlonglong(15) }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(call(u"BoostStatus"_s).arguments().value(0).toString(), u"Max fan on (15 min)"_s);
        QCOMPARE(call(u"SetBoost"_s, { qlonglong(-1) }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(call(u"BoostStatus"_s).arguments().value(0).toString(), u"Max fan on (until turned off)"_s);
        QCOMPARE(call(u"SetBoost"_s, { qlonglong(0) }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(call(u"ProfileList"_s).arguments().value(0).toString(),
                 u"  NBFC Auto  (auto)\n  Quiet  (quiet)\n  Balanced  (balanced)\n  Performance  (performance)"_s);
        const QStringList reserved = prop(u"ReservedNames"_s).toStringList();
        for (const QString &n : { u"auto"_s, u"nbfc auto"_s, u"nbfc otomatik"_s, u"quiet"_s, u"sessiz"_s, u"performans"_s })
            QVERIFY2(reserved.contains(n), qPrintable(n));
        QVERIFY(!reserved.contains(u"Quiet"_s));                     // (lower case only)

        // In Turkish, a speed of 1%: the line is formatted in one pass ("%%5" isn't a placeholder again)
        QCOMPARE(dcall(u"SetLanguage"_s, { u"tr"_s }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(dprop(u"Language"_s).toString(), u"tr"_s);
        QCOMPARE(dprop(u"SavedLanguage"_s).toString(), u"tr"_s);
        QCOMPARE(call(u"SetFan"_s, { 0, st(1, 0.01) }).type(), QDBusMessage::ReplyMessage);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 1), 6000);
        QTRY_VERIFY_WITH_TIMEOUT(call(u"StatusText"_s).arguments().value(0).toString().split(u'\n').value(5)
                                     == u"Fan 1 (CPU Fan): Sabit · sürücü elle · anlık %1 · hedef %1"_s, 6000);
        QCOMPARE(call(u"StatusText"_s).arguments().value(0).toString().split(u'\n').value(0), u"NBFC servisi: çalışıyor"_s);
        // Profile labels follow the language
        const auto labels = [&] {
            QStringList l;
            const QDBusArgument a = prop(u"Profiles"_s).value<QDBusArgument>();
            a.beginArray();
            while (!a.atEnd()) { QVariantMap m; a >> m; l << m.value(u"label"_s).toString(); }
            a.endArray();
            return l;
        };
        QCOMPARE(labels().value(1), u"Sessiz"_s);

        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
        QFile f(w->settingsHome() + u"/solwind/settings.json"_s);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject d = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(d.value(u"ui"_s).toObject(), (QJsonObject{ { u"tray"_s, false }, { u"lang"_s, u"tr"_s } }));
        QCOMPARE(d.value(u"notify"_s).toObject(), (QJsonObject{ { u"profile"_s, false } }));
    }
    void refusesChangesWhileQuitting()
    {
        settings("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 40), 8000);
        w->write(u"slow"_s, "");                               // nbfc set takes 6 s from now on: the hand-back too
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        QDBusMessage r = call(u"SetFan"_s, { 1, st(1, 0.3) });
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(r.errorMessage(), u"Solwind is quitting"_s);
        QCOMPARE(codeOf(r), u"quitting"_s);
        QCOMPARE(codeOf(call(u"SetBoost"_s, { qlonglong(-1) })), u"quitting"_s);
        QCOMPARE(codeOf(call(u"ApplyProfile"_s, { u"quiet"_s, false })), u"quitting"_s);
        r = kcall(u"SetColor"_s, { u"#00ff00"_s });                                 // the keyboard too
        QCOMPARE(r.errorMessage(), u"Solwind is quitting"_s);
        QCOMPARE(codeOf(r), u"quitting"_s);
        expectExit(*p, 0);
        QVERIFY2(fanIs(0, true) && fanIs(1, true), fanState().constData());
    }
    void applyConfigOnlyAListedOne()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"Configs"_s).toStringList().contains(u"TestB"_s), 8000);
        for (const QString &bad : { u"/tmp/some.json"_s, u"-r"_s, u"testb"_s }) {
            const QDBusMessage r = call(u"ApplyConfig"_s, { bad });
            QCOMPARE(r.errorName(), u"solwind.Error.Usage"_s);
            QCOMPARE(r.errorMessage(), u"not a known config: "_s + bad);
        }
        QVERIFY(!w->calls().contains("pkexec"));
        QCOMPARE(call(u"ApplyConfig"_s, { u"TestB"_s }).type(), QDBusMessage::ReplyMessage);
        QTRY_COMPARE_WITH_TIMEOUT(prop(u"ConfigId"_s).toString(), u"TestB"_s, 10000);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    void clientValidation()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"Restored"_s).toBool(), 8000);
        auto pt = [](const QVariant &t, const QVariant &s) { return QVariantMap{ { u"t"_s, t }, { u"s"_s, s } }; };
        auto curve = [](const VariantMapList &l) { return QVariantMap{ { u"mode"_s, 2 }, { u"curve"_s, QVariant::fromValue(l) } }; };
        VariantMapList thirteen;
        for (int i = 0; i < 13; ++i) thirteen << pt(30 + 5 * i, 50);
        QVariantMap extra = pt(60, 50);
        extra.insert(u"x"_s, 1);
        const QString mode = u"mode must be 0 (auto), 1 (fixed) or 2 (curve)"_s, fixed = u"fixed must be a number from 0 to 1"_s;
        const QString src = u"src must be cpu, gpu or max"_s, hyst = u"hyst must be a whole °C from 0 to 10"_s;
        const QList<std::pair<QVariantMap, QString>> cases{
            { { { u"mode"_s, 3 } }, mode }, { { { u"mode"_s, 1.5 } }, mode }, { { { u"mode"_s, u"1"_s } }, mode },
            { { { u"mode"_s, true } }, mode },
            { { { u"mode"_s, 1 }, { u"fixed"_s, 1.5 } }, fixed }, { { { u"mode"_s, 1 }, { u"fixed"_s, std::nan("") } }, fixed },
            { { { u"mode"_s, 1 }, { u"fixed"_s, u"0.5"_s } }, fixed },
            { curve({ pt(50, 10) }), u"a curve has 2 to 12 points"_s }, { curve(thirteen), u"a curve has 2 to 12 points"_s },
            { { { u"mode"_s, 2 }, { u"curve"_s, u"x"_s } }, u"curve must be a list of {t, s}"_s },
            { curve({ pt(29, 10), pt(50, 20) }), u"a curve point's t is a whole °C from 30 to 100"_s },
            { curve({ pt(40.5, 10), pt(50, 20) }), u"a curve point's t is a whole °C from 30 to 100"_s },
            { curve({ pt(40, 10), pt(50, 101) }), u"a curve point's s is a whole % from 0 to 100"_s },
            { curve({ pt(40, 10), extra }), u"a curve point is {t, s}"_s },
            { { { u"smooth"_s, 1 } }, u"smooth must be true or false"_s },
            { { { u"src"_s, u"both"_s } }, src }, { { { u"src"_s, 5 } }, src },
            { { { u"hyst"_s, 11 } }, hyst }, { { { u"hyst"_s, -1 } }, hyst }, { { { u"hyst"_s, 2.5 } }, hyst },
        };
        for (const auto &[stMap, why] : cases) {
            const QDBusMessage r = call(u"SetFan"_s, { 0, stMap });
            QCOMPARE(r.errorName(), u"solwind.Error.Usage"_s);
            QCOMPARE(r.errorMessage(), why);
        }
        QVERIFY(!w->calls().contains("nbfc set"));              // none of them reached the fans
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    // ---------- the keyboard over D-Bus (KeyboardApi: the terminal commands' checks and texts) ----------
    void keyboardOverDBus()
    {
        const QString d = kbdLight();
        settings("{\"kbd\": {\"effect\": \"static\", \"color\": \"#ff0000\", \"speed\": 1}}");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        QCOMPARE(kprop(u"Backend"_s).toString(), u"led-rgb"_s);
        QTRY_COMPARE(content(d + u"/multi_intensity"_s), u"255 0 0"_s);     // the saved colour, at start
        QDBusMessage r = kcall(u"SetColor"_s, { u"zz"_s });
        QCOMPARE(r.errorName(), u"solwind.Error.Usage"_s);
        QCOMPARE(r.errorMessage(), u"The color must look like #rrggbb (e.g. #ff0000)"_s);
        r = kcall(u"SetColor"_s, { u"00ff00"_s });
        QCOMPARE(r.arguments().value(0).toString(), u"Color: #00FF00"_s);
        QTRY_COMPARE(content(d + u"/multi_intensity"_s), u"0 255 0"_s);
        r = kcall(u"SetBrightness"_s, { 50 });
        QCOMPARE(r.arguments().value(0).toString(), u"Brightness: 50%"_s);
        QTRY_COMPARE(content(d + u"/brightness"_s), u"128"_s);
        QCOMPARE(kprop(u"BrightnessPercent"_s).toInt(), 50);     // (what SetBrightness takes; Brightness is in the light's steps)
        QCOMPARE(kcall(u"SetEffect"_s, { u"x"_s }).errorMessage(), u"Effect: static | breathing | cycle"_s);
        QCOMPARE(kcall(u"SetSource"_s, { u"single"_s }).arguments().value(0).toString(), u"Color source: single"_s);
        // The theme's colours are given by whoever has them; before that there would be colours nobody chose
        QCOMPARE(kprop(u"ThemeColors"_s).toStringList(), QStringList());
        r = kcall(u"SetSource"_s, { u"theme"_s });
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QVERIFY2(r.errorMessage().contains(u"solwind kbd theme"_s), qPrintable(r.errorMessage()));
        QCOMPARE(codeOf(r), u"no-colors"_s);
        QCOMPARE(kprop(u"Source"_s).toString(), u"single"_s);
        for (const QStringList &bad : { QStringList(), QStringList{ u"red"_s }, QStringList{ u"#ff0000"_s, u"#ff00"_s } })
            QCOMPARE(kcall(u"SetThemeColors"_s, { bad }).errorName(), u"solwind.Error.Usage"_s);
        r = kcall(u"SetThemeColors"_s, { QStringList{ u"#ff0000"_s, u"00ff00"_s, u"#0000ff"_s, u"#ff1000"_s } });   // (with or without #)
        QCOMPARE(r.arguments().value(0).toString(), u"Theme colors: #FF0000 #00FF00 #0000FF"_s);
        QCOMPARE(kprop(u"ThemeColors"_s).toStringList(), (QStringList{ u"#FF0000"_s, u"#00FF00"_s, u"#0000FF"_s }));
        QCOMPARE(kprop(u"Source"_s).toString(), u"single"_s);     // (giving colours chooses nothing)
        QTest::qWait(700);                                     // (saved half a second later)
        p->kill();                                             // they are kept: a theme changes rarely
        QVERIFY(p->waitForFinished(5000));
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        QCOMPARE(kprop(u"ThemeColors"_s).toStringList().value(0), u"#FF0000"_s);
        QCOMPARE(kcall(u"SetSource"_s, { u"theme"_s }).arguments().value(0).toString(), u"Color source: theme"_s);
        // The same from a terminal (solwindd --call): one argument per letter of the signature, or one list
        auto terminal = [&](const QStringList &args, int *code = nullptr) {
            QProcess c;
            QProcessEnvironment env = w->env();
            env.insert(u"XDG_RUNTIME_DIR"_s, runtime);
            c.setProcessEnvironment(env);
            c.start(QStringLiteral(SOLWINDD_PATH), QStringList{ u"--call"_s, u"keyboard"_s } + args);
            c.waitForFinished(10000);
            if (code) *code = c.exitCode();
            return QString::fromUtf8(c.readAllStandardOutput()).trimmed();
        };
        QCOMPARE(terminal({ u"SetRange"_s, u"ii"_s, u"10"_s, u"90"_s }), u"Breathing range: 10% – 90%"_s);
        QCOMPARE(terminal({ u"SetThemeColors"_s, u"as"_s, u"#00ff00"_s, u"ff0000"_s }), u"Theme colors: #00FF00 #FF0000"_s);
        int code = 0;
        terminal({ u"SetRange"_s, u"ii"_s, u"10"_s }, &code);
        QCOMPARE(code, 2);
        QCOMPARE(kcall(u"SetSource"_s, { u"single"_s }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(kcall(u"SetEffect"_s, { u"breathing"_s }).arguments().value(0).toString(), u"Effect: breathing"_s);
        QTRY_VERIFY(kprop(u"EffectActive"_s).toBool());
        QTRY_VERIFY(content(d + u"/multi_intensity"_s) != u"0 255 0"_s);   // frames
        QCOMPARE(kcall(u"SetEffect"_s, { u"cycle"_s }).type(), QDBusMessage::ReplyMessage);
        r = kcall(u"SetSource"_s, { u"single"_s });             // a cycle can't run on one colour
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(codeOf(r), u"no-colors"_s);
        QCOMPARE(kcall(u"SetColors"_s, { QStringList{ u"#12345"_s } }).errorName(), u"solwind.Error.Usage"_s);
        QVERIFY(kcall(u"StatusText"_s).arguments().value(0).toString().startsWith(u"Keyboard light: hp::kbd_backlight (RGB, single zone)"_s));
        // The UI's controls: no rounding to percent / 8 bits (Keyboard.qml's own setters)
        QCOMPARE(kcall(u"SetEffect"_s, { u"static"_s }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(kcall(u"SetColorF"_s, { 0.0, 0.5, 1.0 }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(kprop(u"Color"_s).toString(), u"#0080FF"_s);
        QTRY_COMPARE(content(d + u"/multi_intensity"_s), u"0 128 255"_s);
        QCOMPARE(kcall(u"SetBrightnessRaw"_s, { 100.4 }).type(), QDBusMessage::ReplyMessage);
        QTRY_COMPARE(content(d + u"/brightness"_s), u"100"_s);
        QCOMPARE(kcall(u"SetSpeedF"_s, { 0.25 }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(kprop(u"Speed"_s).toDouble(), 0.25);
        QCOMPARE(kprop(u"Period"_s).toDouble(), 6.25);
        QCOMPARE(kcall(u"SetRangeF"_s, { 0.2, 0.1 }).type(), QDBusMessage::ReplyMessage);   // low pushes high along
        QCOMPARE(kprop(u"MinLevel"_s).toDouble(), 0.2);
        QCOMPARE(kprop(u"MaxLevel"_s).toDouble(), 0.2);
        QCOMPARE(kcall(u"SetSpeedF"_s, { std::nan("") }).errorName(), u"solwind.Error.Usage"_s);
        QCOMPARE(kcall(u"SetColorF"_s, { 0.0, std::nan(""), 1.0 }).errorName(), u"solwind.Error.Usage"_s);
        QCOMPARE(kprop(u"Speed"_s).toDouble(), 0.25);
        QCOMPARE(kprop(u"KindText"_s).toString(), u"RGB, single zone"_s);
        QCOMPARE(kprop(u"SupportText"_s).toString(), u"full (tested)"_s);
        QCOMPARE(kblocked().value(u"code"_s).toString(), QString());
        QCOMPARE(kprop(u"NoteTexts"_s).toStringList(), QStringList());
        const QString det = kcall(u"DetectionText"_s).arguments().value(0).toString();   // (for the report)
        QVERIFY2(det.contains(u"led|hp::kbd_backlight|hp-wmi"_s), qPrintable(det));
        QCOMPARE(kcall(u"SetColor"_s, { u"#00ff00"_s }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(kcall(u"SetBrightness"_s, { 50 }).type(), QDBusMessage::ReplyMessage);
        // Quitting: back to the chosen static colour
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
        QCOMPARE(content(d + u"/multi_intensity"_s), u"0 255 0"_s);
        QCOMPARE(content(d + u"/brightness"_s), u"128"_s);
    }
    // A colour per zone (API 6): read and chosen over D-Bus and from a terminal; SetColor paints them all again
    void keyboardZoneColours()
    {
        const QStringList d = zoneLights();                      // center, left, right, wasd
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        QCOMPARE(kprop(u"Zones"_s).toInt(), 4);
        QCOMPARE(kprop(u"ZoneNames"_s).toStringList(), (QStringList{ u"left"_s, u"wasd"_s, u"center"_s, u"right"_s }));
        QCOMPARE(kprop(u"ZoneColors"_s).toStringList(), QStringList());
        const QString how = u"This keyboard has 4 zones: give 4 colors like #rrggbb, in this order: left, wasd, center, right"_s;
        const QStringList colors{ u"#ff0000"_s, u"00ff00"_s, u"#0000ff"_s, u"#ffffff"_s };   // (with or without #)
        for (const QStringList &bad : { QStringList(), colors.mid(0, 3), colors + colors.mid(0, 1),
                                        QStringList{ u"#ff0000"_s, u"red"_s, u"#0000ff"_s, u"#ffffff"_s } }) {
            const QDBusMessage r = kcall(u"SetZoneColors"_s, { bad });
            QCOMPARE(r.errorName(), u"solwind.Error.Usage"_s);
            QCOMPARE(r.errorMessage(), how);
        }
        QDBusMessage r = kcall(u"SetZoneColors"_s, { colors });
        QCOMPARE(r.arguments().value(0).toString(), u"Zone colors: left #FF0000 · wasd #00FF00 · center #0000FF · right #FFFFFF"_s);
        QCOMPARE(kprop(u"ZoneColors"_s).toStringList(), (QStringList{ u"#FF0000"_s, u"#00FF00"_s, u"#0000FF"_s, u"#FFFFFF"_s }));
        const auto files = [&] {
            QStringList out;
            for (const QString &x : d) out << content(x + u"/multi_intensity"_s);
            return out;
        };
        QTRY_COMPARE(files(), (QStringList{ u"0 0 255"_s, u"255 0 0"_s, u"255 255 255"_s, u"0 255 0"_s }));
        // A terminal
        const auto solwind = [&](const QStringList &args, QString *out, QString *err = nullptr) {
            QProcess c;
            QProcessEnvironment env = w->env();
            env.insert(u"SOLWIND_NO_SYSTEMD"_s, u"1"_s);
            env.insert(u"SOLWIND_LANG"_s, u"en"_s);
            env.insert(u"SOLWIND_DIR"_s, QStringLiteral(SOLWIND_SOURCE_APP_DIR));
            env.insert(u"SOLWIND_LIB"_s, QFileInfo(QStringLiteral(SOLWINDD_PATH)).path());
            c.setProcessEnvironment(env);
            c.start(QStringLiteral(SOLWIND_SOURCE_APP_DIR) + u"/bin/solwind"_s, args);
            c.waitForFinished(20000);
            *out = QString::fromUtf8(c.readAllStandardOutput()).trimmed();
            if (err) *err = QString::fromUtf8(c.readAllStandardError());
            return c.exitCode();
        };
        QString out, err;
        QCOMPARE(solwind({ u"kbd"_s, u"zones"_s, u"#111111"_s, u"#222222"_s, u"#333333"_s, u"#444444"_s }, &out), 0);
        QCOMPARE(out, u"Zone colors: left #111111 · wasd #222222 · center #333333 · right #444444"_s);
        QTRY_COMPARE(files(), (QStringList{ u"51 51 51"_s, u"17 17 17"_s, u"68 68 68"_s, u"34 34 34"_s }));
        QCOMPARE(solwind({ u"kbd"_s, u"zones"_s, u"#111111"_s }, &out, &err), 2);
        QVERIFY2(err.contains(how), qPrintable(err));
        QCOMPARE(solwind({ u"kbd"_s, u"zones"_s }, &out, &err), 2);
        QVERIFY2(err.contains(u"Usage: solwind kbd zones"_s), qPrintable(err));
        QCOMPARE(solwind({ u"kbd"_s, u"info"_s }, &out), 0);
        QVERIFY2(out.contains(u"Zones, in the order of solwind kbd zones: left, wasd, center, right"_s), qPrintable(out));
        QCOMPARE(kcall(u"SetColor"_s, { u"#00ff00"_s }).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(kprop(u"ZoneColors"_s).toStringList(), QStringList());
        QTRY_COMPARE(files(), QStringList(4, u"0 255 0"_s));
        // Kept over a restart
        QCOMPARE(kcall(u"SetZoneColors"_s, { colors }).type(), QDBusMessage::ReplyMessage);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        QCOMPARE(kprop(u"ZoneColors"_s).toStringList().value(1), u"#00FF00"_s);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    // Refused where there is one colour for the whole keyboard, and like any change without permission
    void keyboardZoneRefusals()
    {
        const QString single = kbdLight();
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        QCOMPARE(kprop(u"ZoneNames"_s).toStringList(), QStringList());
        QDBusMessage r = kcall(u"SetZoneColors"_s, { QStringList{ u"#ff0000"_s } });
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(r.errorMessage(), u"This keyboard light has one color for the whole keyboard"_s);
        QCOMPARE(codeOf(r), u"unsupported"_s);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);

        QDir(single).removeRecursively();                        // no light at all
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        QCOMPARE(codeOf(kcall(u"SetZoneColors"_s, { QStringList{ u"#ff0000"_s } })), u"no-light"_s);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);

        zoneLights(false);                                       // four zones, no permission
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        r = kcall(u"SetZoneColors"_s, { QStringList(4, u"#ff0000"_s) });
        QCOMPARE(codeOf(r), u"no-permission"_s);
        QCOMPARE(kprop(u"ZoneColors"_s).toStringList(), QStringList());
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    // Nothing about the light is taken and then does nothing: refused, and WriteBlocked says why and what fixes it
    // before anyone tries (API 3, the same shape as the fans')
    void keyboardRefusals()
    {
        const QString d = kbdLight(false);                       // no write permission
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        QVERIFY(!kprop(u"Writable"_s).toBool());
        const QString why = u"Solwind has no permission to write the keyboard light. To give it: solwind kbd allow"_s;
        const QList<std::pair<QString, QVariantList>> changes{ { u"SetColor"_s, { u"#00ff00"_s } }, { u"SetColorF"_s, { 0.0, 1.0, 0.0 } },
            { u"SetBrightness"_s, { 50 } }, { u"SetBrightnessRaw"_s, { 50.0 } }, { u"SetEffect"_s, { u"breathing"_s } } };
        for (const auto &[method, args] : changes) {
            const QDBusMessage r = kcall(method, args);
            QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
            QCOMPARE(r.errorMessage(), why);
            QCOMPARE(codeOf(r), u"no-permission"_s);
        }
        QCOMPARE(kblocked(), (QVariantMap{ { u"code"_s, u"no-permission"_s }, { u"reason"_s, why },
                                           { u"command"_s, u"solwind kbd allow"_s }, { u"action"_s, u"GrantPermission"_s } }));
        QCOMPARE(kprop(u"NoPermissionText"_s).toString(), why);

        // solwind kbd allow: what it does, the password dialog dismissed, then given (the fake pkexec only logs; here
        // the test opens the files, as udev's rule would)
        const auto allow = [&](QString *out, QString *err) {
            QProcess c;
            QProcessEnvironment env = w->env();
            env.insert(u"SOLWIND_NO_SYSTEMD"_s, u"1"_s);
            env.insert(u"SOLWIND_LANG"_s, u"en"_s);
            env.insert(u"SOLWIND_DIR"_s, QStringLiteral(SOLWIND_SOURCE_APP_DIR));
            env.insert(u"SOLWIND_LIB"_s, QFileInfo(QStringLiteral(SOLWINDD_PATH)).path());
            c.setProcessEnvironment(env);
            c.start(QStringLiteral(SOLWIND_SOURCE_APP_DIR) + u"/bin/solwind"_s, { u"kbd"_s, u"allow"_s });
            c.waitForFinished(20000);
            *out = QString::fromUtf8(c.readAllStandardOutput());
            *err = QString::fromUtf8(c.readAllStandardError());
            return c.exitCode();
        };
        // While the password dialog is open (nothing is run: noexec)
        w->write(u"pkexec-noexec"_s, "126");
        w->write(u"pkexec-wait"_s, "");
        QCOMPARE(kcall(u"GrantPermission"_s).type(), QDBusMessage::ReplyMessage);
        for (const QString &method : { u"GrantPermission"_s, u"RevokePermission"_s }) {
            const QDBusMessage r = kcall(method);
            QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
            QCOMPARE(codeOf(r), u"busy"_s);
        }
        QCOMPARE(codeOf(kcall(u"SetColor"_s, { u"#00ff00"_s })), u"busy"_s);   // (as WriteBlocked says)
        QCOMPARE(kblocked().value(u"code"_s).toString(), u"busy"_s);
        QVERIFY(QFile::remove(w->cct() + u"/pkexec-wait"_s));
        QTRY_VERIFY(!kprop(u"PermBusy"_s).toBool());

        QString out, err;
        QCOMPARE(allow(&out, &err), 1);
        QVERIFY2(out.contains(u"/etc/udev/rules.d/90-solwind.rules"_s) && out.contains(u"solwind kbd deny"_s), qPrintable(out));
        QVERIFY2(err.contains(u"Cancelled."_s), qPrintable(err));
        w->write(u"pkexec-noexec"_s, "0");
        for (const char *f : { "brightness", "multi_intensity" })
            QFile(d + u'/' + QString::fromLatin1(f)).setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        QCOMPARE(allow(&out, &err), 0);
        QCOMPARE(kblocked().value(u"code"_s).toString(), QString());
        QCOMPARE(kcall(u"SetBrightnessRaw"_s, { 50.0 }).type(), QDBusMessage::ReplyMessage);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);

        // From a source folder root would run files any program of the user can change: refused, not just noted
        fakeUdev = false;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        const QDBusMessage r = kcall(u"GrantPermission"_s);
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(r.errorMessage(), u"Permission can only be given from an installed Solwind. From a source folder: sudo make udev"_s);
        QCOMPARE(codeOf(r), u"unsupported"_s);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    // No light: every change refused with that; a light without colours or effects: those refused with that
    void keyboardWithoutLightOrColour()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        QCOMPARE(kblocked().value(u"code"_s).toString(), u"no-light"_s);
        QVERIFY(kblocked().value(u"reason"_s).toString().startsWith(u"OpenRGB's server doesn't answer"_s));   // (its plugin is loaded too)
        for (const auto &[method, args] : QList<std::pair<QString, QVariantList>>{ { u"SetColorF"_s, { 0.0, 1.0, 0.0 } },
                 { u"SetBrightnessRaw"_s, { 50.0 } } })
        {
            const QDBusMessage r = kcall(method, args);
            QCOMPARE(r.errorMessage(), u"No keyboard light found"_s);
            QCOMPARE(codeOf(r), u"no-light"_s);
        }
        for (const auto &[method, args] : QList<std::pair<QString, QVariantList>>{ { u"SetSpeedF"_s, { 0.5 } },
                 { u"SetRangeF"_s, { 0.1, 0.9 } }, { u"SetColors"_s, { QStringList{ u"#112233"_s } } } })
        {
            const QDBusMessage r = kcall(method, args);
            QCOMPARE(r.errorMessage(), u"Effects are not available for this keyboard"_s);
            QCOMPARE(codeOf(r), u"no-light"_s);
        }
        const QDBusMessage r = kcall(u"GrantPermission"_s);    // (no password asked for nothing)
        QVERIFY(r.errorMessage().startsWith(u"OpenRGB's server doesn't answer"_s));
        QCOMPARE(codeOf(r), u"no-light"_s);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    // What a light can't do is not the same as what it can't do now
    void keyboardWithoutColours()
    {
        const QString d = w->sysRoot() + u"/sys/class/leds/msiacpi::kbd_backlight"_s;
        FakeWorld::writeAt(d + u"/brightness"_s, "1\n");
        FakeWorld::writeAt(d + u"/max_brightness"_s, "3\n");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(kprop(u"Ready"_s).toBool(), 5000);
        QCOMPARE(kprop(u"Backend"_s).toString(), u"led-mono"_s);
        for (const auto &[method, args] : QList<std::pair<QString, QVariantList>>{ { u"SetColor"_s, { u"#00ff00"_s } },
                 { u"SetColorF"_s, { 0.0, 1.0, 0.0 } }, { u"SetEffect"_s, { u"breathing"_s } }, { u"SetSpeed"_s, { 50 } } }) {
            const QDBusMessage r = kcall(method, args);
            QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
            QCOMPARE(codeOf(r), u"unsupported"_s);
        }
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    // NBFC's service is being stopped: the fans are handed back first, and held until that is over
    void maxFanWhileAServiceActionRuns()
    {
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"Restored"_s).toBool(), 8000);
        w->write(u"pkexec-wait"_s, "");
        QCOMPARE(call(u"StopService"_s).type(), QDBusMessage::ReplyMessage);
        QTRY_VERIFY(prop(u"Holding"_s).toBool());
        const QDBusMessage r = call(u"SetBoost"_s, { qlonglong(5) });
        QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
        QCOMPARE(codeOf(r), u"busy"_s);
        QVERIFY(QFile::remove(w->cct() + u"/pkexec-wait"_s));
        QTRY_VERIFY_WITH_TIMEOUT(!prop(u"Holding"_s).toBool(), 8000);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    // The driver answers but its fans weren't read yet: "can it be changed" says so too, as a change is refused with it
    // A refusal's code is the one WriteBlocked has at that moment
    void stoppedServiceRefusal()
    {
        w->state(false, false, u"TestA"_s, 50, { { u"CPU Fan"_s }, { u"GPU Fan"_s } });
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        const auto blocked = [&] { return qdbus_cast<QVariantMap>(prop(u"WriteBlocked"_s).value<QDBusArgument>()); };
        QTRY_COMPARE_WITH_TIMEOUT(blocked().value(u"code"_s).toString(), u"service-stopped"_s, 8000);
        for (const auto &[method, args] : QList<std::pair<QString, QVariantList>>{
                 { u"ChangeAllFans"_s, { QVariantMap{ { u"mode"_s, 1 } } } }, { u"SetBoost"_s, { qlonglong(5) } },
                 { u"SaveProfile"_s, { u"Mine"_s } }, { u"SetGlobalOn"_s, { true } } }) {
            const QDBusMessage r = call(method, args);
            QCOMPARE(r.errorName(), u"solwind.Error.Failed"_s);
            QCOMPARE(codeOf(r), u"service-stopped"_s);
        }
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    void notReadYet()
    {
        w->state(true, false, u"TestA"_s, 50, {});
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"Running"_s).toBool(), 8000);
        QCOMPARE(prop(u"Restored"_s).toBool(), false);
        const auto blocked = [&] { return qdbus_cast<QVariantMap>(prop(u"WriteBlocked"_s).value<QDBusArgument>()); };
        QCOMPARE(blocked().value(u"code"_s).toString(), u"starting"_s);
        const QDBusMessage r = call(u"ChangeAllFans"_s, { QVariantMap{ { u"mode"_s, 1 } } });
        QCOMPARE(blocked().value(u"reason"_s).toString(), r.errorMessage());
        QCOMPARE(codeOf(r), u"starting"_s);
        QCOMPARE(codeOf(call(u"SaveProfile"_s, { u"Mine"_s })), u"starting"_s);
        w->state(true, false, u"TestA"_s, 50, { { u"CPU Fan"_s }, { u"GPU Fan"_s } });
        QTRY_COMPARE_WITH_TIMEOUT(blocked().value(u"code"_s).toString(), QString(), 8000);
        QCOMPARE(prop(u"Restored"_s).toBool(), true);
        QDBusInterface(service, u"/solwind"_s, service).call(u"Quit"_s);
        expectExit(*p, 0);
    }
    void notificationsFromTheDaemon()
    {
        settings("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        std::unique_ptr<QProcess> p;
        startAndWait(p);
        QTRY_VERIFY_WITH_TIMEOUT(prop(u"Restored"_s).toBool(), 8000);
        call(u"ApplyProfile"_s, { u"balanced"_s, true });       // as from a terminal
        QTRY_COMPARE(notes.sent.size(), 1);
        QCOMPARE(notes.sent[0].app, u"Solwind"_s);
        QCOMPARE(notes.sent[0].summary, u"Fan profile: Balanced"_s);
        QCOMPARE(notes.sent[0].urgency, 0);
        QCOMPARE(notes.sent[0].icon, u"dialog-information"_s);
        // Critical temperature: the fake's temperature goes over the limit
        w->state(true, false, u"TestA"_s, 93, { { u"CPU Fan"_s }, { u"GPU Fan"_s } });
        QTRY_VERIFY_WITH_TIMEOUT(notes.sent.size() >= 2, 8000);
        QCOMPARE(notes.sent[1].summary, u"Critical temperature: 93°C (CPU)"_s);
        QCOMPARE(notes.sent[1].body, u"Safety limit (90°C) exceeded; fans driven by Solwind were set to 100%."_s);
        QCOMPARE(notes.sent[1].urgency, 2);
        QTRY_VERIFY_WITH_TIMEOUT(fanIs(0, false, 100) && fanIs(1, false, 100), 6000);   // (Global curve: both)
        // NBFC goes away
        QCOMPARE(w->run(u"nbfc"_s, { u"stop"_s }), 0);
        QTRY_VERIFY_WITH_TIMEOUT(notes.sent.size() >= 3, 8000);
        QCOMPARE(notes.sent[2].summary, u"NBFC stopped"_s);
        // Quitting with fixed speeds saved by NBFC: said even with notifications off
        QDBusInterface api(service, u"/solwind"_s, service);
        QCOMPARE(api.call(u"SetNotify"_s, u"enabled"_s, false).type(), QDBusMessage::ReplyMessage);
        api.call(u"Quit"_s);
        expectExit(*p, 0);
        QTRY_COMPARE(notes.sent.size(), 4);
        QCOMPARE(notes.sent[3].summary, u"Fans may stay at a fixed speed"_s);
    }
};

QTEST_GUILESS_MAIN(TstControlD)
#include "tst_controld.moc"
