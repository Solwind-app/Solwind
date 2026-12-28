// NbfcPlugin against the fake nbfc / pkexec / systemctl: one queue of fan commands with keys, the admin actions (the fans
// handed back first, holding, messages, quiet), a lost service, saved fixed speeds. Each test has its own fake world;
// nothing real is run.
#include "TestEnv.h"
#include "core/nbfc/NbfcPlugin.h"
#include "TestHost.h"

#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardPaths>

#include <ctime>
#include <memory>

using namespace Qt::StringLiterals;

class TstNbfcPlugin : public QObject
{
    Q_OBJECT

    std::unique_ptr<FakeWorld> w;
    std::unique_ptr<TestHost> host;
    std::unique_ptr<NbfcPlugin> p;

    Paths paths() const
    {
        Paths x;
        x.sysRoot = w->sysRoot();
        x.nbfcRoot = w->nbfcRoot();
        return x;
    }
    void startPlugin()
    {
        host->p = paths();
        p = std::make_unique<NbfcPlugin>(*host);
        p->start();
        QTRY_VERIFY(p->statusSeq() >= 1);
    }
    void read()
    {
        const quint64 seq = p->statusSeq();
        QTRY_VERIFY(p->statusSeq() == p->pollSeq());
        p->monitor().pollNow();
        QTRY_VERIFY(p->statusSeq() > seq);
    }
    // The nbfc / pkexec / systemctl calls, without the status reads, in order
    QStringList calls() const
    {
        QStringList out;
        for (const QByteArray &l : w->calls().split('\n')) {
            const QString s = QString::fromUtf8(l).section(u' ', 1);
            if (s.isEmpty() || s.startsWith(u"nbfc status"_s) || s.startsWith(u"nbfc config -l"_s)
                || s.startsWith(u"systemctl is-enabled"_s) || s.startsWith(u"systemctl show"_s) || s.startsWith(u"qs "_s))
                continue;
            out << s;
        }
        return out;
    }

private slots:
    void init()
    {
        p.reset();
        w = std::make_unique<FakeWorld>();
        w->applyToThisProcess();
        QVERIFY(QStandardPaths::findExecutable(u"nbfc"_s).startsWith(QStringLiteral(FAKE_DIR)));
        QVERIFY(QStandardPaths::findExecutable(u"pkexec"_s).startsWith(QStringLiteral(FAKE_DIR)));
        host = std::make_unique<TestHost>();
    }
    void cleanup() { p.reset(); }

