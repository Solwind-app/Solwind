// solwind-helper (src/helper, docs/HELPER.md) in this process, as this user, against a fake /sys, plugin folder,
// config and test marks: the protocol, who may write, the four rules (only the plugin's files and values, the fans back
// when the client goes, 100 % at the hard limit, one writer), the test mode's end, a broken config, the hand-back at
// start. The clocks are the test's.
#include "DriverTakes.h"
#include "fan/RootFiles.h"
#include "helper/AdminTool.h"
#include "helper/HelperServer.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <functional>
#include <memory>
#include <cstring>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
// HP Victus-like: one mode file for both fans
QByteArray hpPlugin(const QByteArray &trust = R"("writeTested", "testedBoards": ["8BBD"])")
{
    return R"({ "solwind": 1, "id": "HP/hp-wmi-fan", "kind": "fan", "version": "1.0.0",
      "fan": { "trust": )" + trust + R"(, "hwmon": { "name": "hp" },
        "mode": { "file": "pwm1_enable", "manual": 1, "auto": 2 },
        "fans": [ { "name": "CPU Fan", "pwm": "pwm1" }, { "name": "GPU Fan", "pwm": "pwm2" } ],
        "pwmMax": 255, "minPercent": 42, "conflicts": ["nbfc"] } })";
}

struct Client {
    QLocalSocket s;
    QByteArray buf;
    bool open(const QString &path)
    {
        s.connectToServer(path);
        return s.waitForConnected(2000);
    }
    QJsonObject call(const QJsonObject &req)
    {
        s.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
        s.flush();
        for (int i = 0; i < 200; ++i) {
            const qsizetype nl = buf.indexOf('\n');
            if (nl >= 0) {
                const QByteArray line = buf.left(nl);
                buf.remove(0, nl + 1);
                return QJsonDocument::fromJson(line).object();
            }
            QTest::qWait(5);
            buf += s.readAll();
        }
        return { { u"timeout"_s, true } };
    }
    QJsonObject hello() { return call({ { u"op"_s, u"hello"_s }, { u"protocol"_s, 1 } }); }
};
}

class TstHelper : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> d;
    std::unique_ptr<HelperServer> h;
    QString hw, sock;
    qint64 t = 1'000'000;            // the helper's monotonic clock (ms)
    qint64 boot = 50'000'000'000'000;  // CLOCK_BOOTTIME (ns)
    bool session = true, loggedIn = true;

    QString root() const { return d->path(); }
    static void put(const QString &path, const QByteArray &v)
    {
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(v + "\n");
    }
    static QByteArray read(const QString &path)
    {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
    }
    int file(const QString &n) const { return read(hw + u'/' + n).toInt(); }
    QString plugins() const { return root() + u"/etc/plugins"_s; }
    QString conf() const { return root() + u"/etc/helper.conf"_s; }
    QString testing() const { return root() + u"/run/testing"_s; }
    QString held() const { return root() + u"/run/held"_s; }
    // Noted as taken / as given back and only watched
    bool watched() const { return QFile::exists(held() + u"/HP/hp-wmi-fan.watched"_s); }
    bool noted() const { return QFile::exists(held() + u"/HP/hp-wmi-fan.plugin.json"_s) && !watched(); }
    void noteTaken(const QByteArray &json) const           // as a helper that died with the fans leaves it
    {
        QFile::remove(held() + u"/HP/hp-wmi-fan.watched"_s);
        put(held() + u"/HP/hp-wmi-fan.plugin.json"_s, json);
    }
    // What the next helper hands back (--hand-back, or a new start) as if the one that runs had died this moment
    QStringList handedBackAfterADeath() const
    {
        HelperOptions o = adminOptions();
        o.paths.nbfcRoot = root();
        HelperServer next(o);
        next.boottime = [this] { return boot; };
        return next.handBackLeftManual();
    }
    void plugin(const QByteArray &json) { put(plugins() + u"/HP/hp-wmi-fan.plugin.json"_s, json); }
    void config(const QByteArray &json) { put(conf(), json); }
    QByteArray sha() const
    {
        QFile f(plugins() + u"/HP/hp-wmi-fan.plugin.json"_s);
        return f.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex() : QByteArray();
    }
    void mark(qint64 madeNs, const QByteArray &bootId = rootfiles::bootId())
    {
        put(testing() + u"/HP/hp-wmi-fan"_s, bootId + "\n" + QByteArray::number(madeNs));
    }
    void temp(double c) { put(root() + u"/sys/class/hwmon/hwmon4/temp1_input"_s, QByteArray::number(qint64(c * 1000))); }

    void world(const QByteArray &board = "8BBD")
    {
        driverTakes = nullptr;
        h.reset();
        session = loggedIn = true;                              // (a test before may have changed them)
        d = std::make_unique<QTemporaryDir>();
        hw = root() + u"/sys/class/hwmon/hwmon5"_s;
        put(hw + u"/name"_s, "hp");
        put(hw + u"/pwm1_enable"_s, "2");
        put(hw + u"/pwm1"_s, "0");
        put(hw + u"/pwm2"_s, "0");
        put(root() + u"/sys/class/hwmon/hwmon4/name"_s, "coretemp");
        temp(50);
        put(root() + u"/sys/class/dmi/id/board_name"_s, board);
        plugin(hpPlugin());
        config("{\"allow\": [" + QByteArray::number(::getuid()) + "]}");
        QDir().mkpath(testing());
        HelperOptions o;
        o.paths.sysRoot = root();
        o.paths.nbfcRoot = root();
        o.pluginDir = plugins();
        o.configFile = conf();
        o.testingDir = testing();
        o.heldDir = held();
        o.owner = ::getuid();
        h = std::make_unique<HelperServer>(o);
        h->now = [this] { return t; };
        h->boottime = [this] { return boot; };
        h->sessionActive = [this](uid_t) { return session; };
        h->sessionOpen = [this](uid_t) { return loggedIn; };
        sock = root() + u"/helper.sock"_s;
        QVERIFY(h->listenPath(sock));
    }
    // Connected, greeted, holding the lease
    std::unique_ptr<Client> holder()
    {
        auto c = std::make_unique<Client>();
        if (!c->open(sock)) return nullptr;
        if (!c->hello().value(u"ok"_s).toBool()) return nullptr;
        const QJsonObject a = claimBy(*c);
        if (!a.value(u"ok"_s).toBool()) { qWarning() << a; return nullptr; }
        return c;
    }
    QJsonObject claimBy(Client &c) { return c.call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, u"HP/hp-wmi-fan"_s }, { u"sha256"_s, QString::fromLatin1(sha()) } }); }
    static QJsonObject setFan(Client &c, int fan, int pct, const QString &pwm = {})
    {
        return c.call({ { u"op"_s, u"set"_s }, { u"fan"_s, fan }, { u"pwm"_s, pwm.isEmpty() ? u"pwm%1"_s.arg(fan + 1) : pwm }, { u"percent"_s, pct } });
    }
    static QString code(const QJsonObject &a) { return a.value(u"ok"_s).toBool() ? u"ok"_s : a.value(u"code"_s).toString(); }
    void advance(qint64 ms)
    {
        for (qint64 done = 0; done < ms; done += 100) { t += 100; h->tick(); }
    }
    // The driver refuses "automatic" for the first mode file while refused is set. reads: what the file says then. "2" is
    // hp-wmi's way (hp_wmi_hwmon_write: the mode is noted, then the command sent; and a speed is only taken in manual mode),
    // "1" a driver that keeps the old one
    bool refused = false;
    int autos = 0;                                              // how often automatic was asked of it
    void refuseAutomatic(const QByteArray &reads)
    {
        refused = true;
        autos = 0;
        driverTakes = [this, reads](const QString &f, const QByteArray &v) {
            if (f == hw + u"/pwm1"_s) return reads == "1" || file(u"pwm1_enable"_s) == 1;
            if (f != hw + u"/pwm1_enable"_s || v != "2") return true;
            ++autos;
            if (refused) put(f, reads);
            return !refused;
        };
    }
    void waitClosed(Client &c)
    {
        for (int i = 0; i < 200 && c.s.state() != QLocalSocket::UnconnectedState; ++i) QTest::qWait(5);
    }

    HelperOptions adminOptions() const
    {
        HelperOptions o;
        o.paths.sysRoot = root();
        o.pluginDir = plugins();
        o.configFile = conf();
        o.testingDir = testing();
        o.heldDir = held();
        o.owner = ::getuid();
        return o;
    }
    int admin(const QStringList &args, const QByteArray &in = {}, QString *said = nullptr)
    {
        QString o, e;
        QTextStream out(&o), err(&e);
        const int rc = adminCommand(adminOptions(), args, in, out, err);
        if (said) *said = o + e;
        return rc;
    }
