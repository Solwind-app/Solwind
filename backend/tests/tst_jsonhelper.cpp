// solwindd's JSON fan plugin installed for solwind-helper (core/JsonPlugin + core/HelperClient) against the helper
// (helper/HelperServer) in this process, over a real socket, on a fake /sys: the lease, writes through the helper, the
// ping only after the read and the control round, the lease lost and taken again, the helper's refusals as reasons,
// and the plugin loader's helper folder.
#include "TestHost.h"
#include "core/FanController.h"
#include "core/JsonFan.h"
#include "core/JsonPlugin.h"
#include "core/WriteBlocked.h"
#include "core/PluginLoader.h"
#include "fan/RootFiles.h"
#include "helper/HelperServer.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
const QByteArray hpJson = R"({ "solwind": 1, "id": "HP/hp-wmi-fan", "kind": "fan", "version": "1.0.0",
  "fan": { "trust": "writeTested", "testedBoards": ["8BBD"], "hwmon": { "name": "hp" },
    "mode": { "file": "pwm1_enable", "manual": 1, "auto": 2 },
    "fans": [ { "name": "CPU Fan", "pwm": "pwm1" }, { "name": "GPU Fan", "pwm": "pwm2" } ],
    "pwmMax": 255, "minPercent": 42, "conflicts": ["nbfc"] } }
)";
}