    void basics()
    {
        startPlugin();
        QCOMPARE(p->id(), u"nbfc"_s);
        QVERIFY(p->trust() == FanPlugin::Trust::WriteTested);
        QCOMPARE(p->fans().size(), 2);
        QCOMPARE(p->fans()[0].name, u"CPU Fan"_s);
        QCOMPARE(p->blockedReason(), QString());
    }
    void speedsAndKeys()
    {
        startPlugin();
        int answered = 0;
        bool ok0 = false;
        p->setPercent(0, 40, [&](bool ok, const QString &) { ok0 = ok; ++answered; });
        p->setPercent(1, 50, [&](bool, const QString &) { ++answered; });
        p->setPercent(1, 55, [&](bool, const QString &) { ++answered; });   // replaces the waiting 50
        p->setAuto(0, [&](bool, const QString &) { ++answered; });
        QTRY_COMPARE(answered, 3);
        QVERIFY(ok0);
        QTRY_VERIFY(calls().size() == 3);
        QCOMPARE(calls(), (QStringList{ u"nbfc set -f 0 -s 40 ok"_s, u"nbfc set -f 1 -s 55 ok"_s, u"nbfc set -f 0 -a ok"_s }));
        read();
        QVERIFY(p->fans()[0].autoControl);
        QCOMPARE(p->fans()[1].target, 55.0);
    }
    // A config list or a recommendation that takes long (it may take 15 s) doesn't keep a speed or the hand-back waiting
    void fanCommandsDontWaitForLookups()
    {
        w->write(u"config-wait"_s, "");
        startPlugin();
        bool recommended = false;
        p->recommend([&](bool, const QStringList &) { recommended = true; });
        int answered = 0;
        p->setPercent(0, 40, [&](bool ok, const QString &) { QVERIFY(ok); ++answered; });
        p->releaseAll([&](bool ok, const QString &) { QVERIFY(ok); ++answered; });
        QTRY_COMPARE(answered, 2);
        QCOMPARE(calls(), (QStringList{ u"nbfc set -f 0 -s 40 ok"_s, u"nbfc set -a ok"_s }));
        QCOMPARE(p->monitor().cliListCode(), -1);                // (still at it)
        QVERIFY(!recommended);
        QFile::remove(w->cct() + u"/config-wait"_s);
        QTRY_VERIFY(recommended);
        QCOMPARE(p->monitor().cliListCode(), 0);                 // (the list first, then what is matched against it)
    }
    // The few quiet seconds after an admin action: by the time awake, not by the wall clock
    void clockIsNotTheWallClock()
    {
        startPlugin();
        timespec ts{};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        const qint64 up = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        QVERIFY2(p->now() >= up && p->now() - up < 5000, qPrintable(QString::number(p->now() - up)));
    }
    void failedCommandSaysWhy()
    {
        w->state(false, false, u"TestA"_s, 50, { { u"CPU Fan"_s } });
        startPlugin();
        QString err;
        bool done = false;
        p->setPercent(0, 40, [&](bool ok, const QString &e) { QVERIFY(!ok); err = e; done = true; });
        QTRY_VERIFY(done);
        QCOMPARE(err, u"Error: not running"_s);
        QCOMPARE(p->blockedReason(), u"The NBFC service is not running"_s);
    }
    void stopHandsBackFirst()
    {
        startPlugin();
        QSignalSpy lost(p.get(), &FanPlugin::serviceLost);
        w->write(u"pkexec-wait"_s, "");                        // the password dialog stays open for now
        p->setPercent(0, 40, nullptr);
        p->stopService();
        QVERIFY(p->holding());                                   // nothing written from now on
        QCOMPARE(p->message(), QString());                       // the action starts after the hand-back (as Nbfc.qml)
        QTRY_VERIFY(p->adminBusy() && w->calls().contains("pkexec nbfc stop"));
        QCOMPARE(p->message(), u"Waiting for admin permission…"_s);
        // The speed that was waiting, then the hand-back, then (and only then) the stop
        QCOMPARE(calls().mid(0, 3), (QStringList{ u"nbfc set -f 0 -s 40 ok"_s, u"nbfc set -a ok"_s, u"pkexec nbfc stop"_s }));
        QVERIFY(p->quiet());
        QFile::remove(w->cct() + u"/pkexec-wait"_s);
        QTRY_VERIFY(!p->holding());
        QCOMPARE(p->message(), QString());
        QTRY_VERIFY(!p->running());                            // (it polls right after the action)
        read();
        QCOMPARE(lost.count(), 0);                             // stopped by the user: not "lost"
    }
    void lostReportedOnlyWhenNothingExplainsIt()
    {
        startPlugin();
        QSignalSpy lost(p.get(), &FanPlugin::serviceLost);
        w->write(u"pkexec-wait"_s, "");
        p->setBoot(true);                                        // an admin action is running...
        QTRY_VERIFY(w->calls().contains("pkexec systemctl enable"));
        w->run(u"nbfc"_s, { u"stop"_s });            // ... and NBFC goes away meanwhile
        read();
        read();
        QCOMPARE(lost.count(), 0);                             // an action could explain it: not yet
        QFile::remove(w->cct() + u"/pkexec-wait"_s);
        QTRY_VERIFY(!p->adminBusy());
        read();
        QCOMPARE(lost.count(), 0);                             // and for 5 s after it
        p->now = [real = p->now] { return real() + 10000; };   // later than that
        read();
        QCOMPARE(lost.count(), 1);                             // NBFC didn't come back: now it's reported
        read();
        QCOMPARE(lost.count(), 1);
    }
    void quittingHoldsLost()
    {
        startPlugin();
        QSignalSpy lost(p.get(), &FanPlugin::serviceLost);
        p->setQuitting(true);
        w->run(u"nbfc"_s, { u"stop"_s });
        read();
        QCOMPARE(lost.count(), 0);
    }
    void cancelledSaysSo()
    {
        startPlugin();
        w->write(u"pkexec-cancel"_s, "");
        p->setBoot(true);
        QTRY_VERIFY(p->messageError());
        QCOMPARE(p->message(), u"Failed: Error executing command as another user: Not authorized (code 126)"_s);
        QVERIFY(!p->monitor().bootEnabled());
        QFile::remove(w->cct() + u"/pkexec-cancel"_s);
        p->setBoot(true);
        QTRY_VERIFY(p->monitor().bootEnabled());               // refreshed after the action
        QVERIFY(!p->messageError());
    }
    void readOnlyRestarts()
    {
        startPlugin();
        p->setReadOnly(true);
        QTRY_VERIFY(w->calls().contains("pkexec nbfc restart -r"));
        QTRY_VERIFY(p->readOnly());
        QCOMPARE(p->blockedReason(), u"NBFC is in read-only mode, fan speeds can't be written"_s);
        w->state(false, false, u"TestA"_s, 50, { { u"CPU Fan"_s } });
        read();
        read();
        p->setReadOnly(false);                                   // not running: only remembered for the next start
        QVERIFY(!p->readOnly());
        p->startService();
        QTRY_VERIFY(w->calls().contains("pkexec systemctl start nbfc_service\n"));
        QVERIFY(!calls().contains(u"pkexec nbfc start -r"_s));
    }
    void applyConfigHandsBackThenSwitches()
    {
        startPlugin();
        p->applyConfig(u"Test B; rm -rf x"_s);                   // the name is an argument, never shell text
        QTRY_VERIFY(!p->holding());
        const QStringList c = calls();
        QCOMPARE(c.value(0), u"nbfc set -a ok"_s);
        QCOMPARE(c.value(1), u"pkexec sh -c nbfc config -s \"$1\" && nbfc stop && systemctl start nbfc_service sh Test B; rm -rf x"_s);
        QFile f(w->cct() + u"/nbfc.json"_s);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains("Test B; rm -rf x"));
    }
    void startWhenNotRunningDoesntHandBack()
    {
        w->state(false, false, u"TestA"_s, 50, { { u"CPU Fan"_s } });
        startPlugin();
        p->stopService();                                        // not running: straight to the action
        QTRY_VERIFY(!p->holding());
        QCOMPARE(calls().value(0), u"pkexec nbfc stop"_s);
    }
    // NBFC runs as its systemd service wherever there is one: only systemd resets the EC after a crash (its ExecStopPost). Also
    // after a restart: `nbfc restart` would leave the new one outside, and the unit's own stop would end it
    void throughItsUnit_data()
    {
        QTest::addColumn<bool>("unit");                        // there is a nbfc_service
        QTest::addColumn<bool>("active");                      // and it runs the NBFC that runs
        QTest::addColumn<bool>("ro");
        QTest::addColumn<QStringList>("wanted");               // what start, restart, stop and another config run as root
        const QString config = u"sh -c nbfc config -s \"$1\" && %1 sh TestB"_s;
        // (its unit's stop resets the EC by the config chosen then: the old one)
        const QString stopped = u"sh -c systemctl stop nbfc_service && { nbfc config -s \"$1\"; r=$?; %1 && exit $r; } sh TestB"_s;
        QTest::newRow("its unit's") << true << true << false
            << QStringList{ u"systemctl start nbfc_service"_s, u"systemctl restart nbfc_service"_s, u"systemctl stop nbfc_service"_s,
                            stopped.arg(u"systemctl start nbfc_service"_s) };
        QTest::newRow("started past it") << true << false << false
            << QStringList{ u"systemctl start nbfc_service"_s, u"sh -c nbfc stop && systemctl start nbfc_service"_s, u"nbfc stop"_s,
                            config.arg(u"nbfc stop && systemctl start nbfc_service"_s) };
        QTest::newRow("no unit") << false << false << false
            << QStringList{ u"nbfc start"_s, u"nbfc restart"_s, u"nbfc stop"_s, config.arg(u"nbfc restart"_s) };
        QTest::newRow("read-only") << true << true << true
            << QStringList{ u"nbfc start -r"_s, u"sh -c systemctl stop nbfc_service && nbfc start -r"_s, u"systemctl stop nbfc_service"_s,
                            stopped.arg(u"nbfc start -r"_s) };
        QTest::newRow("read-only, no unit") << false << false << true
            << QStringList{ u"nbfc start -r"_s, u"nbfc restart -r"_s, u"nbfc stop"_s, config.arg(u"nbfc restart -r"_s) };
    }
    void throughItsUnit()
    {
        QFETCH(bool, unit);
        QFETCH(bool, active);
        QFETCH(bool, ro);
        QFETCH(QStringList, wanted);
        for (int i = 0; i < 4; ++i) {
            p.reset();
            init();
            if (!unit) w->write(u"no-unit"_s, "");
            w->write(u"unit"_s, active && i > 0 ? "active" : "inactive");
            w->state(i > 0, ro, u"TestA"_s, 50, { { u"CPU Fan"_s } });
            startPlugin();
            if (i == 0) { p->setReadOnly(ro); p->startService(); }
            else if (i == 1) p->restartService(ro);
            else if (i == 2) p->stopService();
            else p->applyConfig(u"TestB"_s);
            QVERIFY(p->adminBusy() || p->holding());
            QTRY_VERIFY(!p->adminBusy() && !p->holding());
            const QStringList asRoot = calls().filter(u"pkexec "_s);
            QCOMPARE(asRoot, QStringList{ u"pkexec "_s + wanted[i] });
            QVERIFY(!p->messageError());
            QVERIFY(p->restartHint().contains(u"`sudo systemctl start nbfc_service`"_s));
            // Nothing looks after the fans if that one crashes: said
            QCOMPARE(p->message().contains(u"if it crashes"_s), !unit && !ro && i != 2);
            read();
            QCOMPARE(p->running(), i != 2);
        }
    }
    void releaseAllIsNeverReplaced()
    {
        startPlugin();
        int done = 0;
        p->releaseAll([&](bool, const QString &) { ++done; });
        p->releaseAll([&](bool, const QString &) { ++done; });
        QTRY_COMPARE(done, 2);
    }
    void savedFixedSpeeds()
    {
        startPlugin();
        auto ask = [&] {
            bool r = false, got = false;
            p->willRestoreFixedSpeeds([&](bool v) { r = v; got = true; });
            [&] { QTRY_VERIFY(got); }();
            return r;
        };
        w->write(u"saved.json"_s, "{\"TargetFanSpeeds\": [-1, -1]}");
        QVERIFY(!ask());
        w->write(u"saved.json"_s, "{\"TargetFanSpeeds\": [-1, 40]}");
        QVERIFY(ask());
        w->write(u"saved.json"_s, "{\"TargetFanSpeeds\": [\"0\"]}");    // Number("0") >= 0
        QVERIFY(ask());
        w->write(u"saved.json"_s, "{\"TargetFanSpeeds\": \"x\"}");
        QVERIFY(!ask());
        w->write(u"saved.json"_s, "not json");
        QVERIFY(!ask());
        QFile::remove(w->cct() + u"/saved.json"_s);
        QVERIFY(!ask());
    }
    void recommendMessage()
    {
        startPlugin();
        bool done = false;
        p->recommend([&](bool ok, const QStringList &f) { QVERIFY(ok); QVERIFY(f.isEmpty()); done = true; });
        QTRY_VERIFY(done);
        QCOMPARE(p->message(), u"No recommendation found"_s);
        // NBFC goes by the laptop's name only: said with the answer
        w->write(u"recommend.txt"_s, "TestB\n");
        QTRY_VERIFY(p->configs().contains(u"TestB"_s));
        done = false;
        p->recommend([&](bool ok, const QStringList &f) { QVERIFY(ok); QCOMPARE(f, QStringList{ u"TestB"_s }); done = true; });
        QTRY_VERIFY(done);
        QVERIFY2(p->message().contains(u"only have a name like"_s), qPrintable(p->message()));
        QVERIFY(!p->messageError());
    }
};

QTEST_GUILESS_MAIN(TstNbfcPlugin)
#include "tst_nbfcplugin.moc"