private slots:
    // ---------- the protocol ----------
    void helloFirst()
    {
        world();
        Client c;
        QVERIFY(c.open(sock));
        QCOMPARE(code(c.call({ { u"op"_s, u"status"_s } })), u"protocol"_s);
        waitClosed(c);
        QCOMPARE(c.s.state(), QLocalSocket::UnconnectedState);
        Client old;
        QVERIFY(old.open(sock));
        QCOMPARE(code(old.call({ { u"op"_s, u"hello"_s }, { u"protocol"_s, 2 } })), u"protocol"_s);
        waitClosed(old);
        QCOMPARE(old.s.state(), QLocalSocket::UnconnectedState);
        Client good;
        QVERIFY(good.open(sock));
        QCOMPARE(good.hello().value(u"protocol"_s).toInt(), 1);
        QCOMPARE(code(good.call({ { u"op"_s, u"nonsense"_s } })), u"bad-request"_s);
    }
    void overlongLineCloses()
    {
        world();
        Client c;
        QVERIFY(c.open(sock));
        QVERIFY(c.hello().value(u"ok"_s).toBool());
        c.s.write(QByteArray(5000, 'x'));
        c.s.flush();
        waitClosed(c);
        QCOMPARE(c.s.state(), QLocalSocket::UnconnectedState);
    }

    // ---------- who may write ----------
    void claimRefusals()
    {
        world();
        Client c;
        QVERIFY(c.open(sock));
        QVERIFY(c.hello().value(u"ok"_s).toBool());
        config("{\"allow\": [" + QByteArray::number(::getuid() + 1) + "]}");
        QCOMPARE(code(claimBy(c)), u"not-allowed"_s);
        config("{\"allow\": [" + QByteArray::number(::getuid()) + "]}");
        session = false;
        QCOMPARE(code(claimBy(c)), u"no-session"_s);
        session = true;
        QCOMPARE(code(c.call({ { u"op"_s, u"ping"_s } })), u"no-lease"_s);   // (no lease: said so)
        QCOMPARE(code(c.call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, u"HP/hp-wmi-fan"_s }, { u"sha256"_s, u"00"_s } })), u"stale-plugin"_s);
        QCOMPARE(code(c.call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, u"HP/../x"_s }, { u"sha256"_s, u""_s } })), u"not-found"_s);
        QCOMPARE(code(c.call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, u"HP/other"_s }, { u"sha256"_s, u""_s } })), u"not-found"_s);
        put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid()));
        QCOMPARE(code(claimBy(c)), u"nbfc-runs"_s);
        QFile::remove(root() + u"/run/nbfc_service.pid"_s);
        QCOMPARE(code(claimBy(c)), u"ok"_s);
        // one writer
        Client other;
        QVERIFY(other.open(sock));
        QVERIFY(other.hello().value(u"ok"_s).toBool());
        QCOMPARE(code(claimBy(other)), u"busy"_s);
        QCOMPARE(code(setFan(other, 0, 60)), u"no-lease"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // writeTested only on the boards it was tested on; untested only with a valid test mark
    void trust()
    {
        world("9999");
        Client c;
        QVERIFY(c.open(sock));
        QVERIFY(c.hello().value(u"ok"_s).toBool());
        QCOMPARE(code(claimBy(c)), u"not-trusted"_s);
        // (the driver has the speed files only on the boards it supports: that is enough, once the plugin ran on one)
        QByteArray everyBoard = hpPlugin(R"("writeTested", "testedBoards": ["8BBD"], "driverKnowsBoards": true)");
        plugin(everyBoard.replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"")
                         .replace("\"pwm\": \"pwm2\"", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\""));
        // (without the RPM files nothing would show a board that takes no speeds: not its driver then)
        for (const char *f : { "fan1_input", "fan2_input" }) QFile::remove(hw + u'/' + QLatin1String(f));
        QVERIFY(code(claimBy(c)) != u"ok"_s);
        put(hw + u"/fan1_input"_s, "0");
        QVERIFY(code(claimBy(c)) != u"ok"_s);
        put(hw + u"/fan2_input"_s, "0");
        QCOMPARE(code(claimBy(c)), u"ok"_s);
        QCOMPARE(code(setFan(c, 0, 60)), u"ok"_s);
        QCOMPARE(file(u"pwm1"_s), 153);
        world();
        plugin(hpPlugin(R"("untested")"));
        Client u;
        QVERIFY(u.open(sock));
        QVERIFY(u.hello().value(u"ok"_s).toBool());
        QCOMPARE(code(claimBy(u)), u"not-trusted"_s);
        mark(boot - rootfiles::testingNs - 1);                     // older than 2 h
        QCOMPARE(code(claimBy(u)), u"not-trusted"_s);
        mark(boot - 1000, "00000000-0000-0000-0000-000000000000");   // another boot's
        QCOMPARE(code(claimBy(u)), u"not-trusted"_s);
        mark(boot + 1000);                                      // from the future
        QCOMPARE(code(claimBy(u)), u"not-trusted"_s);
        mark(boot - 1000);
        QFile::setPermissions(testing() + u"/HP/hp-wmi-fan"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::WriteOther);
        QCOMPARE(code(claimBy(u)), u"not-trusted"_s);           // others could have made it
        mark(boot - 1000);
        QFile::setPermissions(testing() + u"/HP/hp-wmi-fan"_s, QFile::ReadOwner | QFile::WriteOwner);
        QCOMPARE(code(claimBy(u)), u"ok"_s);
        QCOMPARE(code(setFan(u, 0, 60)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        // The 2 h end while the lease is held (boot time counts a suspend too): back to automatic, no more writes
        boot += rootfiles::testingNs;
        advance(1000);
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(code(setFan(u, 0, 60)), u"no-lease"_s);
    }
    // ---------- a broken config: nobody writes ----------
    void brokenConfig_data()
    {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<bool>("othersWrite");
        QTest::newRow("not JSON") << QByteArray("allow = 1000") << false;
        QTest::newRow("unknown field") << QByteArray("{\"allow\": [], \"limt\": 90}") << false;
        QTest::newRow("root allowed") << QByteArray("{\"allow\": [0]}") << false;
        QTest::newRow("limit text") << QByteArray("{\"allow\": [], \"limit\": \"90\"}") << false;
        QTest::newRow("others can change it") << QByteArray("{\"allow\": [1]}") << true;
    }
    void brokenConfig()
    {
        QFETCH(QByteArray, text);
        QFETCH(bool, othersWrite);
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        config(text.replace("[1]", "[" + QByteArray::number(::getuid()) + "]"));
        if (othersWrite) QFile::setPermissions(conf(), QFile::ReadOwner | QFile::WriteOwner | QFile::WriteOther);
        advance(1000);                                          // the next check: the lease ends, automatic
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(code(claimBy(*c)), u"bad-config"_s);
        QFile::remove(conf());
        QCOMPARE(code(claimBy(*c)), u"bad-config"_s);
    }
    void unsafePluginFile()
    {
        world();
        QFile::setPermissions(plugins() + u"/HP/hp-wmi-fan.plugin.json"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::WriteGroup);
        Client c;
        QVERIFY(c.open(sock));
        QVERIFY(c.hello().value(u"ok"_s).toBool());
        QCOMPARE(code(claimBy(c)), u"bad-config"_s);
        QFile::setPermissions(plugins() + u"/HP/hp-wmi-fan.plugin.json"_s, QFile::ReadOwner | QFile::WriteOwner);
        QFile::setPermissions(plugins() + u"/HP"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::WriteOther | QFile::ExeOther);
        QCOMPARE(code(claimBy(c)), u"bad-config"_s);            // a folder others can change
        QFile::setPermissions(plugins() + u"/HP"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QFile::link(plugins() + u"/HP/hp-wmi-fan.plugin.json"_s, plugins() + u"/HP/link.plugin.json"_s);
        QCOMPARE(code(c.call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, u"HP/link"_s }, { u"sha256"_s, QString::fromLatin1(sha()) } })), u"bad-config"_s);
        plugin(hpPlugin(R"("writeTested")"));                   // no testedBoards: not valid
        QCOMPARE(code(claimBy(c)), u"bad-config"_s);
    }

    // Files of another owner (as root: not root's) are never used; a link isn't either; an id can't leave the folder
    void filesMustBeTheHelpers()
    {
        world();
        HelperOptions o;
        o.paths.sysRoot = root();
        o.pluginDir = plugins();
        o.configFile = conf();
        o.testingDir = testing();
        o.heldDir = held();
        o.owner = ::getuid() + 1;                               // (everything here is this user's, not that one's)
        HelperServer other(o);
        other.sessionActive = [](uid_t) { return true; };
        const QString otherSock = root() + u"/other.sock"_s;
        QVERIFY(other.listenPath(otherSock));
        Client c;
        QVERIFY(c.open(otherSock));
        QVERIFY(c.hello().value(u"ok"_s).toBool());
        QCOMPARE(code(claimBy(c)), u"bad-config"_s);
        put(hw + u"/pwm1_enable"_s, "1");
        QVERIFY(other.handBackLeftManual().isEmpty());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        put(hw + u"/pwm1_enable"_s, "2");

        // A link to a valid file of the right id, from outside the folder
        QByteArray linked = hpPlugin();
        linked.replace("\"HP/hp-wmi-fan\"", "\"HP/linked\"");
        put(root() + u"/elsewhere/linked.plugin.json"_s, linked);
        QVERIFY(QFile::link(root() + u"/elsewhere/linked.plugin.json"_s, plugins() + u"/HP/linked.plugin.json"_s));
        Client l;
        QVERIFY(l.open(sock));
        QVERIFY(l.hello().value(u"ok"_s).toBool());
        const QString linkedSha = QString::fromLatin1(QCryptographicHash::hash(read(root() + u"/elsewhere/linked.plugin.json"_s) + "\n", QCryptographicHash::Sha256).toHex());
        QCOMPARE(code(l.call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, u"HP/linked"_s }, { u"sha256"_s, linkedSha } })), u"bad-config"_s);

        // An id that leaves the plugin folder, to a valid file
        QByteArray outside = hpPlugin();
        outside.replace("\"HP/hp-wmi-fan\"", "\"../outside/a\"");
        put(root() + u"/etc/outside/a.plugin.json"_s, outside);
        const QString outSha = QString::fromLatin1(QCryptographicHash::hash(read(root() + u"/etc/outside/a.plugin.json"_s) + "\n", QCryptographicHash::Sha256).toHex());
        QCOMPARE(code(l.call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, u"../outside/a"_s }, { u"sha256"_s, outSha } })), u"not-found"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }

    // ---------- writing ----------
    void writesByThePluginsRules()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QJsonObject a = setFan(*c, 0, 60);
        QCOMPARE(code(a), u"ok"_s);
        QCOMPARE(a.value(u"pwm"_s).toInt(), 153);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(file(u"pwm1"_s), 153);
        QCOMPARE(file(u"pwm2"_s), 153);                         // one mode file: the automatic fan runs with it
        QCOMPARE(code(setFan(*c, 1, 60, u"pwm1"_s)), u"bad-fan"_s);   // index and file must agree
        QCOMPARE(code(setFan(*c, 2, 60, u"pwm3"_s)), u"bad-fan"_s);
        QCOMPARE(code(setFan(*c, 0, 101)), u"bad-request"_s);
        advance(1000);
        QCOMPARE(setFan(*c, 1, 10).value(u"pwm"_s).toInt(), 108);   // never below minPercent (42 %)
        QCOMPARE(file(u"pwm2"_s), 108);
        QCOMPARE(code(c->call({ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } })), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // At most one write a second; newer speeds replace waiting ones; 100 % and auto go at once
    void oneWriteASecond()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        int immediate = 0;
        for (int i = 0; i < 100; ++i) {
            const QJsonObject a = setFan(*c, 0, 50 + i % 40);
            QCOMPARE(code(a), u"ok"_s);
            if (!a.value(u"pending"_s).toBool()) ++immediate;
        }
        QCOMPARE(immediate, 1);
        QCOMPARE(file(u"pwm1"_s), 128);                         // the first (50 %)
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), int(std::lround((50 + 99 % 40) * 2.55)));   // the last one, once
        QVERIFY(!setFan(*c, 0, 100).value(u"pending"_s).toBool());
        QCOMPARE(file(u"pwm1"_s), 255);
    }

    // ---------- the hard limit ----------
    void hardLimit()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        temp(94.9);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 128);
        temp(95.0);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 255);                         // 100 %
        QCOMPARE(c->call({ { u"op"_s, u"ping"_s } }).value(u"hot"_s).toBool(), true);
        QCOMPARE(code(setFan(*c, 0, 60)), u"hot"_s);
        QCOMPARE(code(setFan(*c, 0, 100)), u"ok"_s);
        temp(92.1);
        advance(1000);
        QCOMPARE(code(setFan(*c, 0, 60)), u"hot"_s);            // still within 3 °C
        temp(91.9);
        advance(1000);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 153);
        // No temperature for 15 s while a fan is set: 100 %
        QFile::remove(root() + u"/sys/class/hwmon/hwmon4/temp1_input"_s);
        const auto ping = [&] { QVERIFY(c->call({ { u"op"_s, u"ping"_s } }).value(u"ok"_s).toBool()); };
        ping();
        advance(7000);
        ping();
        advance(7000);
        ping();
        QCOMPARE(file(u"pwm1"_s), 153);
        advance(1100);
        QCOMPARE(file(u"pwm1"_s), 255);
        QVERIFY(h->hasLease());
        // Automatic fans aren't the helper's to speed up
        QCOMPARE(code(c->call({ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } })), u"ok"_s);
        temp(99);
        advance(2000);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // A temperature no running CPU has is none, by the same rule as solwindd's: one such read changes nothing, 15 s of it
    // is 100 %
    void implausibleTemperature()
    {
        for (const double bad : { 0.0, -40.0, 126.0 }) {
            world();
            auto c = holder();
            QVERIFY(c);
            const auto ping = [&] { QVERIFY(c->call({ { u"op"_s, u"ping"_s } }).value(u"ok"_s).toBool()); };
            QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
            temp(bad);
            advance(1000);
            QCOMPARE(file(u"pwm1"_s), 153);
            temp(70);
            advance(1000);
            QCOMPARE(file(u"pwm1"_s), 153);
            temp(bad);
            ping();
            advance(7000);
            ping();
            advance(7000);
            ping();
            QCOMPARE(file(u"pwm1"_s), 153);
            advance(2100);
            QCOMPARE(file(u"pwm1"_s), 255);
            temp(70);
            advance(1000);
            QCOMPARE(file(u"pwm1"_s), 153);
        }
    }
    // Once the hard limit lets go, the speed asked (a Fixed one, never sent again) is written again
    void backToTheAskedSpeed()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        QCOMPARE(code(setFan(*c, 1, 60, u"pwm2"_s)), u"ok"_s);
        temp(96);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 255);
        QCOMPARE(file(u"pwm2"_s), 255);
        temp(80);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 128);
        QCOMPARE(file(u"pwm2"_s), 153);
        // a restore that fails is tried again each second
        temp(96);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 255);
        QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner);
        temp(80);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 255);
        QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner | QFile::WriteOwner);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 128);
        // and 100 % asked while hot stays 100 %
        temp(96);
        advance(1000);
        QCOMPARE(code(setFan(*c, 0, 100)), u"ok"_s);
        temp(80);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 255);
        QCOMPARE(file(u"pwm2"_s), 153);
    }
    void limitAbove95Is95()
    {
        world();
        config("{\"allow\": [" + QByteArray::number(::getuid()) + "], \"limit\": 120}");
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        temp(96);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 255);
        // and lowered: 80
        world();
        config("{\"allow\": [" + QByteArray::number(::getuid()) + "], \"limit\": 80}");
        auto l = holder();
        QVERIFY(l);
        QCOMPARE(code(setFan(*l, 0, 50)), u"ok"_s);
        temp(81);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 255);
    }

    // ---------- the fans go back when the client goes ----------
    void leaseEnds_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("connection closed") << 0;
        QTest::newRow("no ping for 15 s") << 1;
        QTest::newRow("release") << 2;
    }
    void leaseEnds()
    {
        QFETCH(int, how);
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);             // fan 0 at a speed, fan 1 automatic (one mode file)
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        if (how == 0) {
            c->s.abort();
            for (int i = 0; i < 200 && h->hasLease(); ++i) QTest::qWait(5);
        } else if (how == 1) {
            advance(10000);
            QVERIFY(c->call({ { u"op"_s, u"ping"_s } }).value(u"ok"_s).toBool());
            advance(14900);
            QVERIFY(h->hasLease());                             // (pinged 14.9 s ago)
            advance(200);
        } else {
            QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        }
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // Another client may hold them now
        auto next = holder();
        QVERIFY(next);
    }
    void quittingHandsBack()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 1, 70)), u"ok"_s);
        h.reset();                                              // (SIGTERM ends the lease the same way)
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }

    // ---------- the driver loaded again ----------
    void driverMoved()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        // hwmon5 is another driver now, hp came back as hwmon7
        const QString moved = root() + u"/sys/class/hwmon/hwmon7"_s;
        QVERIFY(QDir().rename(hw, moved));
        put(hw + u"/name"_s, "nct6775");
        put(hw + u"/pwm1_enable"_s, "5");
        put(hw + u"/pwm1"_s, "7");
        advance(1000);
        QCOMPARE(code(setFan(*c, 0, 80)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 5);                    // the other driver's: untouched
        QCOMPARE(file(u"pwm1"_s), 7);
        QCOMPARE(read(moved + u"/pwm1"_s).toInt(), 204);
        QCOMPARE(read(moved + u"/pwm1_enable"_s).toInt(), 1);
    }

    // ---------- at start ----------
    void handBackAtStart()
    {
        world();
        put(hw + u"/pwm1_enable"_s, "1");                       // left by a helper that died
        QCOMPARE(h->handBackLeftManual(), QStringList{ hw + u"/pwm1_enable"_s });
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // A plugin that may not write never took the fans: a manual mode is another program's
        plugin(hpPlugin(R"("untested")"));
        put(hw + u"/pwm1_enable"_s, "1");
        QVERIFY(h->handBackLeftManual().isEmpty());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        // Without a lease the helper leaves a foreign manual mode alone, hot or not
        plugin(hpPlugin());
        temp(99);
        advance(3000);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
    }

    // The helper dies in the second its plugin's test ends (or hangs over it, or the laptop slept meanwhile): what it took goes
    // back all the same, whatever became of the plugin. By its own note, so another program's manual mode is left alone
    void handBackOfWhatItHad_data()
    {
        QTest::addColumn<std::function<void()>>("then");
        const QString file = u"/HP/hp-wmi-fan.plugin.json"_s;
        QTest::newRow("the test is over") << std::function<void()>([this] { boot += rootfiles::testingNs; });
        QTest::newRow("test off") << std::function<void()>([this] { QFile::remove(testing() + u"/HP/hp-wmi-fan"_s); });
        QTest::newRow("removed") << std::function<void()>([this, file] { QFile::remove(plugins() + file); });
        QTest::newRow("not valid any more") << std::function<void()>([this] { plugin("{"); });
        QTest::newRow("an unsafe board now") << std::function<void()>([this] { plugin(hpPlugin(R"("untested", "unsafeBoards": ["8BBD"])")); });
    }
    void handBackOfWhatItHad()
    {
        QFETCH(std::function<void()>, then);
        world();
        plugin(hpPlugin(R"("untested")"));
        mark(boot - 1000);
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        then();
        QCOMPARE(handedBackAfterADeath(), QStringList{ hw + u"/pwm1_enable"_s });
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // Once: later it is somebody else's
        put(hw + u"/pwm1_enable"_s, "1");
        QVERIFY(handedBackAfterADeath().isEmpty());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
    }
    // Noted from the lease until the fans are back, however that goes
    void notedWhileItHasThem()
    {
        const QByteArray json = hpPlugin(R"("untested")").replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"");
        world();
        put(hw + u"/fan1_input"_s, "0");
        plugin(json);
        mark(boot - 1000);
        QVERIFY(!noted());
        auto c = holder();
        QVERIFY(c);
        QVERIFY(noted());
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        // The hand-back fails: still noted, also for the one started after it, until it took
        QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        boot += rootfiles::testingNs;
        QVERIFY(handedBackAfterADeath().isEmpty());
        QVERIFY(noted());
        QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner | QFile::WriteOwner);
        advance(1100);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(!noted());
        // At 100 % because they stood still on automatic: nobody holds them, but it does
        temp(90);
        advance(7000);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QVERIFY(noted());
        QCOMPARE(handedBackAfterADeath(), QStringList{ hw + u"/pwm1_enable"_s });
        put(hw + u"/pwm1_enable"_s, "1");
        temp(50);
        advance(1100);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(!noted());
        // The driver isn't there when the next one starts: once it is back
        noteTaken(json);
        QVERIFY(QDir().rename(hw, root() + u"/away"_s));
        h->handBackLeftManual();
        advance(3000);
        QVERIFY(noted());
        put(root() + u"/away/pwm1_enable"_s, "1");
        QVERIFY(QDir().rename(root() + u"/away"_s, hw));
        advance(1100);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(!noted());
        // A note others could have written isn't believed
        noteTaken(json);
        QFile::setPermissions(held() + u"/HP/hp-wmi-fan.plugin.json"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::WriteOther);
        put(hw + u"/pwm1_enable"_s, "1");
        QVERIFY(handedBackAfterADeath().isEmpty());
        QCOMPARE(file(u"pwm1_enable"_s), 1);
    }

    // The helper died, --hand-back gave the fans back (a process of its own) and the next helper starts: it goes on watching
    // them, although the plugin may not write any more, and only that
    void watchedByTheNextHelper()
    {
        const QByteArray json = hpPlugin(R"("untested")").replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"");
        const auto diedWithTheFans = [&] {
            world();
            put(hw + u"/fan1_input"_s, "0");
            plugin(json);
            mark(boot - 1000);
            auto c = holder();
            QVERIFY(c);
            QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
            boot += rootfiles::testingNs;
            QCOMPARE(handedBackAfterADeath(), QStringList{ hw + u"/pwm1_enable"_s });
            QVERIFY(watched());
        };
        const auto next = [&] {
            HelperOptions o = adminOptions();
            o.paths.nbfcRoot = root();
            auto n = std::make_unique<HelperServer>(o);
            n->now = [this] { return t; };
            n->boottime = [this] { return boot; };
            return n;
        };
        const auto pass = [&](HelperServer &n, int seconds) {
            for (int s = 0; s < seconds; ++s) { t += 1000; boot += 1'000'000'000; n.tick(); }
        };
        // They stand still in the heat: 100 %, until it is cooler
        diedWithTheFans();
        temp(90);
        auto n = next();
        QVERIFY(n->handBackLeftManual().isEmpty());
        pass(*n, 7);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(file(u"pwm1"_s), 255);
        QVERIFY(noted());
        temp(50);
        pass(*n, 2);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(watched());
        // For its time and no longer, from the hand-back on, and then nothing of it is left
        diedWithTheFans();
        boot += 100'000'000'000;
        n = next();
        n->handBackLeftManual();
        pass(*n, 81);
        QVERIFY(!watched() && !QFile::exists(held() + u"/HP/hp-wmi-fan.plugin.json"_s));
        temp(90);
        pass(*n, 10);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // Manual by then is another program's: neither within that time nor after it
        for (const qint64 later : { 1, 200 }) {
            diedWithTheFans();
            put(hw + u"/pwm1_enable"_s, "1");
            put(hw + u"/pwm1"_s, "99");
            put(hw + u"/fan1_input"_s, "2000");
            boot += later * 1'000'000'000;
            n = next();
            QVERIFY(n->handBackLeftManual().isEmpty());
            pass(*n, 5);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            QCOMPARE(file(u"pwm1"_s), 99);
            QCOMPARE(watched(), later == 1);
        }
        // Nor by a mark others could have made
        diedWithTheFans();
        QFile::setPermissions(held() + u"/HP/hp-wmi-fan.watched"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::WriteOther);
        temp(90);
        n = next();
        n->handBackLeftManual();
        pass(*n, 10);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(!watched());
    }
    // The same with the program itself, twice, and the clocks of this computer
    void watchedByTheNextProgram()
    {
        const QByteArray json = hpPlugin(R"("untested")").replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"");
        world();
        put(hw + u"/fan1_input"_s, "0");
        plugin(json);
        mark(boot - 1000);
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        // (what one killed at this moment leaves)
        const QByteArray noted = read(held() + u"/HP/hp-wmi-fan.plugin.json"_s);
        QVERIFY(!noted.isEmpty());
        h.reset();
        noteTaken(noted);
        put(hw + u"/pwm1_enable"_s, "1");
        QVERIFY(QFile::remove(testing() + u"/HP/hp-wmi-fan"_s));
        temp(90);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(u"SOLWIND_SYS"_s, root());
        env.insert(u"SOLWIND_NBFC_ROOT"_s, root());
        env.insert(u"SOLWIND_HELPER_PLUGINS"_s, plugins());
        env.insert(u"SOLWIND_HELPER_CONFIG"_s, conf());
        env.insert(u"SOLWIND_HELPER_TESTING"_s, testing());
        env.insert(u"SOLWIND_HELPER_HELD"_s, held());
        env.insert(u"SOLWIND_HELPER_SOCKET"_s, root() + u"/next.sock"_s);
        QProcess handBack, next;
        handBack.setProcessEnvironment(env);
        handBack.start(QStringLiteral(HELPER_BIN), { u"--hand-back"_s });
        QVERIFY(handBack.waitForFinished(5000));
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        next.setProcessEnvironment(env);
        next.start(QStringLiteral(HELPER_BIN), QStringList());
        QVERIFY(next.waitForStarted());
        QTRY_COMPARE_WITH_TIMEOUT(file(u"pwm1"_s), 255, 12000);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        next.terminate();
        QVERIFY(next.waitForFinished(5000));
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }

    // A hand-back at start that fails is tried again every second: nothing else would
    void handBackAtStartFails()
    {
        world();
        const QString mode = hw + u"/pwm1_enable"_s;
        QVERIFY(QFile::remove(mode) && QDir().mkpath(mode));     // (opening it for writing fails)
        QVERIFY(h->handBackLeftManual().isEmpty());
        advance(2000);
        QVERIFY(QDir().rmdir(mode));
        put(mode, "1");
        advance(1100);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // A driver whose mode file can only be written (dell_smm: the BIOS has no command that tells it): a helper that died
    // may have left it on manual, and nothing says so. Automatic is written then; never for a plugin that may not write
    void handBackOfAWriteOnlyMode()
    {
        world();
        const QString mode = hw + u"/pwm1_enable"_s;
        const auto left = [&] {
            QVERIFY(QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner));
            put(mode, "1");
            QVERIFY(QFile::setPermissions(mode, QFile::WriteOwner));
        };
        const auto now = [&] {
            [&] { QVERIFY(QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner)); }();
            return file(u"pwm1_enable"_s);
        };
        left();
        QCOMPARE(h->handBackLeftManual(), QStringList{ mode });
        QCOMPARE(now(), 2);
        left();
        plugin(hpPlugin(R"("untested")"));
        QVERIFY(h->handBackLeftManual().isEmpty());
        QCOMPARE(now(), 1);
        // With a lease: manual, the speed, and back
        plugin(hpPlugin());
        QVERIFY(QFile::setPermissions(mode, QFile::WriteOwner));
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        QCOMPARE(now(), 1);
        QCOMPARE(file(u"pwm1"_s), 153);
        QVERIFY(QFile::setPermissions(mode, QFile::WriteOwner));
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        QCOMPARE(now(), 2);
    }

    // Some HP boards' "automatic" stops the fans for up to two minutes, however hot it gets: seen, and 100 % until it is cool
    void standingStillOnAutomatic()
    {
        const QByteArray json = hpPlugin().replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"")
                                          .replace("\"pwm\": \"pwm2\"", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\"");
        const auto start = [&](const char *rpm) {
            world();
            put(hw + u"/fan1_input"_s, rpm);
            put(hw + u"/fan2_input"_s, rpm);
            plugin(json);
            auto c = holder();
            if (c && code(setFan(*c, 0, 60)) != u"ok"_s) c.reset();
            return c;
        };
        const auto full = [&] { return file(u"pwm1_enable"_s) == 1 && file(u"pwm1"_s) == 255 && file(u"pwm2"_s) == 255; };
        const auto automatic = [&] { return file(u"pwm1_enable"_s) == 2; };
        // Nobody holds the fans any more (quit, crash)
        auto c = start("0");
        QVERIFY(c);
        temp(88);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        QVERIFY(automatic());
        advance(4000);
        QVERIFY(automatic());                                     // (fans need a moment to start)
        advance(2000);
        QVERIFY(full());
        temp(65);
        advance(5000);
        QVERIFY(full());                                          // (it would only get hot again)
        temp(59);
        advance(1100);
        QVERIFY(automatic());
        temp(50);
        advance(181000);
        QVERIFY(automatic());
        QVERIFY(!h->hasLease());
        temp(95);                                                 // three minutes later the fans are the firmware's alone
        advance(20000);
        QVERIFY(automatic());
        // They turn, or it isn't hot: nothing
        for (const auto &[rpm, celsius] : { std::pair{ "1800", 95.0 }, std::pair{ "0", 72.0 } }) {
            c = start(rpm);
            QVERIFY(c);
            QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
            temp(celsius);
            advance(30000);
            QVERIFY(automatic());
        }
        // Held, all on automatic (the Auto profile chosen under load): the same, and automatic is refused until it is cool
        c = start("0");
        QVERIFY(c);
        const QJsonObject toAuto{ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } }, ping{ { u"op"_s, u"ping"_s } };
        QCOMPARE(code(c->call(toAuto)), u"ok"_s);
        temp(90);
        for (int i = 0; i < 12; ++i) { advance(1000); QCOMPARE(code(c->call(ping)), u"ok"_s); }
        QVERIFY(full());
        QCOMPARE(code(c->call(toAuto)), u"hot"_s);
        QCOMPARE(code(setFan(*c, 0, 50)), u"hot"_s);
        // Its client goes meanwhile: they stay at 100 %, and the next one takes that over
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        QVERIFY(full());
        auto next = holder();
        QVERIFY(next);
        advance(1000);
        QVERIFY(full());
        temp(55);
        advance(1100);
        QVERIFY(automatic());
        QCOMPARE(code(next->call(toAuto)), u"ok"_s);
        // The helper stops while they are at 100 %: back to the firmware, nobody could do it later
        c = start("0");
        QVERIFY(c);
        temp(90);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        advance(12000);
        QVERIFY(full());
        h.reset();
        QVERIFY(automatic());
    }

    // A client that asks for automatic again and again, or lets go and claims again, doesn't start those seconds over
    void standingStillAskedAgain()
    {
        const QByteArray json = hpPlugin().replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"");
        for (const bool claims : { false, true }) {
            world();
            put(hw + u"/fan1_input"_s, "0");
            plugin(json);
            auto c = holder();
            QVERIFY(c);
            const QJsonObject toAuto{ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } };
            QCOMPARE(code(c->call(toAuto)), u"ok"_s);
            temp(90);
            int s = 0;
            for (; s < 12 && file(u"pwm1_enable"_s) == 2; ++s) {
                advance(1000);
                if (claims) {
                    c->call({ { u"op"_s, u"release"_s } });
                    if (file(u"pwm1_enable"_s) == 2) claimBy(*c);
                }
                c->call(toAuto);
            }
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            QCOMPARE(file(u"pwm1"_s), 255);
            QVERIFY2(s >= 5 && s <= 7, qPrintable(QString::number(s)));
        }
        // A new standstill has its own: they turned at a speed in between
        world();
        put(hw + u"/fan1_input"_s, "0");
        plugin(json);
        auto c = holder();
        QVERIFY(c);
        const QJsonObject toAuto{ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } };
        QCOMPARE(code(c->call(toAuto)), u"ok"_s);
        temp(90);
        advance(3000);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        put(hw + u"/fan1_input"_s, "2000");
        for (int i = 0; i < 5; ++i) { advance(1000); c->call({ { u"op"_s, u"ping"_s } }); }
        put(hw + u"/fan1_input"_s, "0");
        QCOMPARE(code(c->call(toAuto)), u"ok"_s);
        advance(4000);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        advance(3000);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
    }

    // What a real laptop did (8BBD, 2026-12-27): solwindd quit, a load that grew, the fans at 0 RPM on automatic. CPU each
    // second. Without this they stood still until 93 °C, where the trial was cut off
    void standingStillAsMeasured()
    {
        const QByteArray json = hpPlugin().replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"");
        world();
        put(hw + u"/fan1_input"_s, "0");
        plugin(json);
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        double hottest = 0;
        for (double cpu : { 54, 64, 63, 63, 64, 66, 66, 66, 68, 71, 68, 68, 68, 74, 71, 72, 77, 78, 75, 79, 79, 81, 76, 80, 81, 82, 79, 87, 82, 85, 87, 87, 84, 87, 87, 83, 88, 85, 89, 89, 90, 90, 93 }) {
            temp(cpu);
            advance(1000);
            if (file(u"pwm1_enable"_s) == 1) break;
            hottest = std::max(hottest, cpu);
        }
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(file(u"pwm1"_s), 255);
        QVERIFY2(hottest <= 82, qPrintable(QString::number(hottest)));
    }
    // NBFC is started while they are at 100 % for that: they still go back as soon as it is cooler, held or not. Not before:
    // on automatic they stood still
    void standingStillAndNbfcStarts()
    {
        const QByteArray json = hpPlugin().replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"");
        const QJsonObject ping{ { u"op"_s, u"ping"_s } };
        for (bool held : { false, true }) {
            world();
            put(hw + u"/fan1_input"_s, "0");
            plugin(json);
            auto c = holder();
            QVERIFY(c);
            QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
            QCOMPARE(code(c->call({ { u"op"_s, held ? u"auto"_s : u"release"_s }, { u"fan"_s, -1 } })), u"ok"_s);
            temp(90);
            advance(12000);
            QCOMPARE(file(u"pwm1"_s), 255);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid()));
            for (int i = 0; i < 20; ++i) { advance(1000); if (held) c->call(ping); }
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            temp(55);
            for (int i = 0; i < 3; ++i) { advance(1000); if (held) c->call(ping); }
            QCOMPARE(file(u"pwm1_enable"_s), 2);
        }
    }
    // The driver loaded again comes back as another hwmon<n>: watched there, held or not
    void standingStillAfterAReload()
    {
        const QByteArray json = hpPlugin().replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"");
        for (bool held : { false, true }) {
            world();
            put(hw + u"/fan1_input"_s, "0");
            plugin(json);
            auto c = holder();
            QVERIFY(c);
            QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
            QCOMPARE(code(c->call({ { u"op"_s, held ? u"auto"_s : u"release"_s }, { u"fan"_s, -1 } })), u"ok"_s);
            const QString other = root() + u"/sys/class/hwmon/hwmon8"_s;
            QVERIFY(QDir().rename(hw, other));
            hw = other;
            temp(90);
            advance(12000);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            QCOMPARE(file(u"pwm1"_s), 255);
        }
    }
    // Started, it watches the fans a helper that died may have given back a moment ago; where nobody may write, none did
    void watchedFromTheStart()
    {
        const QByteArray json = hpPlugin().replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"");
        for (const auto &[conf, watched] : { std::pair{ "", true }, std::pair{ "{\"allow\": []}", false }, std::pair{ "{broken", false } }) {
            world();
            put(hw + u"/fan1_input"_s, "0");
            plugin(json);
            if (*conf) config(conf);
            h->handBackLeftManual();
            temp(90);
            advance(12000);
            QCOMPARE(file(u"pwm1_enable"_s), watched ? 1 : 2);
        }
    }

    // Fans without a pwm<N>, through the helper: an RPM target (0 = automatic) and a firmware curve
    void rpmTarget()
    {
        world();
        put(hw + u"/name"_s, "lenovo_wmi_other");
        put(hw + u"/fan1_target"_s, "2500");                   // left by a helper that died
        put(hw + u"/fan1_min"_s, "1600");
        put(hw + u"/fan1_max"_s, "5200");
        plugin(R"({ "solwind": 1, "id": "HP/hp-wmi-fan", "kind": "fan", "version": "1", "fan": { "trust": "writeTested",
            "testedBoards": ["8BBD"], "hwmon": { "name": "lenovo_wmi_other" }, "zeroIsAutomatic": true, "minPercent": 0,
            "fans": [ { "name": "Fan 1", "pwm": "fan1_target" } ] } })");
        QCOMPARE(h->handBackLeftManual(), QStringList{ hw + u"/fan1_target"_s });
        QCOMPARE(file(u"fan1_target"_s), 0);
        auto c = holder();
        QVERIFY(c);
        const QJsonObject a = setFan(*c, 0, 60, u"fan1_target"_s);
        QCOMPARE(code(a), u"ok"_s);
        QCOMPARE(a.value(u"pwm"_s).toInt(), 3120);
        QCOMPARE(file(u"fan1_target"_s), 3120);
        temp(96);                                               // the helper's own limit: the driver's top speed
        advance(1000);
        QCOMPARE(file(u"fan1_target"_s), 5200);
        advance(15000);                                         // no ping: handed back
        QCOMPARE(file(u"fan1_target"_s), 0);
        // the driver loaded again as another hwmon<n>: its speeds are read there, from the first command on
        temp(50);
        auto c2 = holder();
        QVERIFY(c2);
        QVERIFY(QDir().rename(hw, root() + u"/sys/class/hwmon/hwmon7"_s));
        hw = root() + u"/sys/class/hwmon/hwmon7"_s;
        put(hw + u"/fan1_max"_s, "4000");
        QCOMPARE(code(setFan(*c2, 0, 50, u"fan1_target"_s)), u"ok"_s);
        QCOMPARE(file(u"fan1_target"_s), 2000);
        QCOMPARE(code(c2->call({ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } })), u"ok"_s);
        // the driver doesn't tell its top speed: refused, nothing is written
        put(hw + u"/fan1_max"_s, "x");
        QCOMPARE(code(setFan(*c2, 0, 60, u"fan1_target"_s)), u"write-failed"_s);
        QCOMPARE(file(u"fan1_target"_s), 0);
    }
    void firmwareCurve()
    {
        world();
        put(hw + u"/name"_s, "asus_custom_fan_curve");
        for (int k = 1; k <= 8; ++k) put(hw + u"/pwm1_auto_point%1_pwm"_s.arg(k), QByteArray::number(20 * k));
        plugin(R"({ "solwind": 1, "id": "HP/hp-wmi-fan", "kind": "fan", "version": "1", "fan": { "trust": "writeTested",
            "testedBoards": ["8BBD"], "hwmon": { "name": "asus_custom_fan_curve" }, "minPercent": 20,
            "mode": { "file": "pwm{n}_enable", "manual": 1, "auto": 2, "reset": 3 },
            "fans": [ { "name": "CPU Fan", "pwm": "pwm1_auto_point{p}_pwm" } ] } })");
        // (the driver says automatic while points wait for the switch: no proof that the last curve is gone)
        QCOMPARE(h->handBackLeftManual(), QStringList{ hw + u"/pwm1_enable"_s });
        QCOMPARE(file(u"pwm1_enable"_s), 3);
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60, u"pwm1_auto_point{p}_pwm"_s)), u"ok"_s);
        QCOMPARE(file(u"pwm1_auto_point1_pwm"_s), 153);
        QCOMPARE(file(u"pwm1_auto_point8_pwm"_s), 153);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 3);
    }

    // ---------- status, idle connections ----------
    void statusAndIdle()
    {
        world();
        Client watcher;
        QVERIFY(watcher.open(sock));
        QVERIFY(watcher.hello().value(u"ok"_s).toBool());
        QVERIFY(watcher.call({ { u"op"_s, u"status"_s } }).value(u"lease"_s).isNull());
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        const QJsonObject lease = watcher.call({ { u"op"_s, u"status"_s } }).value(u"lease"_s).toObject();
        QCOMPARE(lease.value(u"uid"_s).toInteger(), qint64(::getuid()));
        QCOMPARE(lease.value(u"pid"_s).toInteger(), qint64(::getpid()));
        QCOMPARE(lease.value(u"plugin"_s).toString(), u"HP/hp-wmi-fan"_s);
        QCOMPARE(lease.value(u"written"_s).toArray(), (QJsonArray{ 153, 153 }));
        // Not allowed (here: the list emptied, before the next check ends the lease): only whether they are held
        h->tick();                                                  // (the check is done for this second)
        config("{\"allow\": []}");
        QCOMPARE(watcher.call({ { u"op"_s, u"status"_s } }).value(u"lease"_s), QJsonValue(true));
        config("{\"allow\": [" + QByteArray::number(::getuid()) + "]}");
        // A connection without the lease that says nothing for a minute is closed; the holder isn't
        for (int i = 0; i < 5; ++i) { advance(14000); QVERIFY(c->call({ { u"op"_s, u"ping"_s } }).value(u"ok"_s).toBool()); }
        waitClosed(watcher);
        QCOMPARE(watcher.s.state(), QLocalSocket::UnconnectedState);
        QVERIFY(h->hasLease());
    }

    // ---------- after the review ----------
    // A hand-back write that fails is tried again every second until it takes (the helper keeps running: ExecStopPost
    // wouldn't); a new lease of the same fans takes over
    void handBackRetried()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        const QString mode = hw + u"/pwm1_enable"_s;
        QFile::setPermissions(mode, QFile::ReadOwner);              // (as the driver refusing the write)
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        advance(3000);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner);
        advance(1100);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // again, and this time a new lease comes first: the retry stops, the new lease's speed stays
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        QFile::setPermissions(mode, QFile::ReadOwner);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner);
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        QCOMPARE(code(setFan(*c, 0, 70)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        advance(1100);                                          // (a retry left running would put it on auto now)
        QCOMPARE(file(u"pwm1_enable"_s), 1);
    }
    // The hand-back still fails when the next lease comes: it goes on under that lease, until it took or the lease wrote
    // a speed of its own (a client whose fans are on Auto writes nothing)
    void handBackRetriedUnderANewLease()
    {
        for (const bool speed : { false, true }) {
            world();
            auto c = holder();
            QVERIFY(c);
            QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
            const QString mode = hw + u"/pwm1_enable"_s;
            QFile::setPermissions(mode, QFile::ReadOwner);
            QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
            QCOMPARE(code(claimBy(*c)), u"ok"_s);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner);
            if (speed) QCOMPARE(code(setFan(*c, 0, 70)), u"ok"_s);
            advance(1100);
            QVERIFY(h->hasLease());
            QCOMPARE(file(u"pwm1_enable"_s), speed ? 1 : 2);
            if (speed) continue;
            // (over: the lease's speeds are its own again)
            QCOMPARE(code(setFan(*c, 0, 70)), u"ok"_s);
            advance(3000);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
        }
    }
    // A curve plugin whose fans have a mode file each: a hand-back that got only as far as "automatic" (the factory curve
    // didn't come back) isn't taken for done because the next lease writes another fan's speed
    void handBackOfACurveUnderANewLease()
    {
        world();
        for (int n = 1; n <= 2; ++n) {
            put(hw + u"/pwm%1_enable"_s.arg(n), "2");
            for (int k = 1; k <= 2; ++k) put(hw + u"/pwm%1_auto_point%2_pwm"_s.arg(n).arg(k), "20");
        }
        plugin(R"({ "solwind": 1, "id": "HP/hp-wmi-fan", "kind": "fan", "version": "1", "fan": { "trust": "writeTested",
            "testedBoards": ["8BBD"], "hwmon": { "name": "hp" }, "mode": { "file": "pwm{n}_enable", "manual": 1, "auto": 2, "reset": 3 },
            "fans": [ { "name": "CPU Fan", "pwm": "pwm1_auto_point{p}_pwm" }, { "name": "GPU Fan", "pwm": "pwm2_auto_point{p}_pwm" } ],
            "minPercent": 42 } })");
        const auto speed = [](Client &c, int fan, int pct) { return setFan(c, fan, pct, u"pwm%1_auto_point{p}_pwm"_s.arg(fan + 1)); };
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(speed(*c, 1, 60)), u"ok"_s);
        const QString mode = hw + u"/pwm2_enable"_s;
        QFile::setPermissions(mode, QFile::ReadOwner);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner);
        put(mode, "2");                                        // (the last write of the three took: "automatic")
        QFile::setPermissions(mode, QFile::ReadOwner);
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner);
        QCOMPARE(code(speed(*c, 0, 70)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(file(u"pwm2_enable"_s), 3);                   // (the whole way back: reset is what it ends with)
    }
    // It sleeps until something is due, and forever while nobody is connected and nothing is left to hand back
    void sleepsUntilSomethingIsDue()
    {
        world();
        QVERIFY(!h->dueIn());
        auto c = std::make_unique<Client>();
        QVERIFY(c->open(sock));
        QVERIFY(c->hello().value(u"ok"_s).toBool());
        QCOMPARE(h->dueIn(), std::optional<qint64>(60000));         // (a silent connection is closed then)
        const qint64 claimed = t;
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        advance(100);
        QCOMPARE(h->dueIn(), std::optional<qint64>(1000));          // the lease: its files, once a second
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        t += 600;
        QCOMPARE(h->dueIn(), std::optional<qint64>(400));
        QCOMPARE(code(setFan(*c, 0, 70)), u"ok"_s);                 // (waits: at most one write a second)
        t += 390;
        h->tick();
        QCOMPARE(file(u"pwm1"_s), 153);
        QCOMPARE(h->dueIn(), std::optional<qint64>(10));
        // Without a ping: the end of the lease, 15 s after the claim, and not a second later
        while (h->hasLease()) { t += std::max<qint64>(1, *h->dueIn()); h->tick(); }
        QCOMPARE(t, claimed + 15000);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        c.reset();
        QTRY_VERIFY(!h->dueIn());
        // A hand-back that failed keeps it awake until it took
        c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner);
        c.reset();
        QTRY_VERIFY(!h->hasLease());
        QVERIFY(h->dueIn() && *h->dueIn() <= 1000);
        QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner | QFile::WriteOwner);
        advance(1100);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(!h->dueIn());
    }
    // The same by its own timer, on the real clock: a speed that has to wait is written a second after the last one
    void waitingSpeedByItsOwnTimer()
    {
        world();
        QElapsedTimer real;
        real.start();
        h->now = [&] { return real.elapsed(); };
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        QCOMPARE(code(setFan(*c, 0, 70)), u"ok"_s);
        QCOMPARE(file(u"pwm1"_s), 153);
        QTRY_COMPARE_WITH_TIMEOUT(file(u"pwm1"_s), 179, 1500);
        QVERIFY(h->hasLease());
    }
    // Requests of anyone (hello and status need no permission) don't put the lease's own work off: the waiting speed, the
    // temperature limit and the end of the lease come at their time while another connection never stops asking
    void requestsDontPutTheTimerOff()
    {
        world();
        QElapsedTimer real;
        real.start();
        int speedup = 1;
        h->now = [&] { return real.elapsed() * speedup; };
        auto c = holder();
        QVERIFY(c);
        Client other;
        QVERIFY(other.open(sock));
        QVERIFY(other.hello().value(u"ok"_s).toBool());
        const auto asking = [&](int ms, const std::function<bool()> &until) {
            for (QElapsedTimer e; !until();) {
                if (!e.isValid()) e.start();
                if (e.elapsed() > ms) return false;
                other.call({ { u"op"_s, u"status"_s } });
            }
            return true;
        };
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        QCOMPARE(code(setFan(*c, 0, 70)), u"ok"_s);
        QVERIFY(asking(1500, [&] { return file(u"pwm1"_s) == 179; }));
        temp(96);
        QVERIFY(asking(1500, [&] { return file(u"pwm1"_s) == 255; }));
        temp(50);
        speedup = 20;                                           // (15 s without a ping, in a second or so)
        QVERIFY(asking(3000, [&] { return !h->hasLease(); }));
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // At the hard limit a 100 % that fails is written again each second
    void hotWriteRetried()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner);
        temp(96);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 128);
        QCOMPARE(file(u"pwm1_enable"_s), 2);                    // (meanwhile the firmware has them, not the old speed)
        QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner | QFile::WriteOwner);
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 255);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QVERIFY(h->hasLease());
    }
    // The same with nobody holding them: they stood still on automatic, and the 100 % can't be written
    void restingWriteRetried()
    {
        world();
        put(hw + u"/fan1_input"_s, "0");
        plugin(hpPlugin().replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\""));
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner);
        temp(90);
        advance(8000);
        QCOMPARE(file(u"pwm1"_s), 128);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner | QFile::WriteOwner);
        advance(7000);
        QCOMPARE(file(u"pwm1"_s), 255);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QVERIFY(noted());
    }
    // One fan whose writes fail doesn't keep the others from their speed (each has its mode file)
    void oneFanFails()
    {
        world();
        plugin(hpPlugin().replace("pwm1_enable", "pwm{n}_enable"));
        put(hw + u"/pwm2_enable"_s, "2");
        auto c = holder();
        QVERIFY(c);
        for (int fan : { 0, 1 }) QCOMPARE(code(setFan(*c, fan, 50)), u"ok"_s);
        advance(1000);
        QCOMPARE(file(u"pwm2"_s), 128);
        QVERIFY(QFile::remove(hw + u"/pwm1"_s) && QDir().mkpath(hw + u"/pwm1"_s));     // (opening it for writing fails)
        QCOMPARE(code(setFan(*c, 0, 100)), u"write-failed"_s);
        QCOMPARE(code(setFan(*c, 1, 100)), u"write-failed"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(file(u"pwm2_enable"_s), 1);
        QCOMPARE(file(u"pwm2"_s), 255);
    }
    // Nor in the heat, held by a client or not: the others are at 100 % and stay there every second, the one that fails is on
    // automatic and tried again, and all go back once it is cooler
    void oneFanFailsInTheHeat_data()
    {
        QTest::addColumn<bool>("held");
        QTest::addColumn<int>("bad");
        for (int bad : { 1, 2 }) {
            QTest::addRow("held, fan %d", bad) << true << bad;
            QTest::addRow("nobody holds them, fan %d", bad) << false << bad;
        }
    }
    void oneFanFailsInTheHeat()
    {
        QFETCH(bool, held);
        QFETCH(int, bad);
        world();
        for (const char *f : { "/fan1_input", "/fan2_input" }) put(hw + QLatin1String(f), "0");
        plugin(hpPlugin().replace("pwm1_enable", "pwm{n}_enable").replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"")
                   .replace("\"pwm\": \"pwm2\"", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\""));
        put(hw + u"/pwm2_enable"_s, "2");
        auto c = holder();
        QVERIFY(c);
        for (int fan : { 0, 1 }) QCOMPARE(code(setFan(*c, fan, 50)), u"ok"_s);
        advance(1000);
        if (!held) QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        const auto pwm = [](int n) { return u"pwm%1"_s.arg(n); };
        const auto mode = [](int n) { return u"pwm%1_enable"_s.arg(n); };
        const int good = 3 - bad;
        QVERIFY(QFile::remove(hw + u'/' + pwm(bad)) && QDir().mkpath(hw + u'/' + pwm(bad)));     // (opening it for writing fails)
        temp(96);
        advance(8000);
        for (int s = 0; s < 4; ++s) {
            QCOMPARE(file(pwm(good)), 255);
            QCOMPARE(file(mode(good)), 1);
            QCOMPARE(file(mode(bad)), 2);
            if (s == 1) put(hw + (good == 1 ? u"/fan1_input"_s : u"/fan2_input"_s), "5000");
            advance(1000);
        }
        QVERIFY(QDir().rmdir(hw + u'/' + pwm(bad)));
        put(hw + u'/' + pwm(bad), "128");
        advance(1000);
        QCOMPARE(file(pwm(bad)), 255);
        QCOMPARE(file(mode(bad)), 1);
        temp(50);
        if (held) QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        advance(1000);
        QCOMPARE(file(mode(1)), 2);
        QCOMPARE(file(mode(2)), 2);
        QVERIFY(!noted());
    }
    // ... and still when a client claims them meanwhile
    void oneFanFailsInTheHeatUnderANewLease()
    {
        world();
        put(hw + u"/fan1_input"_s, "0");
        put(hw + u"/pwm2_enable"_s, "2");
        plugin(hpPlugin().replace("pwm1_enable", "pwm{n}_enable").replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\""));
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        driverTakes = [this](const QString &f, const QByteArray &) { return f != hw + u"/pwm1"_s; };
        temp(90);
        advance(8000);
        QCOMPARE(file(u"pwm2"_s), 255);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        advance(2000);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        driverTakes = nullptr;
        advance(1000);
        QCOMPARE(file(u"pwm1"_s), 255);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(file(u"pwm2"_s), 255);
        temp(50);
        advance(1000);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(file(u"pwm2_enable"_s), 2);
    }
    // "Automatic" fails under a lease: tried again each second, and until it takes that fan isn't taken for one on automatic:
    // it runs as before, so the limit is for it too
    void automaticFails_data()
    {
        QTest::addColumn<bool>("newLease");                     // the hand-back of the lease before failed, and one is there again
        QTest::addColumn<bool>("other");                        // the other fan keeps its speed
        QTest::addColumn<QByteArray>("reads");
        for (const char *reads : { "2", "1" }) {
            const auto row = [&](const char *name) -> QTestData & { return QTest::addRow("%s, reads %s", name, reads); };
            row("asked by the client") << false << false << QByteArray(reads);
            row("one of two") << false << true << QByteArray(reads);
            row("left by the lease before") << true << false << QByteArray(reads);
        }
    }
    void automaticFails()
    {
        QFETCH(bool, newLease);
        QFETCH(bool, other);
        QFETCH(QByteArray, reads);
        for (const bool heat : { false, true }) {
            world();
            put(hw + u"/pwm2_enable"_s, "2");
            plugin(hpPlugin().replace("pwm1_enable", "pwm{n}_enable"));
            auto c = holder();
            QVERIFY(c);
            QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
            if (other) QCOMPARE(code(setFan(*c, 1, 60)), u"ok"_s);
            advance(1000);
            refuseAutomatic(reads);
            if (newLease) {
                QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
                QCOMPARE(code(claimBy(*c)), u"ok"_s);
            } else {
                QCOMPARE(code(c->call({ { u"op"_s, u"auto"_s }, { u"fan"_s, 0 }, { u"pwm"_s, u"pwm1"_s } })), u"write-failed"_s);
            }
            advance(2000);
            QCOMPARE(file(u"pwm1_enable"_s), reads.toInt());
            QCOMPARE(file(u"pwm1"_s), 128);
            if (heat) {
                temp(96);
                advance(1000);
                QCOMPARE(file(u"pwm1"_s), 255);
                QCOMPARE(file(u"pwm1_enable"_s), 1);
                temp(80);
                advance(2000);
            }
            refused = false;
            autos = 0;
            advance(3000);
            QVERIFY(h->hasLease());
            QCOMPARE(file(u"pwm1_enable"_s), 2);
            QCOMPARE(autos, 1);
            QCOMPARE(file(u"pwm2_enable"_s), other ? 1 : 2);
            if (other) QCOMPARE(file(u"pwm2"_s), 153);
            // (over: nothing is written there any more)
            put(hw + u"/pwm1_enable"_s, "1");
            advance(3000);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
        }
    }
    // One mode file for both (the Victus): the same, and automatic that took isn't written again when a client asks for it again
    void automaticOnce()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        const QJsonObject toAuto{ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } };
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        refuseAutomatic("2");
        QCOMPARE(code(c->call(toAuto)), u"write-failed"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(code(c->call(toAuto)), u"write-failed"_s);
        // (a speed: manual first, or hp-wmi doesn't take it)
        QCOMPARE(code(setFan(*c, 0, 100)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(code(c->call(toAuto)), u"write-failed"_s);
        refused = false;
        autos = 0;
        QCOMPARE(code(c->call(toAuto)), u"ok"_s);
        QCOMPARE(code(c->call(toAuto)), u"ok"_s);
        advance(3000);
        c.reset();
        QTRY_VERIFY(!h->hasLease());
        advance(3000);
        QCOMPARE(autos, 1);
    }
    // The helper dies after a refused automatic: the file reads 2, and only the note says that the fans weren't given back.
    // --hand-back and the next start write it then, until it took
    void refusedThenDead()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        refuseAutomatic("2");
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(noted());
        QVERIFY(handedBackAfterADeath().isEmpty());
        QVERIFY(noted());
        refused = false;
        autos = 0;
        QCOMPARE(handedBackAfterADeath(), QStringList{ hw + u"/pwm1_enable"_s });
        QVERIFY(!noted());
        QVERIFY(handedBackAfterADeath().isEmpty());
        QCOMPARE(autos, 1);
    }
    // The same once the lease is over: automatic each second, and at the limit 100 %. There it stays until it is cooler, also
    // when automatic would be taken by then (on some HP boards the fans stand still at first), and under a new lease
    void automaticFailsWithoutALease_data()
    {
        QTest::addColumn<double>("celsius");                    // (NaN: it can't be read any more)
        QTest::addColumn<int>("seconds");                       // until 100 %
        QTest::addColumn<QByteArray>("conf");
        QTest::addColumn<QByteArray>("reads");
        for (const char *reads : { "2", "1" }) {
            const auto row = [&](const char *name) -> QTestData & { return QTest::addRow("%s, reads %s", name, reads); };
            row("the limit") << 96.0 << 2 << QByteArray() << QByteArray(reads);
            row("a lower one") << 81.0 << 2 << QByteArray("{\"allow\": [], \"limit\": 80}") << QByteArray(reads);
            row("no config") << 96.0 << 2 << QByteArray("{") << QByteArray(reads);
            row("no temperature") << qQNaN() << 17 << QByteArray() << QByteArray(reads);
        }
    }
    void automaticFailsWithoutALease()
    {
        QFETCH(double, celsius);
        QFETCH(int, seconds);
        QFETCH(QByteArray, conf);
        QFETCH(QByteArray, reads);
        world();
        put(hw + u"/pwm2_enable"_s, "2");
        plugin(hpPlugin().replace("pwm1_enable", "pwm{n}_enable"));
        auto c = holder();
        QVERIFY(c);
        for (int fan : { 0, 1 }) QCOMPARE(code(setFan(*c, fan, 50)), u"ok"_s);
        advance(1000);
        refuseAutomatic(reads);
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        if (!conf.isEmpty()) config(conf);
        temp(79);
        autos = 0;
        advance(3000);
        QCOMPARE(autos, 3);
        QCOMPARE(file(u"pwm1"_s), 128);
        const auto full = [this] { return file(u"pwm1"_s) == 255 && file(u"pwm1_enable"_s) == 1 && file(u"pwm2"_s) == 255 && file(u"pwm2_enable"_s) == 1; };
        if (celsius == celsius) temp(celsius);
        else QVERIFY(QFile::remove(root() + u"/sys/class/hwmon/hwmon4/temp1_input"_s));
        advance(seconds * 1000);
        QVERIFY(full());
        refused = false;
        autos = 0;
        advance(3000);
        temp(61);
        advance(3000);
        QVERIFY(full());
        QCOMPARE(autos, 0);
        // Cooler, but refused again, and hotter again: 100 % is written again
        refused = true;
        temp(59);
        advance(2000);
        QCOMPARE(file(u"pwm1_enable"_s), reads.toInt());
        QCOMPARE(autos, 2);
        temp(70);
        advance(1000);
        QVERIFY(full());
        refused = false;
        autos = 0;
        temp(59);
        advance(4000);
        for (const char *f : { "pwm1_enable", "pwm2_enable" }) QCOMPARE(file(QLatin1String(f)), 2);
        QCOMPARE(autos, 1);
        QVERIFY(watched());
    }
    // A limit below the 60 °C it waits for otherwise: until 3 °C below that one
    void automaticFailsAtALowLimit()
    {
        world();
        temp(45);
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        refuseAutomatic("2");
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        config("{\"allow\": [], \"limit\": 50}");
        for (const double celsius : { 55.0, 48.0 }) {
            temp(celsius);
            advance(3000);
            QCOMPARE(file(u"pwm1"_s), 255);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            refused = false;
        }
        temp(46);
        advance(1000);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    void atTheLimitUnderTheNextLease()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        refuseAutomatic("2");
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        temp(96);
        // (whether the limit was seen before the claim or not)
        for (const bool seen : { false, true }) {
            if (seen) { advance(2000); QCOMPARE(file(u"pwm1"_s), 255); }
            refused = false;
            autos = 0;
            QCOMPARE(code(claimBy(*c)), u"ok"_s);
            advance(3000);
            QCOMPARE(file(u"pwm1"_s), 255);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            QCOMPARE(autos, 0);
            refused = true;
            QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        }
    }
    // At the limit, and 100 % can't be written either: automatic each second, in the heat too, until it takes; not after that
    void neitherCanBeWritten()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        refuseAutomatic("2");
        const auto hp = driverTakes;
        driverTakes = [this, hp](const QString &f, const QByteArray &v) { return f != hw + u"/pwm2"_s && hp(f, v); };
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        temp(96);
        advance(1000);
        autos = 0;
        advance(3000);
        QCOMPARE(autos, 3);
        refused = false;
        advance(1000);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        autos = 0;
        advance(5000);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(autos, 0);
        QVERIFY(!noted());
    }
    // NBFC runs beside fans that are to be on automatic: they are its, in the heat too. What was still to be given back goes
    // back once, no speed is written, and after that nothing at all
    void nbfcHasThem_data()
    {
        QTest::addColumn<QString>("before");
        for (const char *b : { "on automatic, standing still", "automatic failed", "automatic failed, no lease", "automatic failed, no lease, at the limit", "not all at 100 %", "not all at 100 %, no lease" })
            QTest::newRow(b) << QString::fromLatin1(b);
    }
    void nbfcHasThem()
    {
        QFETCH(QString, before);
        world();
        put(hw + u"/pwm2_enable"_s, "2");
        for (const char *f : { "/fan1_input", "/fan2_input" }) put(hw + QLatin1String(f), "0");
        plugin(hpPlugin().replace("pwm1_enable", "pwm{n}_enable").replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"")
                   .replace("\"pwm\": \"pwm2\"", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\""));
        auto c = holder();
        QVERIFY(c);
        const QJsonObject toAuto{ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } };
        const bool failed = before.startsWith(u"automatic failed"_s);
        if (failed) {
            QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
            refuseAutomatic("2");
            QCOMPARE(code(c->call(toAuto)), u"write-failed"_s);
            if (before.contains(u"no lease"_s)) QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
            if (before.endsWith(u"limit"_s)) {                  // (one fan at 100 %; the other takes nothing)
                const auto hp = driverTakes;
                driverTakes = [this, hp](const QString &f, const QByteArray &v) {
                    if (f != hw + u"/pwm1"_s) return hp(f, v);
                    put(f, "128");
                    return false;
                };
                temp(96);
                advance(2000);
                temp(65);                                       // (until it is cooler, this one too)
                advance(2000);
                QCOMPARE(file(u"pwm2"_s), 255);
                QCOMPARE(file(u"pwm2_enable"_s), 1);
            }
        } else {
            QCOMPARE(code(c->call(toAuto)), u"ok"_s);
        }
        if (before.startsWith(u"not all"_s)) {
            driverTakes = [this](const QString &f, const QByteArray &) { return f != hw + u"/pwm1"_s; };
            temp(90);
            advance(7000);
            QCOMPARE(file(u"pwm2"_s), 255);
            QCOMPARE(file(u"pwm2_enable"_s), 1);
            if (before.endsWith(u"no lease"_s)) QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        }
        put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid()));
        temp(96);
        advance(3000);
        if (failed) QCOMPARE(file(u"pwm1"_s), 128);
        QCOMPARE(file(u"pwm2_enable"_s), 2);
        driverTakes = nullptr;
        advance(1000);
        for (const char *f : { "pwm1_enable", "pwm2_enable" }) QCOMPARE(file(QLatin1String(f)), 2);
        for (const char *f : { "/pwm1", "/pwm2" }) put(hw + QLatin1String(f), "99");
        for (const char *f : { "/pwm1_enable", "/pwm2_enable" }) put(hw + QLatin1String(f), "1");
        for (int s = 0; s < 10; ++s) {
            advance(1000);
            for (const char *f : { "pwm1_enable", "pwm2_enable" }) QCOMPARE(file(QLatin1String(f)), 1);
            for (const char *f : { "pwm1", "pwm2" }) QCOMPARE(file(QLatin1String(f)), 99);
        }
    }
    // The mode file has no write permission at all: once it has, the lease's automatic is written
    void automaticWithoutPermission()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner);
        QCOMPARE(code(c->call({ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } })), u"write-failed"_s);
        advance(1000);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner | QFile::WriteOwner);
        advance(1000);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(h->hasLease());
    }
    // Automatic needs the mode file alone: a speed file that can't be written doesn't keep the fans from it
    void automaticWithoutTheSpeedFiles()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner);
        QCOMPARE(code(c->call({ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } })), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // A mode file that can't be read (Dell) and is on manual: "manual" is written before each speed, and when that fails the
    // fan goes to automatic too, not on at the speed it had
    void manualFails()
    {
        world();
        const QString mode = hw + u"/pwm1_enable"_s;
        QFile::setPermissions(mode, QFile::WriteOwner);
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
        driverTakes = [mode](const QString &f, const QByteArray &v) {
            if (f != mode || v != "1") return true;
            put(f, "1");                                        // (opening it for writing emptied it)
            return false;
        };
        QCOMPARE(code(setFan(*c, 0, 100)), u"write-failed"_s);
        QFile::setPermissions(mode, QFile::ReadOwner | QFile::WriteOwner);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // asus-wmi (v7.2, throttle_thermal_policy_write): one fan's automatic takes the other fans' curves away too. The ones that
    // had their speed before the failing one get it again
    void automaticTakesTheOthersAlong()
    {
        world();
        for (int n = 1; n <= 2; ++n) {
            put(hw + u"/pwm%1_enable"_s.arg(n), "2");
            for (int k = 1; k <= 2; ++k) put(hw + u"/pwm%1_auto_point%2_pwm"_s.arg(n).arg(k), "20");
        }
        plugin(R"({ "solwind": 1, "id": "HP/hp-wmi-fan", "kind": "fan", "version": "1", "fan": { "trust": "writeTested",
            "testedBoards": ["8BBD"], "hwmon": { "name": "hp" }, "mode": { "file": "pwm{n}_enable", "manual": 1, "auto": 2, "reset": 3 },
            "fans": [ { "name": "CPU Fan", "pwm": "pwm1_auto_point{p}_pwm" }, { "name": "GPU Fan", "pwm": "pwm2_auto_point{p}_pwm" } ],
            "minPercent": 42 } })");
        auto c = holder();
        QVERIFY(c);
        for (int fan : { 0, 1 }) QCOMPARE(code(setFan(*c, fan, 50, u"pwm%1_auto_point{p}_pwm"_s.arg(fan + 1))), u"ok"_s);
        advance(1000);
        QCOMPARE(file(u"pwm2_enable"_s), 1);
        driverTakes = [this](const QString &f, const QByteArray &v) {
            if (f.endsWith(u"_enable"_s) && v != "1") for (int n : { 1, 2 }) put(hw + u"/pwm%1_enable"_s.arg(n), "2");
            return !f.startsWith(hw + u"/pwm2_auto"_s);
        };
        temp(96);
        advance(1000);
        for (int s = 0; s < 3; ++s, advance(1000)) {
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            QCOMPARE(file(u"pwm1_auto_point1_pwm"_s), 255);
            QVERIFY(file(u"pwm2_enable"_s) != 1);
        }
        driverTakes = nullptr;
    }
    // NBFC is started while a client holds the fans at a speed: nothing can be written then, not even 100 % at the limit. Not
    // left there: automatic, and the lease ends
    void nbfcStartsMeanwhile()
    {
        for (const double celsius : { 50.0, 96.0 }) {
            world();
            auto c = holder();
            QVERIFY(c);
            QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
            put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid()));
            temp(celsius);
            advance(1000);
            QCOMPARE(file(u"pwm1_enable"_s), 2);
            QCOMPARE(code(c->call({ { u"op"_s, u"ping"_s } })), u"no-lease"_s);
            QCOMPARE(code(claimBy(*c)), u"nbfc-runs"_s);
            // At 100 % for the heat already: until it is cooler
            world();
            c = holder();
            QVERIFY(c);
            QCOMPARE(code(setFan(*c, 0, 50)), u"ok"_s);
            temp(96);
            advance(1000);
            put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid()));
            advance(2000);
            QCOMPARE(file(u"pwm1"_s), 255);
            QCOMPARE(file(u"pwm1_enable"_s), 1);
            temp(60);
            advance(2000);
            QCOMPARE(file(u"pwm1_enable"_s), 2);
            QVERIFY(!h->hasLease());
        }
    }
    // solwind helper deny, or the user logging out, ends the lease
    void denyAndLogoutEndTheLease()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        config("{\"allow\": []}");
        advance(1000);
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        config("{\"allow\": [" + QByteArray::number(::getuid()) + "]}");
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        loggedIn = false;
        advance(1000);
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // The mode files are read before each write: one put on auto by the firmware gets manual again with the next speed;
    // one set to manual by someone else is put back by an auto
    void modeReadBeforeEachWrite()
    {
        world();
        auto c = holder();
        QVERIFY(c);
        QCOMPARE(code(setFan(*c, 0, 60)), u"ok"_s);
        put(hw + u"/pwm1_enable"_s, "2");
        advance(1000);
        QCOMPARE(code(setFan(*c, 0, 70)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 1);
        QCOMPARE(code(c->call({ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } })), u"ok"_s);
        put(hw + u"/pwm1_enable"_s, "1");
        QCOMPARE(code(c->call({ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } })), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // A few connections per user; a client that doesn't read its answers is closed
    void connectionLimits()
    {
        world();
        std::vector<std::unique_ptr<Client>> many;
        for (int i = 0; i < helper::maxPerUid + 1; ++i) {
            many.push_back(std::make_unique<Client>());
            QVERIFY(many.back()->open(sock));
        }
        QTest::qWait(50);
        int open = 0;
        for (auto &m : many) open += m->hello().value(u"ok"_s).toBool() ? 1 : 0;
        QCOMPARE(open, helper::maxPerUid);
        many.clear();
        QTest::qWait(50);
        Client greedy;
        QVERIFY(greedy.open(sock));
        QVERIFY(greedy.hello().value(u"ok"_s).toBool());
        QByteArray lots;
        for (int i = 0; i < 20000; ++i) lots += "{\"op\":\"status\"}\n";
        greedy.s.write(lots);                                  // (never read)
        for (int i = 0; i < 400 && greedy.s.state() != QLocalSocket::UnconnectedState; ++i) {
            QTest::qWait(5);
            greedy.s.waitForBytesWritten(5);
        }
        QCOMPARE(greedy.s.state(), QLocalSocket::UnconnectedState);
    }

    // Socket activation: the socket file is systemd's. The helper stopping (a restart) must not remove it, or nobody
    // could connect until the socket unit is restarted (seen on the real machine)
    void socketActivationKeepsTheFile()
    {
        world();
        const QString path = root() + u"/activated.sock"_s;
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        QVERIFY(fd >= 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const QByteArray p = QFile::encodeName(path);
        std::memcpy(addr.sun_path, p.constData(), p.size());
        QCOMPARE(::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr), 0);
        QCOMPARE(::listen(fd, 8), 0);
        {
            HelperOptions o;
            o.paths.sysRoot = root();
            o.pluginDir = plugins();
            o.configFile = conf();
            o.testingDir = testing();
            o.heldDir = held();
            o.owner = ::getuid();
            HelperServer activated(o);
            QVERIFY(activated.listenFd(::dup(fd)));
            Client c;
            QVERIFY(c.open(path));
            QVERIFY(c.hello().value(u"ok"_s).toBool());
        }                                                           // (the helper stops)
        QVERIFY2(QFileInfo::exists(path), "the socket file was removed");
        Client again;                                               // (systemd still listens on it)
        QVERIFY(again.open(path));
        ::close(fd);
    }

    // ---------- the administrator's commands (solwind helper ...) ----------
    void adminAllow()
    {
        world();
        config("{\"allow\": [], \"limit\": 85}");
        QCOMPARE(admin({ u"--allow"_s, u"1234"_s }), 0);
        QCOMPARE(QJsonDocument::fromJson(read(conf())).object(), (QJsonObject{ { u"allow"_s, QJsonArray{ 1234 } }, { u"limit"_s, 85 } }));
        QCOMPARE(admin({ u"--allow"_s, u"1234"_s }), 0);                     // (once)
        QCOMPARE(QJsonDocument::fromJson(read(conf())).object().value(u"allow"_s).toArray(), QJsonArray{ 1234 });
        QCOMPARE(admin({ u"--deny"_s, u"1234"_s }), 0);
        QCOMPARE(QJsonDocument::fromJson(read(conf())).object().value(u"allow"_s).toArray(), QJsonArray{});
        QCOMPARE(admin({ u"--allow"_s, u"0"_s }), 2);                        // never root
        QCOMPARE(admin({ u"--allow"_s, u"-5"_s }), 2);
        QCOMPARE(QFileInfo(conf()).permissions() & (QFile::WriteGroup | QFile::WriteOther), QFile::Permissions());
        // A broken config isn't overwritten: the administrator fixes it
        config("{\"allow\": [], \"limt\": 85}");
        QCOMPARE(admin({ u"--allow"_s, u"1234"_s }), 1);
        QCOMPARE(read(conf()), QByteArray("{\"allow\": [], \"limt\": 85}"));
        // None yet: made
        QFile::remove(conf());
        QCOMPARE(admin({ u"--allow"_s, u"1234"_s }), 0);
        QCOMPARE(QJsonDocument::fromJson(read(conf())).object(), (QJsonObject{ { u"allow"_s, QJsonArray{ 1234 } } }));
    }
    void adminInstallRemoveTest()
    {
        world();
        QDir(plugins()).removeRecursively();
        QString said;
        QCOMPARE(admin({ u"--install"_s }, hpPlugin(), &said), 0);
        const QString path = plugins() + u"/HP/hp-wmi-fan.plugin.json"_s;
        QCOMPARE(read(path), hpPlugin().trimmed());
        QCOMPARE(QFileInfo(path).permissions() & (QFile::WriteGroup | QFile::WriteOther), QFile::Permissions());
        QVERIFY(rootfiles::unsafeFile(path, ::getuid(), plugins()).isEmpty());
        // refused: not valid, not a fan plugin, an id that leaves the folder, over a link
        QCOMPARE(admin({ u"--install"_s }, "{\"id\": \"HP/x\"}", &said), 1);
        QCOMPARE(admin({ u"--install"_s }, R"({ "solwind": 1, "id": "HP/kbd", "kind": "keyboard", "version": "1",
            "keyboard": { "backend": "led-rgb", "lights": "single", "rgb": true } })", &said), 1);
        QVERIFY2(said.contains(u"fan plugins only"_s), qPrintable(said));
        QByteArray escape = hpPlugin();
        escape.replace("\"HP/hp-wmi-fan\"", "\"../etc\"");
        QCOMPARE(admin({ u"--install"_s }, escape, &said), 1);
        QByteArray linked = hpPlugin();
        linked.replace("\"HP/hp-wmi-fan\"", "\"HP/linked\"");
        QVERIFY(QFile::link(root() + u"/elsewhere"_s, plugins() + u"/HP/linked.plugin.json"_s));
        QCOMPARE(admin({ u"--install"_s }, linked, &said), 1);
        QVERIFY(!QFileInfo::exists(root() + u"/elsewhere"_s));
        // the test mark: only for an installed plugin; valid for the helper; off removes it
        QCOMPARE(admin({ u"--test"_s, u"HP/none"_s }), 1);
        QCOMPARE(admin({ u"--test"_s, u"HP/hp-wmi-fan"_s }), 0);
        QVERIFY(rootfiles::markValid(testing() + u"/HP/hp-wmi-fan"_s, ::getuid(), testing(), rootfiles::boottimeNs()));
        QCOMPARE(admin({ u"--test"_s, u"HP/hp-wmi-fan"_s, u"off"_s }), 0);
        QVERIFY(!QFileInfo::exists(testing() + u"/HP/hp-wmi-fan"_s));
        QCOMPARE(admin({ u"--test"_s, u"HP/hp-wmi-fan"_s }), 0);
        QCOMPARE(admin({ u"--remove"_s, u"HP/hp-wmi-fan"_s }), 0);
        QVERIFY(!QFileInfo::exists(path));
        QVERIFY(!QFileInfo::exists(testing() + u"/HP/hp-wmi-fan"_s));   // (its mark goes too)
        QCOMPARE(admin({ u"--remove"_s, u"../x"_s }), 2);
        QCOMPARE(admin({ u"--nonsense"_s }), 2);
    }
    // What solwind plugin check and the catalog call a plugin name, the helper installs and uses too
    void theSameNamesAsTheCatalog()
    {
        world();
        for (const char *name : { "TUXEDO.x/fan", "HP/fan+x", "HP/a_b-c.d" }) {
            const QString id = QString::fromLatin1(name);
            QByteArray json = hpPlugin();
            json.replace("HP/hp-wmi-fan", name);
            QString said;
            QVERIFY2(admin({ u"--install"_s }, json, &said) == 0, qPrintable(said));
            Client c;
            QVERIFY(c.open(sock));
            QVERIFY(c.hello().value(u"ok"_s).toBool());
            const QString sum = QString::fromLatin1(QCryptographicHash::hash(json, QCryptographicHash::Sha256).toHex());
            const QJsonObject a = c.call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, id }, { u"sha256"_s, sum } });
            QVERIFY2(a.value(u"ok"_s).toBool(), qPrintable(a.value(u"error"_s).toString()));
            QCOMPARE(admin({ u"--test"_s, id }), 0);
            QCOMPARE(admin({ u"--remove"_s, id }), 0);
        }
        for (const char *name : { "HP/..", "HP/.x", "-HP/x", "HP/-x", "HP/a..b", "HP/x\\n", "HP/a b", "HP/a/b" }) {
            QByteArray json = hpPlugin();
            json.replace("HP/hp-wmi-fan", name);
            QCOMPARE(admin({ u"--install"_s }, json), 1);
        }
    }