class TstJsonHelper : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> d;
    std::unique_ptr<HelperServer> h;
    std::unique_ptr<TestHost> host;
    std::unique_ptr<JsonPlugin> spec;
    std::unique_ptr<FanPlugin> p;
    QString hw, sock;
    qint64 t = 1'000'000;

    QString root() const { return d->path(); }
    QString plugins() const { return root() + u"/etc/plugins"_s; }
    static void put(const QString &path, const QByteArray &v)
    {
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(v);
    }
    static QByteArray read(const QString &path)
    {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    int file(const QString &n) const { return read(hw + u'/' + n).trimmed().toInt(); }
    void startHelper()
    {
        HelperOptions o;
        o.paths.sysRoot = root();
        o.paths.nbfcRoot = root();
        o.pluginDir = plugins();
        o.configFile = root() + u"/etc/helper.conf"_s;
        o.testingDir = root() + u"/run/testing"_s;
        o.heldDir = root() + u"/run/held"_s;
        o.owner = ::getuid();
        h = std::make_unique<HelperServer>(o);
        h->now = [this] { return t; };
        h->sessionActive = [](uid_t) { return true; };
        h->sessionOpen = [](uid_t) { return true; };
        QVERIFY(h->listenPath(sock));
    }
    void world()
    {
        p.reset();
        h.reset();
        d = std::make_unique<QTemporaryDir>();
        hw = root() + u"/sys/class/hwmon/hwmon5"_s;
        put(hw + u"/name"_s, "hp\n");
        put(hw + u"/pwm1_enable"_s, "2\n");
        put(hw + u"/pwm1"_s, "0\n");
        put(hw + u"/pwm2"_s, "0\n");
        put(root() + u"/sys/class/hwmon/hwmon4/name"_s, "coretemp\n");
        put(root() + u"/sys/class/hwmon/hwmon4/temp1_input"_s, "50000\n");
        put(root() + u"/sys/class/dmi/id/board_name"_s, "8BBD\n");
        put(plugins() + u"/HP/hp-wmi-fan.plugin.json"_s, hpJson);
        put(root() + u"/etc/helper.conf"_s, "{\"allow\": [" + QByteArray::number(::getuid()) + "]}");
        QDir().mkpath(root() + u"/run/testing"_s);
        sock = root() + u"/helper.sock"_s;
        qputenv("SOLWIND_HELPER_SOCKET", QFile::encodeName(sock));
        startHelper();
        host = std::make_unique<TestHost>();
        host->p.sysRoot = root();
        host->p.nbfcRoot = root();
    }
    // solwindd's side, loaded as the plugin loader does for the helper's folder
    void load(const QByteArray &json = hpJson)
    {
        QString why;
        spec = JsonPlugin::parse(json, u"HP/hp-wmi-fan"_s, &why);
        QVERIFY2(spec, qPrintable(why));
        spec->setViaHelper(QCryptographicHash::hash(json, QCryptographicHash::Sha256).toHex());
        p.reset(spec->createFan(*host, nullptr));
        QVERIFY(p);
        p->start();
    }
    bool settle(const std::function<bool()> &until)
    {
        for (int i = 0; i < 300; ++i) {
            if (until()) return true;
            QTest::qWait(5);
        }
        return until();
    }
    QString wait(const std::function<void(FanPlugin::Done)> &call)
    {
        bool got = false;
        QString error;
        call([&](bool ok, const QString &e) { got = true; error = ok ? QString() : e; });
        settle([&] { return got; });
        return got ? error : u"no answer"_s;
    }

private slots:
    void writesThroughTheHelper()
    {
        world();
        load();
        QVERIFY(settle([&] { return !p->readOnly(); }));
        QVERIFY(h->hasLease());
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(file(u"pwm1"_s), 153);
        QVERIFY(settle([&] { return !p->fans()[0].autoControl; }));   // (read again after the command)
        QCOMPARE(p->fans()[0].target, 60.0);
        QVERIFY(p->handBackCommand().isEmpty());                    // the helper hands back, not the unit
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setAuto(-1, dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // Quitting: everything back, the lease over once solwindd is gone
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(1, 70, dn); }), QString());
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->releaseAll(dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        p.reset();
        QVERIFY(settle([&] { return !h->hasLease(); }));
    }
    // The ping goes after the read AND the control round its slots ran: a control round that takes 16 s (as a hung loop
    // would) gets no ping in, and the helper hands the fans back
    void pingAfterTheControlRound()
    {
        world();
        load();
        QVERIFY(settle([&] { return !p->readOnly(); }));
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); }), QString());
        // A normal round: the ping comes after it, the lease lives on
        bool slow = false;
        connect(p.get(), &FanPlugin::statusRead, this, [&] {
            t += slow ? 16000 : 2000;
            h->tick();
        });
        // (each command is followed by a read: 10 rounds of 2 s, 20 s in all, longer than the lease)
        for (int i = 0; i < 10; ++i) {
            const quint64 seq = p->statusSeq();
            QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 60 + i, dn); }), QString());
            QVERIFY(settle([&] { return p->statusSeq() > seq; }));
        }
        QVERIFY(h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        slow = true;
        wait([&](FanPlugin::Done dn) { p->setPercent(0, 80, dn); });
        QVERIFY(settle([&] { return !h->hasLease(); }));
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // The helper restarts: the fans went back to automatic, solwindd says so and takes the lease again
    void leaseLostAndTakenAgain()
    {
        world();
        load();
        QVERIFY(settle([&] { return !p->readOnly(); }));
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); }), QString());
        QSignalSpy changed(p.get(), &FanPlugin::changed);
        h.reset();
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(settle([&] { return p->readOnly(); }));
        QVERIFY(changed.size() > 0);
        QCOMPARE(p->blockedReason(), u"The connection to the fan helper closed; Solwind connects again"_s);
        const QString refused = wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); });
        QVERIFY2(!refused.isEmpty(), "a speed without the lease is refused");
        // No helper to talk to: said so
        p->setFast(true);
        QVERIFY(settle([&] { return p->blockedReason().contains(u"isn't running"_s); }));
        startHelper();
        QVERIFY(settle([&] { return !p->readOnly(); }) || (QTest::qWait(3500), settle([&] { return !p->readOnly(); })));
        QVERIFY(h->hasLease());
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
    }
    // Quitting with a saved fan setting, but without the lease (its user isn't allowed, or no helper runs): Solwind never
    // wrote these fans, so nobody is told that they may stay at a fixed speed
    // NBFC is started while solwindd drives them: the helper gives them back; they are taken again once it is gone
    void nbfcStartsMeanwhile()
    {
        world();
        load();
        QVERIFY(settle([&] { return !p->readOnly(); }));
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        const QString pid = root() + u"/run/nbfc_service.pid"_s;
        put(pid, QByteArray::number(::getpid()));
        const auto second = [&] {
            t += 1000;
            h->tick();
            static_cast<JsonFan *>(p.get())->readNow();
            QTest::qWait(10);
        };
        second();
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        second();
        QVERIFY(!h->hasLease());
        QVERIFY(p->readOnly() && p->fans()[0].autoControl);
        QVERIFY2(p->blockedReason().contains(u"sudo nbfc stop"_s), qPrintable(p->blockedReason()));
        QFile::remove(pid);
        QVERIFY(settle([&] { second(); return !p->readOnly(); }));
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); }), QString());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
    }
    void quitWithoutTheLease()
    {
        for (const bool helper : { true, false }) {
            world();
            if (helper) put(root() + u"/etc/helper.conf"_s, "{\"allow\": []}");
            else h.reset();
            load();
            FanController c(*p, host->i18n);
            QVERIFY(settle([&] { return p->blockedReason().contains(helper ? u"solwind helper allow"_s : u"isn't running"_s); }));
            FanSt st;
            st.mode = 1;
            st.fixed = 0.6;
            c.applyTarget(0, st);
            std::optional<FanController::QuitResult> got;
            c.quit([&](const FanController::QuitResult &r) { got = r; });
            QVERIFY(settle([&] { return got.has_value(); }));
            QVERIFY2(!got->handBackFailed, qPrintable(got->error));
            QCOMPARE(file(u"pwm1_enable"_s), 2);
        }
    }
    // The lease ended (not allowed any more) and the helper's hand-back fails: quitting says that a fan is still on manual
    void quitWhileTheHelpersHandBackFails()
    {
        world();
        load();
        QVERIFY(settle([&] { return !p->readOnly(); }));
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); }), QString());
        const QString mode = hw + u"/pwm1_enable"_s;
        QFile::setPermissions(mode, QFile::ReadOwner);
        put(root() + u"/etc/helper.conf"_s, "{\"allow\": []}");
        t += 1000;
        h->tick();
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        p->setFast(true);
        QVERIFY(settle([&] { return p->readOnly(); }) || (QTest::qWait(3500), p->readOnly()));
        QVERIFY(!wait([&](FanPlugin::Done dn) { p->releaseAll(dn); }).isEmpty());
        QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner);
        t += 1000;
        h->tick();
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->releaseAll(dn); }), QString());
    }
    // WriteBlocked through the fan helper: the code and the command a client offers
    void writeBlockedThroughTheHelper()
    {
        world();
        load();
        FanController c(*p, host->i18n);
        auto now = [&] { return writeBlocked(*p, c, host->i18n, u"HP/hp-wmi-fan"_s); };
        QVERIFY(settle([&] { return !p->readOnly(); }));
        QCOMPARE(now().code, QString());
        h.reset();                                                  // the helper goes
        QVERIFY(settle([&] { return p->readOnly(); }));
        QVERIFY(settle([&] { return now().code == u"no-helper"_s || now().code == u"helper-connecting"_s; }));
        p->setFast(true);
        QVERIFY(settle([&] { return now().code == u"no-helper"_s; }) || (QTest::qWait(3500), now().code == u"no-helper"_s));
        QCOMPARE(now().command, u"sudo systemctl enable --now solwind-helper.socket"_s);
        // not allowed
        world();
        put(root() + u"/etc/helper.conf"_s, "{\"allow\": []}");
        load();
        FanController c2(*p, host->i18n);
        QVERIFY(settle([&] { return writeBlocked(*p, c2, host->i18n, u"HP/hp-wmi-fan"_s).code == u"helper-not-allowed"_s; }));
        QCOMPARE(writeBlocked(*p, c2, host->i18n, u"HP/hp-wmi-fan"_s).command, u"solwind helper allow"_s);
        // an untested plugin of the helper: tested with solwind helper test
        world();
        QByteArray untested = hpJson;
        untested.replace("\"writeTested\", \"testedBoards\": [\"8BBD\"]", "\"untested\"");
        load(untested);
        FanController c3(*p, host->i18n);
        const WriteBlock u = writeBlocked(*p, c3, host->i18n, u"HP/hp-wmi-fan"_s);
        QCOMPARE(u.code, u"untested"_s);
        QCOMPARE(u.command, u"solwind helper test HP/hp-wmi-fan"_s);
        QVERIFY2(u.reason.contains(u"solwind helper test"_s), qPrintable(u.reason));
    }
    // The helper's refusals, as solwindd says them
    void refusalsAsReasons()
    {
        world();
        // another program holds the fans
        QLocalSocket other;
        other.connectToServer(sock);
        QVERIFY(other.waitForConnected(2000));
        other.write("{\"op\":\"hello\",\"protocol\":1}\n{\"op\":\"claim\",\"plugin\":\"HP/hp-wmi-fan\",\"sha256\":\""
                    + QCryptographicHash::hash(hpJson, QCryptographicHash::Sha256).toHex() + "\"}\n");
        other.flush();
        QVERIFY(settle([&] { return h->hasLease(); }));
        load();
        QVERIFY(settle([&] { return p->blockedReason().startsWith(u"Another program writes the fans now ("_s); }));
        QVERIFY(p->readOnly());
        other.abort();
        // not allowed
        world();
        put(root() + u"/etc/helper.conf"_s, "{\"allow\": []}");
        load();
        QVERIFY(settle([&] { return p->blockedReason().endsWith(u"solwind helper allow"_s); }));
        QVERIFY(!p->blockedReason().contains(u"sudo"_s));             // (the command refuses to run as root)
        // the file changed since solwindd read it
        world();
        QByteArray changedJson = hpJson;
        changedJson.replace("\"minPercent\": 42", "\"minPercent\": 50");
        put(plugins() + u"/HP/hp-wmi-fan.plugin.json"_s, changedJson);
        load();
        QVERIFY(settle([&] { return p->blockedReason().contains(u"solwind restart"_s); }));
        // the hard limit
        world();
        load();
        QVERIFY(settle([&] { return !p->readOnly(); }));
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 60, dn); }), QString());
        put(root() + u"/sys/class/hwmon/hwmon4/temp1_input"_s, "96000\n");
        t += 1000;
        h->tick();
        QCOMPARE(file(u"pwm1"_s), 255);
        QCOMPARE(wait([&](FanPlugin::Done dn) { p->setPercent(0, 50, dn); }), u"At the temperature limit the fan helper writes only 100 %"_s);
    }
    // The loader: the helper's folder gives JSON fan plugins written through it, nothing else; its test mode is the /run mark
    void loaderHelperFolder()
    {
        world();
        put(plugins() + u"/HP/kbd.plugin.json"_s, R"({ "solwind": 1, "id": "HP/kbd", "kind": "keyboard", "version": "1",
            "keyboard": { "backend": "led-rgb", "lights": "single", "rgb": true } })");
        put(plugins() + u"/HP/native.so"_s, "not a library");
        QByteArray untested = hpJson;
        untested.replace("\"writeTested\", \"testedBoards\": [\"8BBD\"]", "\"untested\"").replace("HP/hp-wmi-fan", "HP/untested");
        put(plugins() + u"/HP/untested.plugin.json"_s, untested);
        put(root() + u"/run/testing/HP/untested"_s, rootfiles::markNow());
        qputenv("SOLWIND_HELPER_PLUGINS", QFile::encodeName(plugins()));
        qputenv("SOLWIND_HELPER_TESTING", QFile::encodeName(root() + u"/run/testing"_s));
        PluginLoader l;
        l.load({ plugins() });
        QStringList failed;
        for (const auto &f : l.failures()) failed << QFileInfo(f.file).fileName() + u": "_s + f.why;
        failed.sort();
        QCOMPARE(failed, (QStringList{ u"kbd.plugin.json: the fan helper only uses fan plugins for a driver's files"_s,
                                       u"native.so: a C++ plugin: Solwind 1.3.0 and newer only take JSON ones (solwind plugin update)"_s }));
        bool sawTested = false, sawUntested = false;
        for (const auto &pl : l.plugins()) {
            if (pl.id == u"HP/hp-wmi-fan"_s) { sawTested = true; QVERIFY(!pl.testing); }
            if (pl.id == u"HP/untested"_s) { sawUntested = true; QVERIFY(pl.testing); }   // (the /run mark)
        }
        QVERIFY(sawTested && sawUntested);
        qunsetenv("SOLWIND_HELPER_PLUGINS");
        qunsetenv("SOLWIND_HELPER_TESTING");
    }
    // The fan helper's fan plugin drives the fans even when a fan plugin of the user's folder has a lower priority
    // number (NBFC's 50 under the HP plugin's 60, turned on again from the Plugins page); the others only when none of
    // the helper's finds its hardware, by priority as before
    void helperFanPluginFirst()
    {
        world();
        const QString other = root() + u"/sys/class/hwmon/hwmon6"_s;
        put(other + u"/name"_s, "userfan\n");
        put(other + u"/pwm1_enable"_s, "2\n");
        put(other + u"/pwm1"_s, "0\n");
        put(other + u"/pwm2"_s, "0\n");
        QByteArray user = hpJson;
        user.replace("HP/hp-wmi-fan", "Test/user-fan").replace("\"kind\": \"fan\"", "\"kind\": \"fan\", \"priority\": 10")
            .replace("\"name\": \"hp\"", "\"name\": \"userfan\"");
        const QString userDir = root() + u"/home/plugins"_s;
        put(userDir + u"/Test/user-fan.plugin.json"_s, user);
        qputenv("SOLWIND_HELPER_PLUGINS", QFile::encodeName(plugins()));
        const auto unset = qScopeGuard([] { qunsetenv("SOLWIND_HELPER_PLUGINS"); });
        const auto drives = [&](const QStringList &folders) {
            PluginLoader l;
            l.load(folders);
            QString id;
            std::unique_ptr<FanPlugin> f(l.createFan(*host, nullptr, &id));
            bool used = false;
            for (const auto &pl : l.plugins()) if (pl.id == id) used = pl.used;
            return f && used ? id : QString();
        };
        QCOMPARE(drives({ plugins(), userDir }), u"HP/hp-wmi-fan"_s);
        QCOMPARE(drives({ userDir }), u"Test/user-fan"_s);                 // (no helper folder: priority)
        put(hw + u"/name"_s, "gone\n");                                    // the helper's finds no hardware
        QCOMPARE(drives({ plugins(), userDir }), u"Test/user-fan"_s);
    }
};

QTEST_GUILESS_MAIN(TstJsonHelper)
#include "tst_jsonhelper.moc"
