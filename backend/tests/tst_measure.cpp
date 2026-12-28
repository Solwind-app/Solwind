// solwind plugin measure (src/cli/Measure) against solwind-helper (helper/HelperServer) in this process, on a fake /sys
// with fans that follow the speeds written: the result and the file it changes, and every way to end without one. Time is
// the test's: each second the command waits is one second of the helper's clocks and of the fans.
#include "TestEnv.h"
#include "cli/Measure.h"
#include "core/I18n.h"
#include "fan/RootFiles.h"
#include "helper/HelperServer.h"

#include <QDir>
#include <QElapsedTimer>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <functional>
#include <memory>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
// As a person may have left it: odd spaces, "minPercent" also in the text, no newline at the end
const QByteArray draft = QByteArray(R"({ "solwind": 1, "id": "ASUS/asus-fan",	"kind": "fan", "version": "0.1.0",
  "description": "TEXT",
  "fan": { "trust": "untested", "hwmon": { "name": "asus" },
    "mode": { "file": "pwm1_enable", "manual": 1, "auto": 2 },
    "fans": [ { "name": "CPU Fan", "pwm": "pwm1", "rpm": "fan1_input" },
              { "name": "GPU Fan", "pwm": "pwm2", "rpm": "fan2_input" } ],
    "pwmMax": 255,   "minPercent" :  100 , "temperature": "cpu" } })").replace("TEXT", "set \\\"minPercent\\\": 100 first {");   // (moc can't read \\\" in a raw string)

struct Fan {
    int stopsBelow = 0;                    // % at which it still turns
    int startsAt = 0;                      // % it needs to start from a standstill
    int onAutomatic = 0;                   // RPM the firmware lets it run at
    bool deaf = false;                     // the driver takes speeds and does nothing
    int belowFull = 0;                     // RPM: the driver knows 100 % and this, whatever lower speed is asked
    int atLeast = 0;                       // RPM the firmware doesn't go below
    int noise = 0;                         // % the RPM is off, up and down in turn
    bool dead = false;                     // once stopped it never starts again
    int late = 0;                          // below stopsBelow it still turns for so many seconds
    int twitches = 0;                      // below startsAt it still turns from a standstill, for so many seconds
    int flickersBelow = 0, every = 2;      // below this % each so many seconds one reading is 0
    int rpm = 2000;
    int below = 0, twitching = 0;          // seconds of those two
};
}