private:
    // ---------- measuring the lowest speed (claim's "measure") ----------
    // An untested plugin as a draft has it (minPercent 100, "rpm" for both fans), being tested, both fans turning
    void measureWorld(const QByteArray &minPercent = "100", const QByteArray &trust = R"("untested")")
    {
        world();
        plugin(hpPlugin(trust).replace("\"pwm\": \"pwm1\"", "\"pwm\": \"pwm1\", \"rpm\": \"fan1_input\"")
                              .replace("\"pwm\": \"pwm2\"", "\"pwm\": \"pwm2\", \"rpm\": \"fan2_input\"")
                              .replace("\"minPercent\": 42", "\"minPercent\": " + minPercent));
        rpm("3000", "3000");
        mark(boot - 1000);
    }
    void rpm(const QByteArray &one, const QByteArray &two)
    {
        put(hw + u"/fan1_input"_s, one);
        put(hw + u"/fan2_input"_s, two);
    }
    QJsonObject measureBy(Client &c)
    {
        return c.call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, u"HP/hp-wmi-fan"_s }, { u"sha256"_s, QString::fromLatin1(sha()) }, { u"measure"_s, true } });
    }
    std::unique_ptr<Client> greeted()
    {
        auto c = std::make_unique<Client>();
        return c->open(sock) && c->hello().value(u"ok"_s).toBool() ? std::move(c) : nullptr;
    }
    // Both clocks go on, a check a second, and the client pings (each 5 s, and at the end); its last answer
    QJsonObject pass(Client *c, int seconds)
    {
        QJsonObject a;
        for (int s = 0; s < seconds; ++s) {
            t += 1000;
            boot += 1'000'000'000;
            h->tick();
            if (c && (s % 5 == 4 || s == seconds - 1)) a = c->call({ { u"op"_s, u"ping"_s } });
        }
        return a;
    }
    // Long enough after a measurement for the next one
    void minute() { boot += 60'000'000'000; }
    static QJsonObject automatic(Client &c) { return c.call({ { u"op"_s, u"auto"_s }, { u"fan"_s, -1 } }); }
    // Measuring, seen turning at 100 %, then both fans at this speed
    std::unique_ptr<Client> measuringAt(int percent)
    {
        auto c = greeted();
        if (!c || !measureBy(*c).value(u"measuring"_s).toBool()) return nullptr;
        for (int p : { 100, percent }) {
            for (int fan : { 0, 1 }) if (code(setFan(*c, fan, p)) != u"ok"_s) return nullptr;
            pass(c.get(), 1);
        }
        return c;
    }
    bool bothAt(int pwm) const { return file(u"pwm1_enable"_s) == 1 && file(u"pwm1"_s) == pwm && file(u"pwm2"_s) == pwm; }

private slots:
    void measureClaim_data()
    {
        QTest::addColumn<QByteArray>("trust");
        QTest::addColumn<QByteArray>("change");                 // of the plugin: "<from>><to>"
        QTest::addColumn<double>("celsius");                    // (0: no temperature)
        QTest::addColumn<bool>("marked");
        QTest::addColumn<QString>("answer");
        const QByteArray untested = R"("untested")";
        QTest::newRow("untested, being tested") << untested << QByteArray() << 50.0 << true << u"ok"_s;
        QTest::newRow("not being tested") << untested << QByteArray() << 50.0 << false << u"not-trusted"_s;
        QTest::newRow("an unsafe board") << QByteArray(R"("untested", "unsafeBoards": ["8BBD"])") << QByteArray() << 50.0 << true << u"not-trusted"_s;
        QTest::newRow("tested on this board") << QByteArray(R"("writeTested", "testedBoards": ["8BBD"])") << QByteArray() << 50.0 << true << u"cannot-measure"_s;
        QTest::newRow("tested on another board") << QByteArray(R"("writeTested", "testedBoards": ["9999"])") << QByteArray() << 50.0 << true << u"cannot-measure"_s;
        QTest::newRow("a fan without rpm") << untested << QByteArray(R"(, "rpm": "fan2_input">)") << 50.0 << true << u"cannot-measure"_s;
        QTest::newRow("two fans, one rpm") << untested << QByteArray(R"(fan2_input>fan1_input)") << 50.0 << true << u"cannot-measure"_s;
        QTest::newRow("60 C") << untested << QByteArray() << 60.0 << true << u"hot"_s;
        QTest::newRow("59 C") << untested << QByteArray() << 59.0 << true << u"ok"_s;
        QTest::newRow("no temperature") << untested << QByteArray() << 0.0 << true << u"cannot-measure"_s;
    }
    void measureClaim()
    {
        QFETCH(QByteArray, trust);
        QFETCH(QByteArray, change);
        QFETCH(double, celsius);
        QFETCH(bool, marked);
        QFETCH(QString, answer);
        measureWorld("100", trust);
        if (!change.isEmpty()) {
            QFile f(plugins() + u"/HP/hp-wmi-fan.plugin.json"_s);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QByteArray before = f.readAll();
            f.close();
            const qsizetype cut = change.lastIndexOf('>');
            plugin(QByteArray(before).replace(change.left(cut), change.mid(cut + 1)));
            QVERIFY(read(f.fileName()) != before.trimmed());
        }
        temp(celsius);
        if (!marked) QFile::remove(testing() + u"/HP/hp-wmi-fan"_s);
        auto c = greeted();
        QVERIFY(c);
        const QJsonObject a = measureBy(*c);
        QCOMPARE(code(a), answer);
        QCOMPARE(a.value(u"measuring"_s).toBool(), answer == u"ok"_s);
        QCOMPARE(h->hasLease(), answer == u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    void measureOnlyPwm()
    {
        measureWorld();
        plugin(R"({ "solwind": 1, "id": "HP/hp-wmi-fan", "kind": "fan", "version": "1.0.0", "fan": { "trust": "untested", "hwmon": { "name": "hp" },
            "zeroIsAutomatic": true, "minPercent": 40, "fans": [ { "name": "CPU Fan", "pwm": "fan1_target", "rpm": "fan1_input" } ] } })");
        put(hw + u"/fan1_target"_s, "0");
        put(hw + u"/fan1_min"_s, "1600");
        put(hw + u"/fan1_max"_s, "5000");
        auto c = greeted();
        QVERIFY(c);
        QCOMPARE(code(measureBy(*c)), u"cannot-measure"_s);
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
    }
    // Below the plugin's minPercent only when measuring, only once both fans turned at 100 %, and never below 30 %
    void measureFloor()
    {
        measureWorld();
        auto c = greeted();
        QVERIFY(c);
        // (an ordinary claim, and one that says something else than true: the plugin's floor)
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        QCOMPARE(setFan(*c, 0, 30).value(u"pwm"_s).toInt(), 255);
        QVERIFY(measureBy(*c).value(u"measuring"_s).toBool());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(code(setFan(*c, 0, 30)), u"not-yet"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        rpm("3000", "0");
        for (int fan : { 0, 1 }) QCOMPARE(code(setFan(*c, fan, 100)), u"ok"_s);
        pass(c.get(), 3);
        QCOMPARE(code(setFan(*c, 0, 30)), u"not-yet"_s);
        QVERIFY(bothAt(255));
        rpm("3000", "3000");
        pass(c.get(), 1);
        // (30 % of 255 is 76.5)
        for (int percent : { 30, 29, 1, 0 }) {
            for (int fan : { 0, 1 }) QCOMPARE(setFan(*c, fan, percent).value(u"pwm"_s).toInt(), 77);
            pass(c.get(), 1);
            QVERIFY(bothAt(77));
        }
        // The same client's ordinary claim after it, and the next client's: the plugin's floor again
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(setFan(*c, 0, 30).value(u"pwm"_s).toInt(), 255);
        c.reset();
        QTRY_VERIFY(!h->hasLease());
        minute();
        c = measuringAt(30);
        QVERIFY(c);
        QVERIFY(bothAt(77));
        c.reset();
        QTRY_VERIFY(!h->hasLease());
        c = holder();
        QVERIFY(c);
        t += 1000;
        QCOMPARE(setFan(*c, 0, 30).value(u"pwm"_s).toInt(), 255);
    }
    // Only a true boolean asks for a measurement: anything else is an ordinary lease, with the plugin's floor
    void measureOnlyWhenTrue()
    {
        measureWorld();
        auto c = greeted();
        QVERIFY(c);
        for (const QJsonValue &v : { QJsonValue(1), QJsonValue(u"true"_s), QJsonValue(QJsonArray{ true }), QJsonValue(QJsonValue::Null) }) {
            const QJsonObject a = c->call({ { u"op"_s, u"claim"_s }, { u"plugin"_s, u"HP/hp-wmi-fan"_s },
                                            { u"sha256"_s, QString::fromLatin1(sha()) }, { u"measure"_s, v } });
            QVERIFY(a.value(u"ok"_s).toBool());
            QVERIFY(!a.contains(u"measuring"_s));
            QCOMPARE(setFan(*c, 0, 0).value(u"pwm"_s).toInt(), 255);
        }
    }
    // A plugin that may go lower than 30 % keeps its own floor while it is measured
    void measureNeverRaisesTheFloor()
    {
        measureWorld("20");
        auto c = measuringAt(20);
        QVERIFY(c);
        QVERIFY(bothAt(51));
        QCOMPARE(setFan(*c, 0, 0).value(u"pwm"_s).toInt(), 51);
    }
    // A fan with a speed that doesn't turn (or whose RPM can't be read) for 10 s: 100 %, and then nothing slower
    void measureStanding_data()
    {
        QTest::addColumn<QByteArray>("one");
        QTest::addColumn<QByteArray>("two");
        QTest::newRow("one stands") << QByteArray("1200") << QByteArray("0");
        QTest::newRow("both stand") << QByteArray("0") << QByteArray("0");
        QTest::newRow("not readable") << QByteArray("1200") << QByteArray("x");
    }
    void measureStanding()
    {
        QFETCH(QByteArray, one);
        QFETCH(QByteArray, two);
        measureWorld();
        auto c = measuringAt(30);
        QVERIFY(c);
        rpm(one, two);
        QVERIFY(pass(c.get(), 9).value(u"measuring"_s).toBool());
        QVERIFY(bothAt(77));
        const QJsonObject a = pass(c.get(), 1);
        QVERIFY(bothAt(255));
        QCOMPARE(a.value(u"measuring"_s), QJsonValue(false));
        QCOMPARE(a.value(u"stopped"_s).toString(), u"standing"_s);
        // Turning again changes nothing: only 100 % and automatic are taken
        rpm("5000", "5000");
        pass(c.get(), 5);
        QVERIFY(bothAt(255));
        QCOMPARE(code(setFan(*c, 0, 99)), u"measure-over"_s);
        QCOMPARE(code(setFan(*c, 0, 100)), u"ok"_s);
        QCOMPARE(code(automatic(*c)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QCOMPARE(code(setFan(*c, 0, 30)), u"measure-over"_s);
        QCOMPARE(code(setFan(*c, 0, 100)), u"ok"_s);
        QCOMPARE(file(u"pwm1"_s), 255);
        // Ten minutes after the start it is over also like this
        pass(c.get(), 600);
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // Before it was seen turning at 100 %: the same for the speeds the plugin allows anyway; at 100 % it stays there
    void measureStandingFromTheStart()
    {
        measureWorld("42");
        rpm("3000", "0");
        auto c = greeted();
        QVERIFY(c);
        QVERIFY(measureBy(*c).value(u"measuring"_s).toBool());
        for (int fan : { 0, 1 }) QCOMPARE(code(setFan(*c, fan, 100)), u"ok"_s);
        QVERIFY(pass(c.get(), 30).value(u"measuring"_s).toBool());
        QVERIFY(bothAt(255));
        for (int fan : { 0, 1 }) QCOMPARE(code(setFan(*c, fan, 60)), u"ok"_s);
        pass(c.get(), 5);
        QVERIFY(bothAt(153));
        QCOMPARE(pass(c.get(), 6).value(u"stopped"_s).toString(), u"standing"_s);
        QVERIFY(bothAt(255));
    }
    // On automatic a fan may stand still. A moment there doesn't start the 10 s again: only turning does, 3 checks in a row
    void measureStandingOnAutomatic()
    {
        measureWorld();
        auto c = measuringAt(30);
        QVERIFY(c);
        QCOMPARE(code(automatic(*c)), u"ok"_s);
        rpm("0", "0");
        QVERIFY(pass(c.get(), 30).value(u"measuring"_s).toBool());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        for (int i = 0; i < 4; ++i) {
            for (int fan : { 0, 1 }) setFan(*c, fan, 30);
            pass(c.get(), 4);
            automatic(*c);
            pass(c.get(), 1);
        }
        QCOMPARE(c->call({ { u"op"_s, u"ping"_s } }).value(u"stopped"_s).toString(), u"standing"_s);
    }
    void measureTurningAgain_data()
    {
        QTest::addColumn<int>("turns");                         // seconds, between 8 s of standing still
        QTest::addColumn<bool>("goesOn");
        QTest::newRow("a moment") << 1 << false;
        QTest::newRow("two checks") << 2 << false;
        QTest::newRow("three checks") << 3 << true;
    }
    void measureTurningAgain()
    {
        QFETCH(int, turns);
        QFETCH(bool, goesOn);
        measureWorld();
        auto c = measuringAt(30);
        QVERIFY(c);
        for (int i = 0; i < 3; ++i) {
            rpm("0", "0");
            pass(c.get(), 8);
            rpm("900", "900");
            pass(c.get(), turns);
        }
        QCOMPARE(c->call({ { u"op"_s, u"ping"_s } }).value(u"measuring"_s).toBool(), goesOn);
        QVERIFY(bothAt(goesOn ? 77 : 255));
    }
    // A client that has a speed only between the checks, and is on automatic at each of them: the fans had the speed
    void measureBetweenTheChecks()
    {
        measureWorld();
        auto c = measuringAt(30);
        QVERIFY(c);
        automatic(*c);
        rpm("0", "0");
        int s = 0;
        for (; s < 30 && file(u"pwm1"_s) != 255; ++s) {
            pass(nullptr, 1);
            setFan(*c, 0, 30);
            c->call({ { u"op"_s, u"ping"_s } });
            if (file(u"pwm1"_s) != 255) automatic(*c);
        }
        QVERIFY2(s >= 9 && s <= 11, qPrintable(QString::number(s)));
        QCOMPARE(c->call({ { u"op"_s, u"ping"_s } }).value(u"stopped"_s).toString(), u"standing"_s);
        QVERIFY(bothAt(255));
    }
    // A new measurement would start every rule again: none while one goes on, and none in the minute after it, whoever asks
    void measureAgain()
    {
        measureWorld();
        auto c = measuringAt(30);
        QVERIFY(c);
        QCOMPARE(code(measureBy(*c)), u"busy"_s);
        QVERIFY(bothAt(77));
        rpm("0", "0");
        QCOMPARE(pass(c.get(), 10).value(u"stopped"_s).toString(), u"standing"_s);
        QCOMPARE(code(measureBy(*c)), u"busy"_s);
        QVERIFY(bothAt(255));
        rpm("3000", "3000");
        QCOMPARE(code(c->call({ { u"op"_s, u"release"_s } })), u"ok"_s);
        const QJsonObject a = measureBy(*c);
        QCOMPARE(code(a), u"wait"_s);
        QCOMPARE(a.value(u"seconds"_s).toInt(), 60);
        // (an ordinary lease isn't a measurement, and ending one doesn't count)
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        pass(c.get(), 30);
        c.reset();
        QTRY_VERIFY(!h->hasLease());
        c = greeted();
        QVERIFY(c);
        pass(c.get(), 29);
        QCOMPARE(measureBy(*c).value(u"seconds"_s).toInt(), 1);
        QVERIFY(!h->hasLease());
        pass(c.get(), 1);
        QVERIFY(measureBy(*c).value(u"measuring"_s).toBool());
        // Left for an ordinary lease it has ended too
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        QCOMPARE(code(measureBy(*c)), u"wait"_s);
        QVERIFY(h->hasLease());
    }
    // With a mode file per fan: the one on automatic may stand still next to one that is measured
    void measureOneOnAutomatic()
    {
        measureWorld();
        QByteArray json = read(plugins() + u"/HP/hp-wmi-fan.plugin.json"_s);
        plugin(json.replace("pwm1_enable", "pwm{n}_enable"));
        put(hw + u"/pwm2_enable"_s, "2");
        auto c = measuringAt(30);
        QVERIFY(c);
        QCOMPARE(code(c->call({ { u"op"_s, u"auto"_s }, { u"fan"_s, 1 }, { u"pwm"_s, u"pwm2"_s } })), u"ok"_s);
        rpm("900", "0");
        QVERIFY(pass(c.get(), 30).value(u"measuring"_s).toBool());
        QCOMPARE(file(u"pwm2_enable"_s), 2);
        QCOMPARE(file(u"pwm1"_s), 77);
        rpm("0", "0");
        QCOMPARE(pass(c.get(), 11).value(u"stopped"_s).toString(), u"standing"_s);
        QCOMPARE(file(u"pwm1"_s), 255);
        QCOMPARE(file(u"pwm2"_s), 255);
    }
    // 75 °C (or helper.conf's lower limit), or no temperature for 3 s: 100 % until it is cool, then automatic
    void measureHeat_data()
    {
        QTest::addColumn<QByteArray>("limit");
        QTest::addColumn<double>("fine");
        QTest::addColumn<double>("hot");                        // (0: none)
        QTest::addColumn<int>("seconds");
        QTest::addColumn<QString>("why");
        QTest::newRow("75 C") << QByteArray("95") << 74.9 << 75.0 << 1 << u"hot"_s;
        QTest::newRow("a lower limit") << QByteArray("70") << 69.9 << 70.0 << 1 << u"hot"_s;
        QTest::newRow("no temperature") << QByteArray("95") << 74.9 << 0.0 << 4 << u"no-temperature"_s;
    }
    void measureHeat()
    {
        QFETCH(QByteArray, limit);
        QFETCH(double, fine);
        QFETCH(double, hot);
        QFETCH(int, seconds);
        QFETCH(QString, why);
        measureWorld();
        config("{\"allow\": [" + QByteArray::number(::getuid()) + "], \"limit\": " + limit + "}");
        auto c = measuringAt(30);
        QVERIFY(c);
        temp(fine);
        QVERIFY(pass(c.get(), 5).value(u"measuring"_s).toBool());
        temp(hot);
        if (seconds > 1) {
            QVERIFY(pass(c.get(), seconds - 1).value(u"measuring"_s).toBool());
            QVERIFY(bothAt(77));
        }
        QCOMPARE(pass(c.get(), 1).value(u"stopped"_s).toString(), why);
        QVERIFY(bothAt(255));
        QVERIFY(code(setFan(*c, 0, 60)) != u"ok"_s);
        QCOMPARE(code(setFan(*c, 0, 100)), u"ok"_s);
        // (not back at 60 °C, nor after the ten minutes: it would only get hot again)
        temp(60);
        pass(c.get(), 610);
        QVERIFY(bothAt(255));
        temp(59);
        QCOMPARE(code(pass(c.get(), 1)), u"no-lease"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // Automatic isn't refused for it
        minute();
        c = measuringAt(30);
        QVERIFY(c);
        temp(hot);
        pass(c.get(), seconds);
        QVERIFY(bothAt(255));
        QCOMPARE(code(automatic(*c)), u"ok"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // On automatic the same: whether the fans turn there or not, and a client can't hide behind it
    void measureHeatOnAutomatic_data()
    {
        QTest::addColumn<double>("celsius");
        QTest::addColumn<int>("seconds");
        QTest::addColumn<QString>("why");
        QTest::newRow("75 C") << 75.0 << 1 << u"hot"_s;
        QTest::newRow("no temperature") << 0.0 << 4 << u"no-temperature"_s;
    }
    void measureHeatOnAutomatic()
    {
        QFETCH(double, celsius);
        QFETCH(int, seconds);
        QFETCH(QString, why);
        measureWorld();
        auto c = measuringAt(30);
        QVERIFY(c);
        QCOMPARE(code(automatic(*c)), u"ok"_s);
        QVERIFY(pass(c.get(), 5).value(u"measuring"_s).toBool());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        temp(celsius);
        QCOMPARE(pass(c.get(), seconds).value(u"stopped"_s).toString(), why);
        QVERIFY(bothAt(255));
        rpm("5000", "5000");
        temp(59);
        pass(c.get(), 2);
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // A rule stops the measurement and 100 % can't be written: not left at the speed measured but automatic, and that again
    // each second until it took
    void measureStopNotWritten()
    {
        for (const bool standing : { true, false }) {
            measureWorld();
            auto c = measuringAt(30);
            QVERIFY(c);
            if (standing) rpm("0", "0");
            else temp(76);
            put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid()));
            QCOMPARE(code(pass(c.get(), standing ? 10 : 1)), u"no-lease"_s);
            QVERIFY(!h->hasLease());
            QCOMPARE(file(u"pwm1_enable"_s), 2);
        }
        measureWorld();
        auto c = measuringAt(30);
        QVERIFY(c);
        temp(76);
        for (const char *f : { "/pwm1", "/pwm1_enable" }) QFile::setPermissions(hw + QLatin1String(f), QFile::ReadOwner);
        QCOMPARE(code(pass(c.get(), 3)), u"no-lease"_s);
        QVERIFY(bothAt(77));
        QFile::setPermissions(hw + u"/pwm1_enable"_s, QFile::ReadOwner | QFile::WriteOwner);
        pass(c.get(), 1);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // The same for fans that were at 100 % for a standstill in the heat when the measurement began
        measureWorld();
        c = holder();
        QVERIFY(c);
        c.reset();
        QTRY_VERIFY(!h->hasLease());
        rpm("0", "0");
        temp(80);
        pass(nullptr, 7);
        QVERIFY(bothAt(255));
        temp(59);
        c = greeted();
        QVERIFY(c && measureBy(*c).value(u"measuring"_s).toBool());
        temp(76);
        put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid()));
        QCOMPARE(code(pass(c.get(), 1)), u"no-lease"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // Stopped at 100 % because one doesn't turn, and NBFC is started: not for the heat, so they are its
        measureWorld();
        c = measuringAt(30);
        QVERIFY(c);
        rpm("3000", "0");
        QCOMPARE(pass(c.get(), 11).value(u"stopped"_s).toString(), u"standing"_s);
        QVERIFY(bothAt(255));
        put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid()));
        QCOMPARE(code(pass(c.get(), 1)), u"no-lease"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // For the heat they stay until it is cooler
        measureWorld();
        c = measuringAt(30);
        QVERIFY(c);
        temp(76);
        QCOMPARE(pass(c.get(), 1).value(u"stopped"_s).toString(), u"hot"_s);
        put(root() + u"/run/nbfc_service.pid"_s, QByteArray::number(::getpid()));
        pass(c.get(), 3);
        QVERIFY(bothAt(255));
        // Stopped, and only then a 100 % that fails: the same
        measureWorld();
        c = measuringAt(30);
        QVERIFY(c);
        temp(76);
        QCOMPARE(pass(c.get(), 1).value(u"stopped"_s).toString(), u"hot"_s);
        QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner);
        QCOMPARE(code(setFan(*c, 0, 100)), u"write-failed"_s);
        QCOMPARE(code(pass(c.get(), 1)), u"no-lease"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    void measureTenMinutes()
    {
        measureWorld();
        auto c = measuringAt(30);                               // (2 s of them)
        QVERIFY(c);
        pass(c.get(), 597);
        QVERIFY(h->hasLease());
        QVERIFY(bothAt(77));
        pass(c.get(), 1);
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }
    // More than 5 s between two checks, of the clock that counts a sleep: automatic, whoever comes first when it is awake
    void measureSleep()
    {
        const QJsonObject ping{ { u"op"_s, u"ping"_s } };
        measureWorld();
        auto c = measuringAt(30);
        QVERIFY(c);
        boot += 4'000'000'000;                                  // (and the second of the check itself)
        QCOMPARE(code(pass(c.get(), 1)), u"ok"_s);
        QVERIFY(bothAt(77));
        boot += 5'100'000'000;                                  // the timer
        h->tick();
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        minute();
        c = measuringAt(30);
        QVERIFY(c);
        boot += 5'100'000'000;                                  // a request
        QCOMPARE(code(setFan(*c, 0, 40)), u"no-lease"_s);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // An ordinary lease outlives a sleep
        QCOMPARE(code(claimBy(*c)), u"ok"_s);
        boot += 60'000'000'000;
        h->tick();
        QCOMPARE(code(c->call(ping)), u"ok"_s);
    }
    // The client dies or hangs, its test ends, the helper itself dies: automatic
    void measureEnds()
    {
        measureWorld();
        auto c = measuringAt(30);
        QVERIFY(c);
        c->s.abort();
        QTRY_VERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        minute();
        c = measuringAt(30);
        QVERIFY(c);
        pass(nullptr, 14);
        QVERIFY(bothAt(77));
        pass(nullptr, 1);
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        minute();
        c = measuringAt(30);
        QVERIFY(c);
        QFile::remove(testing() + u"/HP/hp-wmi-fan"_s);         // (solwind helper test ... off)
        pass(c.get(), 1);
        QVERIFY(!h->hasLease());
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // Killed: what it leaves is on manual, and the one ExecStopPost starts finds it
        mark(boot - 1000);
        put(hw + u"/pwm1_enable"_s, "1");
        put(hw + u"/pwm1"_s, "77");
        HelperOptions o = adminOptions();
        o.paths.nbfcRoot = root();
        HelperServer after(o);
        after.boottime = [this] { return boot; };
        QCOMPARE(after.handBackLeftManual().size(), 1);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
    }

    // The program itself, as the service and the launcher run it (environment instead of the real folders)
    void theProgram()
    {
        world();
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(u"SOLWIND_SYS"_s, root());
        env.insert(u"SOLWIND_HELPER_PLUGINS"_s, plugins());
        env.insert(u"SOLWIND_HELPER_CONFIG"_s, conf());
        env.insert(u"SOLWIND_HELPER_TESTING"_s, testing());
        env.insert(u"SOLWIND_HELPER_HELD"_s, held());
        QProcess p;
        p.setProcessEnvironment(env);
        put(hw + u"/pwm1_enable"_s, "1");
        p.start(QStringLiteral(HELPER_BIN), { u"--hand-back"_s });
        QVERIFY(p.waitForFinished(5000));
        QCOMPARE(p.exitCode(), 0);
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        // (a plugin that may not write any more, but the helper that died had its fans)
        plugin(hpPlugin(R"("untested")"));
        put(held() + u"/HP/hp-wmi-fan.plugin.json"_s, hpPlugin(R"("untested")"));
        put(hw + u"/pwm1_enable"_s, "1");
        p.start(QStringLiteral(HELPER_BIN), { u"--hand-back"_s });
        QVERIFY(p.waitForFinished(5000));
        QCOMPARE(file(u"pwm1_enable"_s), 2);
        QVERIFY(!noted());
        QByteArray other = hpPlugin();
        other.replace("\"HP/hp-wmi-fan\"", "\"HP/other\"");
        p.start(QStringLiteral(HELPER_BIN), { u"--install"_s });
        QVERIFY(p.waitForStarted());
        p.write(other);
        p.closeWriteChannel();
        QVERIFY(p.waitForFinished(5000));
        QCOMPARE(p.exitCode(), 0);
        QCOMPARE(read(plugins() + u"/HP/other.plugin.json"_s), other.trimmed());
        p.start(QStringLiteral(HELPER_BIN), { u"--what"_s });
        QVERIFY(p.waitForFinished(5000));
        QCOMPARE(p.exitCode(), 2);
    }
};

QTEST_GUILESS_MAIN(TstHelper)
#include "tst_helper.moc"