class TstMeasure : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> d;
    std::unique_ptr<HelperServer> h;
    I18n i18n;
    QString hw, file;
    qint64 t = 1'000'000, boot = 50'000'000'000'000;
    QList<Fan> fans;
    int seconds = 0, lowestPwm = 255;
    bool sleeping = false;                 // the computer is about to sleep
    std::function<void(int second)> then;  // what else happens in that second
    QStringList asked;
    QList<bool> answers;                   // to the questions, in order (none left: yes)
    QString out, err;

    QString root() const { return d->path(); }
    static void put(const QString &path, const QByteArray &v) { FakeWorld::writeAt(path, v); }
    static QByteArray read(const QString &path)
    {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    int num(const QString &f) const { return read(hw + u'/' + f).trimmed().toInt(); }
    bool automatic() const { return num(u"pwm1_enable"_s) == 2; }
    void temp(double c) { put(root() + u"/sys/class/hwmon/hwmon1/temp1_input"_s, c > 0 ? QByteArray::number(int(c * 1000)) : "x"); }
    QString copy() const { return root() + u"/etc/plugins/ASUS/asus-fan.plugin.json"_s; }
    void plugin(const QByteArray &json)
    {
        put(file, json);
        put(copy(), json);
    }
    void startHelper()
    {
        HelperOptions o;
        o.paths.sysRoot = o.paths.nbfcRoot = root();
        o.pluginDir = root() + u"/etc/plugins"_s;
        o.configFile = root() + u"/etc/helper.conf"_s;
        o.testingDir = root() + u"/run/testing"_s;
        o.heldDir = root() + u"/run/held"_s;
        o.owner = ::getuid();
        h = std::make_unique<HelperServer>(o);
        h->now = [this] { return t; };
        h->boottime = [this] { return boot; };
        h->sessionActive = h->sessionOpen = [](uid_t) { return true; };
        QVERIFY(h->listenPath(root() + u"/helper.sock"_s));
    }
    void world(const QList<Fan> &both = { {}, {} })
    {
        h.reset();
        d = std::make_unique<QTemporaryDir>();
        fans = both;
        seconds = 0;
        lowestPwm = 255;
        then = nullptr;
        sleeping = false;
        asked.clear();
        answers.clear();
        hw = root() + u"/sys/class/hwmon/hwmon3"_s;
        file = root() + u"/home/asus-fan.plugin.json"_s;
        put(hw + u"/name"_s, "asus\n");
        put(hw + u"/pwm1_enable"_s, "2\n");
        for (const char *f : { "/pwm1", "/pwm2" }) put(hw + QLatin1String(f), "0\n");
        for (const char *f : { "/fan1_input", "/fan2_input" }) put(hw + QLatin1String(f), "2000\n");
        put(root() + u"/sys/class/hwmon/hwmon1/name"_s, "k10temp\n");
        temp(45);
        put(root() + u"/sys/class/dmi/id/board_name"_s, "FX507ZM\n");
        plugin(draft);
        put(root() + u"/etc/helper.conf"_s, "{\"allow\": [" + QByteArray::number(::getuid()) + "]}");
        put(root() + u"/run/testing/ASUS/asus-fan"_s, rootfiles::bootId() + '\n' + QByteArray::number(boot - 1000));
        qputenv("SOLWIND_HELPER_SOCKET", QFile::encodeName(root() + u"/helper.sock"_s));
        startHelper();
    }
    // One second of the laptop: the fans after what is written, the helper's check
    void second()
    {
        ++seconds;
        for (int i = 0; i < fans.size(); ++i) {
            Fan &f = fans[i];
            const int pwm = num(u"pwm%1"_s.arg(i + 1)), percent = int(pwm / 2.55 + 0.5);
            std::optional<int> reads;
            if (automatic()) f.rpm = f.onAutomatic;
            else {
                lowestPwm = std::min(lowestPwm, pwm);
                f.below = percent < f.stopsBelow ? f.below + 1 : 0;
                if (percent >= f.startsAt) f.twitching = 0;
                else if (f.rpm == 0 && f.twitches > 0) f.twitching = f.twitches + 1;
                bool runs = f.rpm > 0 ? f.below <= f.late : !f.dead && percent >= std::max(f.startsAt, f.stopsBelow);
                if (f.twitching > 0) runs = --f.twitching > 0;
                f.rpm = !runs ? 0 : f.deaf ? 5000 : f.belowFull > 0 && percent < 100 ? f.belowFull : std::max(percent * 50, f.atLeast);
                f.rpm += f.rpm * (seconds / 3 % 2 ? f.noise : -f.noise) / 100;
                if (percent < f.flickersBelow && seconds % f.every == 0) reads = 0;
            }
            put(hw + u"/fan%1_input"_s.arg(i + 1), QByteArray::number(reads.value_or(f.rpm)) + '\n');
        }
        if (then) then(seconds);
        t += 1000;
        boot += 1'000'000'000;
        if (h) h->tick();
        QCoreApplication::processEvents();
    }
    int measureIt()
    {
        out.clear();
        err.clear();
        QTextStream o(&out), e(&err);
        measure::Options opt;
        opt.paths.sysRoot = opt.paths.nbfcRoot = root();
        opt.file = file;
        opt.helperDir = root() + u"/etc/plugins"_s;
        opt.lang = u"en"_s;
        opt.yes = [this](const QString &q) { asked << q; return answers.isEmpty() || answers.takeFirst(); };
        opt.sleeps = [this] { return sleeping; };
        opt.wait = [this](int ms) { for (int s = 0; s < ms / 1000; ++s) second(); };
        const int rc = measure::run(opt, i18n, o, e);
        return rc;
    }
    // Nothing written, the fans on automatic by the time it returns (the lock that holds a sleep back goes then)
    bool noResult(const QString &why)
    {
        const int rc = measureIt();
        const bool as = rc == 1 && read(file) == draft && automatic() && err.contains(why) && (!h || !h->hasLease());
        if (!as) qWarning().noquote() << rc << out << err;
        return as;
    }
    static QByteArray with(const char *percent) { return QByteArray(draft).replace("\"minPercent\" :  100 ", QByteArray("\"minPercent\" :  ") + percent + ' '); }

private slots:
    void initTestCase() { qputenv("SOLWIND_LANG", "en"); }

    // Fans that turn down to 30 %: 40, only that number changes in the file, whose rights stay; root's copy isn't touched
    void result()
    {
        world();
        QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner);
        const QByteArray roots = read(copy());
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("40"));
        QVERIFY(read(file).contains("\"trust\": \"untested\""));
        QCOMPARE(QFile::permissions(file) & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());
        QCOMPARE(read(copy()), roots);
        QCOMPARE(QDir(root() + u"/home"_s).entryList(QDir::Files | QDir::Hidden).size(), 1);
        QCOMPARE(lowestPwm, 77);
        QVERIFY(automatic());
        QVERIFY(!h->hasLease());
        QCOMPARE(asked.size(), 2);
        QVERIFY(out.contains(u"start from a standstill"_s));
        QVERIFY(out.contains(u"solwind helper install"_s));
        QVERIFY(err.isEmpty());
        QVERIFY2(seconds < 600, qPrintable(QString::number(seconds)));
        // The changed file isn't the helper's: installed again first
        QCOMPARE(measureIt(), 1);
        QVERIFY(err.contains(u"solwind helper install"_s));
        // And the helper lets a minute pass between two measurements
        plugin(draft);
        QVERIFY(noResult(u"allows the next one in 60 seconds"_s));
        boot += 60'000'000'000;
        QVERIFY2(measureIt() == 0, qPrintable(err));
    }
    // One fan stops at 40 %: 100 % at once, the result is a step above the 50 % both turned at, held once more
    void aFanStops()
    {
        world({ {}, { .stopsBelow = 45 } });
        bool full = false;
        then = [&](int) { full = full || (fans[1].rpm > 4900 && lowestPwm < 105); };
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QVERIFY(full);
        QCOMPARE(read(file), with("60"));
        QCOMPARE(lowestPwm, 102);
        QVERIFY(automatic());
        // Just below full speed: nothing to gain
        world({ {}, { .stopsBelow = 95 } });
        QVERIFY(noResult(u"has to stay 100"_s));
    }
    void startingNeedsMore()
    {
        world({ { .startsAt = 55 }, {} });
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("60"));
        QVERIFY2(seconds < 600, qPrintable(QString::number(seconds)));
        world({ { .startsAt = 95 }, {} });
        QVERIFY(noResult(u"don't start reliably"_s));
        // The longest way there is stays within the helper's ten minutes
        world({ { .stopsBelow = 35, .startsAt = 65 }, {} });
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("70"));
        QVERIFY2(seconds < 600, qPrintable(QString::number(seconds)));
    }
    // Not every fan was seen starting from a standstill: not below the 50 % from which on Solwind notices one that stands
    void startNotSeen()
    {
        world({ { .startsAt = 55, .onAutomatic = 1800 }, { .onAutomatic = 1800 } });
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("50"));
        QVERIFY(out.contains(u"wasn't tried"_s));
        QVERIFY(out.contains(u"not less than 50 %"_s));
        world({ {}, { .startsAt = 55, .onAutomatic = 1800 } });
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("50"));
        QVERIFY(out.contains(u"Not every fan stopped"_s));
        QVERIFY(out.contains(u"not less than 50 %"_s));
        // (one whose RPM can't be read there wasn't seen standing)
        world();
        then = [&](int) { if (automatic()) put(hw + u"/fan2_input"_s, "x"); };
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("50"));
        // Already above it
        world({ { .onAutomatic = 1800 }, { .stopsBelow = 45, .onAutomatic = 1800 } });
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("60"));
        QVERIFY(!out.contains(u"not less than"_s));
    }
    // A fan that turns by fits and starts reads 0 now and then: that speed is out
    void flickers()
    {
        for (int every : { 2, 3, 5 }) {
            world({ { .onAutomatic = 1800 }, { .onAutomatic = 1800, .flickersBelow = 55, .every = every } });
            QVERIFY2(measureIt() == 0, qPrintable(err));
            QCOMPARE(read(file), with("70"));
        }
    }
    // One that stops only after a while: the result is held for two minutes, and a step more where it stopped
    void stopsLate_data()
    {
        QTest::addColumn<int>("below");
        QTest::addColumn<int>("late");
        QTest::addColumn<QByteArray>("result");                 // ("": none)
        QTest::newRow("45, 90 s") << 45 << 90 << QByteArray("50");
        QTest::newRow("55, 70 s") << 55 << 70 << QByteArray("60");
        QTest::newRow("55, 90 s") << 55 << 90 << QByteArray("60");
        QTest::newRow("65, 70 s") << 65 << 70 << QByteArray("70");
        QTest::newRow("no time left") << 95 << 100 << QByteArray();
    }
    void stopsLate()
    {
        QFETCH(int, below);
        QFETCH(int, late);
        QFETCH(QByteArray, result);
        for (int onAutomatic : { 1800, 0 }) {
            world({ { .onAutomatic = onAutomatic }, { .stopsBelow = below, .onAutomatic = onAutomatic, .late = late } });
            // (stopped on automatic such a fan never starts, which shows earlier)
            if (result.isEmpty()) QVERIFY(noResult(onAutomatic > 0 ? u"no time is left"_s : u"don't start reliably"_s));
            else {
                QVERIFY2(measureIt() == 0, qPrintable(err));
                QCOMPARE(read(file), with(result));
            }
            QVERIFY2(seconds < 600, qPrintable(QString::number(seconds)));
        }
    }
    // A fan that only twitches when it has to start didn't start; and the firmware may take the fans back meanwhile
    void startDoesNotLast()
    {
        world({ {}, { .startsAt = 55, .twitches = 3 } });
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QVERIFY(out.contains(u"40 %: they start from a standstill"_s));
        QCOMPARE(read(file), with("50"));
        world({ { .onAutomatic = 2500 }, { .onAutomatic = 2500 } });
        then = [&](int s) { if (s == 300) put(hw + u"/pwm1_enable"_s, "2\n"); };
        QVERIFY(noResult(u"changed the fans' mode"_s));
        QVERIFY(out.contains(u"once more"_s));
    }
    // ---------- no result, the file as it was, the fans on automatic ----------
    void deafDriver()
    {
        world({ { .deaf = true }, { .deaf = true } });
        QVERIFY(noResult(u"doesn't follow the speeds"_s));
        world({ {}, { .deaf = true } });
        QVERIFY(noResult(u"GPU Fan is as fast at 30 % as at 100 %"_s));
        // A reading that fails at the end of the lowest step doesn't make it slower
        for (int at : { 163, 164, 165 }) {
            world({ { .deaf = true }, {} });
            then = [&, at](int s) { if (s == at) put(hw + u"/fan1_input"_s, "x"); };
            QVERIFY2(noResult(u"CPU Fan is as fast at 30 % as at 100 %"_s), qPrintable(QString::number(at)));
        }
    }
    // It takes 100 %, and one speed for all the others. Not to be mixed up with a fan that follows down to the firmware's own
    // lowest speed, whose RPM isn't steady
    void onlyFullSpeed()
    {
        for (int noise : { 0, 4 }) {
            world({ {}, { .belowFull = 3000, .noise = noise } });
            QVERIFY(noResult(u"GPU Fan is as fast at 30 % as at 90 %"_s));
        }
        world({ { .onAutomatic = 1800, .atLeast = 3500, .noise = 5 }, { .onAutomatic = 1800, .noise = 5 } });
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("50"));
        // (another fan stopped before there was enough to compare)
        world({ { .stopsBelow = 55 }, { .atLeast = 4300 } });
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("70"));
    }
    void deadFan()
    {
        world({ {}, { .stopsBelow = 45, .dead = true } });
        QVERIFY(noResult(u"GPU Fan stopped and doesn't turn again"_s));
        QVERIFY(!err.contains(u"CPU Fan"_s));
        QCOMPARE(lowestPwm, 102);
        // From the start: nothing below 100 % is written
        world({ {}, { .stopsBelow = 101 } });
        QVERIFY(noResult(u"GPU Fan doesn't turn at 100 %"_s));
        QCOMPARE(lowestPwm, 255);
    }
    void rpmUnreadable()
    {
        for (int from : { 0, 40 }) {
            world();
            then = [&](int s) { if (s > from) put(hw + u"/fan2_input"_s, "x"); };
            QVERIFY(noResult(u"can't be read"_s));
        }
        // One reading that fails is nothing yet, two in a row are; also at the end of the 100 %
        world();
        then = [&](int s) { if (s == 14) put(hw + u"/fan2_input"_s, "x"); };
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("40"));
        world();
        then = [&](int s) { if (s == 40 || s == 42) put(hw + u"/fan2_input"_s, "x"); };
        QVERIFY2(measureIt() == 0, qPrintable(err));
        QCOMPARE(read(file), with("40"));
        world();
        then = [&](int s) { if (s == 40 || s == 41) put(hw + u"/fan2_input"_s, "x"); };
        QVERIFY(noResult(u"GPU Fan can't be read any more"_s));
    }
    void somethingElseTakesTheFans()
    {
        world({ { .onAutomatic = 2500 }, { .onAutomatic = 2500 } });
        then = [&](int s) { if (s == 40) put(hw + u"/pwm1_enable"_s, "2\n"); };
        QVERIFY(noResult(u"changed the fans' mode"_s));
    }
    void heat()
    {
        world();
        bool full = false;
        then = [&](int s) {
            if (s == 50) temp(76);
            if (s == 60) { full = !automatic() && num(u"pwm1"_s) == 255 && num(u"pwm2"_s) == 255; temp(55); }
        };
        QVERIFY(noResult(u"too warm"_s));
        QVERIFY(full);
        world();
        then = [&](int s) { if (s == 50) temp(0); if (s == 60) temp(50); };
        QVERIFY(noResult(u"can't be read any more"_s));
        // 100 % can't be written: automatic, and not said to run at 100 %
        world();
        then = [&](int s) { if (s == 50) { temp(76); QFile::setPermissions(hw + u"/pwm1"_s, QFile::ReadOwner); } };
        QVERIFY(noResult(u"100 % couldn't be written"_s));
        QVERIFY(!err.contains(u"run at 100 %"_s));
    }
    // The laptop sleeps, or the helper goes: said, and not taken for a measurement. Whether systemd gave the fans back
    // after a helper that died isn't known here
    void interrupted()
    {
        world();
        then = [&](int s) { if (s == 50) boot += 60'000'000'000; };
        QVERIFY(noResult(u"ended the measurement"_s));
        world();
        then = [&](int s) { if (s == 50) h.reset(); };
        QVERIFY(noResult(u"can't tell what the fans do now"_s));
        QVERIFY(!err.contains(u"ended the measurement"_s));
        // (told in time: the fans are back before it sleeps, in the second it hears of it)
        world();
        then = [&](int s) { sleeping = s >= 50; };
        QVERIFY(noResult(u"goes to sleep"_s));
        QVERIFY(seconds <= 51);
        // (started again meanwhile by the next request: it knows of no lease)
        world();
        then = [&](int s) { if (s == 45) { h.reset(); startHelper(); } };
        QVERIFY(noResult(u"can't tell what the fans do now"_s));
    }
    // ---------- it doesn't begin ----------
    void refused_data()
    {
        QTest::addColumn<QByteArray>("from");
        QTest::addColumn<QByteArray>("to");
        QTest::addColumn<QString>("why");
        QTest::newRow("tested") << QByteArray(R"("untested")") << QByteArray(R"("writeTested", "testedBoards": ["X"])") << u"Only an untested"_s;
        QTest::newRow("read only") << QByteArray(R"("untested")") << QByteArray(R"("readOnly")") << u"Only an untested"_s;
        QTest::newRow("unsafe board") << QByteArray(R"("untested")") << QByteArray(R"("untested", "unsafeBoards": ["FX507ZM"])") << u"unsafeBoards"_s;
        QTest::newRow("no rpm") << QByteArray(R"(, "rpm": "fan2_input")") << QByteArray() << u"\"rpm\""_s;
        QTest::newRow("the same rpm twice") << QByteArray(R"("fan2_input")") << QByteArray(R"("fan1_input")") << u"of its own"_s;
        QTest::newRow("no driver") << QByteArray(R"("name": "asus")") << QByteArray(R"("name": "other")") << u"driver isn't"_s;
        QTest::newRow("not valid") << QByteArray(R"("solwind": 1)") << QByteArray(R"("solwind": 2)") << u"Not valid"_s;
    }
    void refused()
    {
        QFETCH(QByteArray, from);
        QFETCH(QByteArray, to);
        QFETCH(QString, why);
        world();
        QVERIFY(draft.contains(from));
        const QByteArray json = QByteArray(draft).replace(from, to);
        plugin(json);
        QCOMPARE(measureIt(), 1);
        QVERIFY2(err.contains(why), qPrintable(err));
        QVERIFY(asked.isEmpty());
        QCOMPARE(read(file), json);
        QCOMPARE(seconds, 0);
        QVERIFY(automatic());
    }
    void refusedHere()
    {
        world();
        temp(60);
        QVERIFY(noResult(u"Too warm to begin"_s));
        temp(0);
        QVERIFY(noResult(u"nothing is measured without it"_s));
        temp(45);
        answers = { false };
        QCOMPARE(measureIt(), 1);
        QCOMPARE(seconds, 0);
        QFile::remove(root() + u"/run/testing/ASUS/asus-fan"_s);
        QVERIFY(noResult(u"solwind helper test ASUS/asus-fan"_s));
        // Solwind has the fans
        world();
        QLocalSocket s;
        s.connectToServer(root() + u"/helper.sock"_s);
        QVERIFY(s.waitForConnected(2000));
        s.write("{\"op\":\"hello\",\"protocol\":1}\n{\"op\":\"claim\",\"plugin\":\"ASUS/asus-fan\",\"sha256\":\""
                + QCryptographicHash::hash(draft, QCryptographicHash::Sha256).toHex() + "\"}\n");
        QTRY_VERIFY(h->hasLease());
        const QByteArray before = read(file);
        QCOMPARE(measureIt(), 1);
        QVERIFY(err.contains(u"solwind quit"_s));
        QCOMPARE(read(file), before);
        s.abort();
        QTRY_VERIFY(!h->hasLease());
        h.reset();
        QVERIFY(noResult(u"solwind-helper.socket"_s));
        // Root's copy given as the file
        world();
        file = copy();
        QVERIFY(noResult(u"give your own file"_s));
    }
    // A helper that doesn't know "measure" gives an ordinary lease: no speed is asked of it. That it is given back is waited
    // for, but not long
    void olderHelper_data()
    {
        QTest::addColumn<int>("late");
        QTest::newRow("answers late") << 300;
        QTest::newRow("never") << 3600'000;
    }
    void olderHelper()
    {
        QFETCH(int, late);
        world();
        h.reset();
        QLocalServer old;
        QByteArrayList ops;
        connect(&old, &QLocalServer::newConnection, this, [&] {
            QLocalSocket *s = old.nextPendingConnection();
            connect(s, &QLocalSocket::readyRead, this, [&ops, late, s] {
                while (s->canReadLine()) {
                    ops << QJsonDocument::fromJson(s->readLine()).object().value(u"op"_s).toString().toLatin1();
                    QTimer::singleShot(ops.last() == "release" ? late : 0, s, [s] { s->write("{\"ok\":true,\"protocol\":1}\n"); });
                }
            });
        });
        QLocalServer::removeServer(root() + u"/helper.sock"_s);
        QVERIFY(old.listen(root() + u"/helper.sock"_s));
        QElapsedTimer took;
        took.start();
        QVERIFY(noResult(u"older Solwind's"_s));
        QVERIFY2(took.elapsed() >= 300 && took.elapsed() < 4000, qPrintable(QString::number(took.elapsed())));
        QCOMPARE(ops, (QByteArrayList{ "hello", "claim", "release" }));
        QCOMPARE(seconds, 0);
    }
    // ---------- the file ----------
    void onlyAfterAYes()
    {
        world();
        answers = { true, false };
        QCOMPARE(measureIt(), 0);
        QCOMPARE(read(file), draft);
        // Changed while the fans were measured: left alone
        world();
        const QByteArray edited = QByteArray(draft).replace("0.1.0", "0.2.0");
        then = [&](int s) { if (s == 100) put(file, edited); };
        QCOMPARE(measureIt(), 1);
        QCOMPARE(read(file), edited);
        QVERIFY(err.contains(u"40"_s));
        // It can't be written: whole as it was
        world();
        then = [&](int s) { if (s == 100) QFile::setPermissions(root() + u"/home"_s, QFile::ReadOwner | QFile::ExeOwner); };
        QCOMPARE(measureIt(), 1);
        QCOMPARE(read(file), draft);
        QFile::setPermissions(root() + u"/home"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    void minPercentInTheText()
    {
        QCOMPARE(measure::withMinPercent(draft, 40), std::optional(with("40")));
        QCOMPARE(measure::withMinPercent("{\"fan\":{\"minPercent\":100}}", 50), std::optional<QByteArray>("{\"fan\":{\"minPercent\":50}}"));
        QCOMPARE(measure::withMinPercent("{\"fan\":{\"minPercent\":1e2}}\n", 50), std::optional<QByteArray>("{\"fan\":{\"minPercent\":50}}\n"));
        // Line ends and a byte order mark stay; of two "fan" objects only the last one counts, as for the reader
        QCOMPARE(measure::withMinPercent("\xEF\xBB\xBF{\"fan\":{\r\n\"minPercent\"\r\n:\r\n100\r\n}}\r\n", 40),
                 std::optional<QByteArray>("\xEF\xBB\xBF{\"fan\":{\r\n\"minPercent\"\r\n:\r\n40\r\n}}\r\n"));
        QVERIFY(!measure::withMinPercent("{\"fan\":{\"minPercent\":100},\"fan\":{}}", 40));
        QCOMPARE(measure::withMinPercent("{\"fan\":{},\"fan\":{\"minPercent\":100}}", 40),
                 std::optional<QByteArray>("{\"fan\":{},\"fan\":{\"minPercent\":40}}"));
        // Not in "fan" itself, twice, written with an escape, not a number: not guessed
        for (const char *json : { "{\"minPercent\":100,\"fan\":{}}", "{\"fan\":{\"x\":{\"minPercent\":100}}}", "{\"fan\":{\"minPercent\":100,\"minPercent\":90}}",
                                  "{\"fan\":{\"min\\u0050ercent\":100}}", "{\"fan\":{\"minPercent\":\"100\"}}", "{\"fan\":{\"minPercent\":", "", "\"" })
            QVERIFY2(!measure::withMinPercent(json, 50), json);
    }
};

QTEST_GUILESS_MAIN(TstMeasure)
#include "tst_measure.moc"
