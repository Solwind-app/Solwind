// FanController: a test or more per rule (writing only when it may, applying a setting, "did it take", failed
// speeds, temperatures, the safety limit, curves, handing back, max fan, another config, quitting), on an in-process
// fake plugin whose commands and reads the test steps by hand, and a hand-moved clock.
#include "FakePlugin.h"
#include "core/FanController.h"
#include "core/WriteBlocked.h"
#include "core/I18n.h"

#include <QSignalSpy>
#include <QTest>

#include <cmath>
#include <ctime>
#include <limits>

using namespace Qt::StringLiterals;

namespace {
constexpr double NaN = std::numeric_limits<double>::quiet_NaN();

FanSt fixedSt(double f)
{
    FanSt s;
    s.mode = 1;
    s.fixed = f;
    s.curve = { { 45, 20 }, { 85, 100 } };
    return s;
}
FanSt curveSt(QList<CurvePoint> pts, bool smooth = true, int hyst = 3, const QString &src = u"cpu"_s)
{
    FanSt s;
    s.mode = 2;
    s.curve = std::move(pts);
    s.smooth = smooth;
    s.hyst = hyst;
    s.src = src;
    return s;
}
FanSt autoSt()
{
    FanSt s;
    s.mode = 0;
    return s;
}

struct Rig {
    FakePlugin p;
    I18n i18n;
    FanController c{ p, i18n };
    qint64 t = 1'000'000'000;
    double gpu = NaN;
    explicit Rig(int fans = 2) : p(fans)
    {
        c.awake = c.withSleep = c.now = [this] { return t; };
        c.gpuTemp = [this] { return gpu; };
    }
    // One status read as the daemon handles it: read, then max fan's end, then the loop
    void round() { p.read(); c.checkBoost(); c.control(); }
    void temp(double v) { p.driverTemp = v; for (auto &f : p.fanList) f.temp = v; }
};
} // namespace

class TstControl : public QObject
{
    Q_OBJECT
private slots:
    // ---------- a new setting: applied at once, Auto hands the fan back ----------
    void applyFixed()
    {
        Rig r;
        r.c.applyTarget(0, fixedSt(0.4));
        QCOMPARE(r.p.pending(), QStringList{ u"spd 0 40"_s });
        QVERIFY(r.c.needsSensors() && r.c.controlling());
    }
    // After waking up a driver can still say a speed its firmware dropped (asus-wmi's curves): written again, once
    void writtenAgainAfterWakingUp()
    {
        Rig r;
        r.temp(50);
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.finishAll();
        r.round();
        r.round();
        r.p.log.clear();
        r.round();
        QVERIFY(!r.p.log.join(u' ').contains(u"spd"_s));
        r.c.wokeUp();
        r.round();
        QCOMPARE(r.p.pending(), QStringList{ u"spd 0 40"_s });
        r.p.finishAll();
        r.round();
        r.round();
        QVERIFY(r.p.pending().isEmpty());
    }
    // A plugin with full speed only: a setting saved with another one (a profile, an older plugin) is no speed there
    void noSpeedsToSet()
    {
        Rig r;
        r.p.speeds = false;
        r.c.applyTarget(0, fixedSt(0.4));
        r.round();
        QCOMPARE(r.p.log, QStringList{ u"auto 0"_s });
        QVERIFY(!r.c.controlling());
        QVERIFY(r.c.setBoost(5));
        QVERIFY(r.p.log.contains(u"spd 0 100"_s));
    }
    void applyAuto()
    {
        Rig r;
        r.c.applyTarget(1, autoSt());
        QCOMPARE(r.p.pending(), QStringList{ u"auto 1"_s });
        r.c.applyTarget(-1, autoSt());
        QCOMPARE(r.p.pending(), (QStringList{ u"auto 1"_s, u"auto all"_s }));
        QVERIFY(!r.c.controlling());
        r.c.applyTarget(-1, fixedSt(0.5));                    // -1: every current fan
        QCOMPARE(r.c.targetFans(), (QList<int>{ 0, 1 }));
    }

    // ---------- nothing written while the driver is down, read-only, holding or not trusted ----------
    void noWritesWhenNotPossible_data()
    {
        QTest::addColumn<int>("which");
        QTest::newRow("not running") << 0;
        QTest::newRow("read-only") << 1;
        QTest::newRow("holding") << 2;
        QTest::newRow("trust read-only") << 3;
        QTest::newRow("trust untested") << 4;
        QTest::newRow("quitting") << 5;
    }
    void noWritesWhenNotPossible()
    {
        QFETCH(int, which);
        Rig r;
        if (which == 0) r.p.isRunning = false;
        if (which == 1) r.p.isReadOnly = true;
        if (which == 2) r.p.isHolding = true;
        if (which == 3) r.p.trustLevel = FanPlugin::Trust::ReadOnly;
        if (which == 4) r.p.trustLevel = FanPlugin::Trust::Untested;
        if (which == 5) r.c.quit([](const FanController::QuitResult &) {});
        r.p.log.clear();
        r.c.applyTarget(0, fixedSt(0.4));
        r.round();
        QVERIFY2(!r.p.log.join(u' ').contains(u"spd"_s), qPrintable(r.p.log.join(u", "_s)));
    }
    void untrustedGetsNoCommandAtAll()
    {
        // A plugin not trusted to write gets nothing, not even "auto"
        Rig r;
        r.p.trustLevel = FanPlugin::Trust::ReadOnly;
        r.c.applyTarget(0, autoSt());
        r.c.forgetFans();
        QVERIFY(!r.c.setBoost(5));
        QVERIFY(r.p.log.isEmpty());
        QCOMPARE(r.c.boostBlocked(), u"This fan driver isn't trusted to write fan speeds yet"_s);
    }
    void autoIsSentEvenWhenNotRunning()
    {
        // As in the QML (Nbfc.applyTarget): "back to auto" is asked for whatever the state, it can only help
        Rig r;
        r.p.isRunning = false;
        r.c.applyTarget(0, autoSt());
        QCOMPARE(r.p.pending(), QStringList{ u"auto 0"_s });
    }

    // ---------- Fixed, rounding, the 2% threshold ----------
    void fixedRounds()
    {
        Rig r;
        r.c.applyTarget(0, fixedSt(0.455));
        QCOMPARE(r.p.pending(), QStringList{ u"spd 0 46"_s });   // Math.round(45.5) = 46
    }
    void sendThreshold()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(50);
        r.c.applyTarget(0, curveSt({ { 40, 20 }, { 60, 40 }, { 80, 99 }, { 81, 100 } }));
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
        r.p.log.clear();
        r.temp(51); r.round();                                // 31: a change of 1 is not sent
        QVERIFY(r.p.log.isEmpty());
        r.temp(52); r.round();                                // 32: 2 from what was sent
        QCOMPARE(r.p.log, QStringList{ u"spd 0 32"_s });
        r.temp(80); r.round();                                // 99
        r.temp(81); r.round();                                // exactly 100: sent although only 1 more
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
    }
    void zeroIsSentExactly()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(40);
        r.c.applyTarget(0, curveSt({ { 40, 1 }, { 60, 40 } }, true, 0));
        QCOMPARE(r.p.log.last(), u"spd 0 1"_s);
        r.c.applyTarget(0, curveSt({ { 40, 0 }, { 60, 40 } }, true, 0));   // a new setting: written at once
        QCOMPARE(r.p.log.last(), u"spd 0 0"_s);
    }

    // ---------- a speed is judged only from a read started after the driver took it ----------
    void verifyRewrites()
    {
        Rig r(1);
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.finishAll();                                       // NBFC took it: sentSeq = this poll number
        r.round();
        QVERIFY(r.p.pending().isEmpty());                      // it shows 40: fine
        r.p.fanList[0].autoControl = true;                     // NBFC went back to auto (outside Solwind)
        r.round();
        QCOMPARE(r.p.pending(), QStringList{ u"spd 0 40"_s });
        r.p.finishAll();
        r.p.fanList[0].target = 37;                            // another speed than sent
        r.round();
        QCOMPARE(r.p.pending(), QStringList{ u"spd 0 40"_s });
        r.p.finishAll();
        r.p.fanList[0].target = 40.6;                          // less than 1 off: fine
        r.round();
        QVERIFY(r.p.pending().isEmpty());
    }
    void verifyNotInCriticalMode()
    {
        Rig r(1);
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.finishAll();
        r.p.fanList[0].critical = true;                         // NBFC runs it at 100% itself
        r.p.fanList[0].target = 100;
        r.round();
        QVERIFY(r.p.pending().isEmpty());
    }
    void verifyOnlyFromLaterReads()
    {
        Rig r(1);
        r.c.applyTarget(0, fixedSt(0.4));                     // on its way
        r.p.readStartedBefore();                               // a read started before NBFC took it ...
        r.p.finishAll();                                       // ... NBFC takes it (sentSeq = that read's number)
        r.p.fanList[0].autoControl = true;                     // ... and the read shows the old state
        r.p.reads = r.p.polls;
        r.c.control();
        QVERIFY2(r.p.pending().isEmpty(), "judged from a read that started before the speed was taken");
        r.round();                                             // a read started after it: now it counts
        QCOMPARE(r.p.pending(), QStringList{ u"spd 0 40"_s });
    }
    void verifyNotWhileOnTheWay()
    {
        Rig r(1);
        r.c.applyTarget(0, fixedSt(0.4));                     // not finished: +inf
        r.p.fanList[0].autoControl = true;
        r.round();
        QCOMPARE(r.p.pending(), QStringList{ u"spd 0 40"_s });  // still the one, not a second one
        QCOMPARE(r.p.log.size(), 1);
    }

    // ---------- a failed speed ----------
    void failedSpeedIsRetriedAndReported()
    {
        Rig r(1);
        QSignalSpy failed(&r.c, &FanController::commandFailed);
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.finishOne(false, u"Error: boom"_s);
        QCOMPARE(failed.count(), 1);
        QCOMPARE(failed[0][0].toString(), u"Could not set the speed of fan 1: Error: boom"_s);
        r.round();                                             // written again on the next round
        QCOMPARE(r.p.pending(), QStringList{ u"spd 0 40"_s });
        r.p.isQuiet = true;                                    // an admin action explains it: not reported
        r.p.finishOne(false, u"x"_s);
        QCOMPARE(failed.count(), 1);
    }

    // ---------- temperatures ----------
    void noTemperatureForACurve()
    {
        Rig r(1);
        r.temp(50);
        r.c.applyTarget(0, curveSt({ { 40, 20 }, { 80, 100 } }));
        r.p.finishAll();
        r.temp(NaN);
        r.round();
        r.t += 14000;
        r.round();
        QVERIFY(r.p.pending().isEmpty());                     // a moment without one: the last level stays
        r.t += 2000;
        r.round();
        QCOMPARE(r.p.pending(), QStringList{ u"spd 0 100"_s });   // longer: full speed
        // The kernel's CPU temperature takes over when the driver has none
        r.c.cpuTemp = [] { return 60.0; };
        QCOMPARE(r.c.sourceTemp(0, u"cpu"_s), 60.0);
    }
    void sourceTemperatures()
    {
        Rig r(1);
        r.p.driverTemp = 55;
        r.p.fanList[0].temp = NaN;                             // the fan's own: unknown -> the service's
        QCOMPARE(r.c.sourceTemp(0, u"cpu"_s), 55.0);
        QCOMPARE(r.c.sourceTemp(0, u"gpu"_s), 55.0);           // no GPU: the CPU
        QCOMPARE(r.c.sourceTemp(0, u"max"_s), 55.0);
        r.gpu = 70;
        QCOMPARE(r.c.sourceTemp(0, u"gpu"_s), 70.0);
        QCOMPARE(r.c.sourceTemp(0, u"max"_s), 70.0);
        r.p.fanList[0].temp = 80;
        QCOMPARE(r.c.sourceTemp(0, u"cpu"_s), 80.0);
        QCOMPARE(r.c.sourceTemp(0, u"max"_s), 80.0);
        r.p.fanList[0].temp = NaN;
        r.p.driverTemp = NaN;
        QCOMPARE(r.c.sourceTemp(0, u"max"_s), 70.0);           // only the GPU known
        QVERIFY(std::isnan(r.c.sourceTemp(0, u"cpu"_s)));
    }

    // Fans "follows": what a Curve follows right now, so a client can say "GPU can't be read, following the CPU"
    void followsWhatTheCurveUses()
    {
        Rig r(2);
        r.temp(55);
        QCOMPARE(r.c.follows(0), QString());                   // no setting of Solwind's
        r.c.applyTarget(0, fixedSt(0.5));
        QCOMPARE(r.c.follows(0), QString());                   // Fixed follows no temperature
        r.c.applyTarget(0, curveSt({ { 40, 20 }, { 80, 100 } }, true, 3, u"gpu"_s));
        QCOMPARE(r.c.follows(0), u"cpu"_s);                    // the GPU can't be read: the CPU
        r.gpu = 70;
        QCOMPARE(r.c.follows(0), u"gpu"_s);
        r.c.applyTarget(1, curveSt({ { 40, 20 }, { 80, 100 } }, true, 3, u"max"_s));
        QCOMPARE(r.c.follows(1), u"max"_s);
        r.temp(NaN);
        QCOMPARE(r.c.follows(1), u"gpu"_s);
        r.gpu = NaN;
        QCOMPARE(r.c.follows(1), u"none"_s);
        r.c.applyTarget(1, curveSt({ { 40, 20 }, { 80, 100 } }));
        QCOMPARE(r.c.follows(1), u"none"_s);
        r.temp(50);
        QCOMPARE(r.c.follows(1), u"cpu"_s);
        r.c.applyTarget(1, autoSt());
        QCOMPARE(r.c.follows(1), QString());
    }

    // ---------- fans with ids ----------
    // A plugin that gives ids may list its fans in another order: each fan's setting and the loop's state for it (the
    // speed sent, the safety hold, a curve's level) go with the fan, not with the position
    // What Solwind does with a fan, in one word (Fans "state"), and the temperature its curve looks at
    void whatItDoes()
    {
        using D = FanController::Doing;
        Rig r;
        r.temp(50);
        r.gpu = 70;
        r.round();
        QCOMPARE(r.c.doing(0), D::Auto);
        QVERIFY(std::isnan(r.c.followsTemp(0)));
        r.c.applyTarget(0, fixedSt(0.4));
        r.c.applyTarget(1, curveSt({ { 40, 20 }, { 80, 100 } }, true, 3, u"max"_s));
        r.round();
        QCOMPARE(r.c.doing(0), D::Fixed);
        QVERIFY(std::isnan(r.c.followsTemp(0)));                 // (a Fixed fan follows none)
        QCOMPARE(r.c.doing(1), D::Curve);
        QCOMPARE(r.c.followsTemp(1), 70.0);                      // the hotter of both
        r.gpu = 95;                                              // over the limit: both fans, whatever they follow
        r.round();
        QCOMPARE(r.c.doing(0), D::Safety);
        QCOMPARE(r.c.doing(1), D::Safety);
        QVERIFY(r.c.setBoost(-1));                               // max fan is what drives them while it runs
        QCOMPARE(r.c.doing(0), D::Boost);
        r.gpu = 60;
        r.c.setBoost(0);
        r.round();
        QCOMPARE(r.c.doing(0), D::Fixed);
        // Nothing to go by for 15 s: full speed, which is the safety rule's too
        r.temp(NaN);
        r.gpu = NaN;
        r.round();
        QCOMPARE(r.c.doing(1), D::Curve);
        QVERIFY(std::isnan(r.c.followsTemp(1)));
        r.t += 15000;
        r.round();
        QCOMPARE(r.c.doing(0), D::Safety);
        QCOMPARE(r.c.doing(1), D::Safety);
        r.temp(50);
        r.round();
        QCOMPARE(r.c.doing(1), D::Curve);
        // Solwind can't drive them now: they are the laptop's own
        r.p.isReadOnly = true;
        QCOMPARE(r.c.doing(0), D::Auto);
        r.p.isReadOnly = false;
        r.p.isRunning = false;
        QCOMPARE(r.c.doing(0), D::Auto);
        r.p.isRunning = true;
        QCOMPARE(r.c.doing(0), D::Fixed);
        r.p.trustLevel = FanPlugin::Trust::ReadOnly;
        QCOMPARE(r.c.doing(0), D::Auto);
    }
    void stateFollowsTheFanId()
    {
        Rig r(2);
        r.p.autoFinish = true;
        r.p.fanList[0].id = u"json:T/x:platform/x:pwm1"_s;
        r.p.fanList[1].id = u"json:T/x:platform/x:pwm2"_s;
        r.temp(50);
        r.c.applyTarget(1, fixedSt(0.6));                      // pwm2
        QCOMPARE(r.p.log.last(), u"spd 1 60"_s);
        r.c.applyTarget(0, curveSt({ { 40, 20 }, { 80, 100 } }));   // pwm1
        QCOMPARE(r.p.log.last(), u"spd 0 40"_s);
        r.p.fanList[1].temp = 95;                              // pwm2 over the limit: held
        r.round();
        QVERIFY(r.c.hot(1) && !r.c.hot(0));
        QCOMPARE(r.c.level(0), 40.0);
        // The driver lists them the other way round now
        std::swap(r.p.fanList[0], r.p.fanList[1]);
        QVERIFY(r.c.hot(0) && !r.c.hot(1));                    // the hold went with pwm2
        QCOMPARE(r.c.level(1), 40.0);                          // and the level with pwm1
        QCOMPARE(r.c.target(0)->mode, 1);
        QCOMPARE(r.c.target(1)->mode, 2);
        QCOMPARE(r.c.targetFans(), (QList<int>{ 0, 1 }));
        r.p.log.clear();
        r.round();
        // Nothing to write again: pwm2 is at 100 (held), pwm1 at its level; both were taken
        QVERIFY2(r.p.log.isEmpty(), qPrintable(r.p.log.join(u", "_s)));
        r.p.fanList[0].temp = 50;                              // pwm2 cool again: back to its 60 %, at its new place
        r.round();
        QCOMPARE(r.p.log, QStringList{ u"spd 0 60"_s });
        // Without ids, the same swap moves the settings with the position (solwindd's plugins today)
        Rig n(2);
        n.p.autoFinish = true;
        n.temp(50);
        n.c.applyTarget(1, fixedSt(0.6));
        std::swap(n.p.fanList[0], n.p.fanList[1]);
        QCOMPARE(n.c.target(1)->fixed, 0.6);
    }

    // A list whose ids can't be used (one twice, one starting with "#", some fans without): every fan is keyed by its
    // position as a whole, and nothing but "back to automatic" is written
    void unusableIdsWriteNothing_data()
    {
        QTest::addColumn<QString>("first");
        QTest::addColumn<QString>("second");
        QTest::addColumn<QString>("why");
        QTest::newRow("twice") << u"json:a"_s << u"json:a"_s << u"\"json:a\" given twice"_s;
        QTest::newRow("#") << u"#0"_s << u"json:b"_s << u"\"#0\": starts with # (positions are the core's)"_s;
        QTest::newRow("mixed") << u"json:a"_s << QString() << u"some fans have an id and some don't"_s;
    }
    void unusableIdsWriteNothing()
    {
        QFETCH(QString, first);
        QFETCH(QString, second);
        QFETCH(QString, why);
        Rig r(2);
        r.p.autoFinish = true;
        r.p.fanList[0].id = first;
        r.p.fanList[1].id = second;
        r.temp(50);
        QCOMPARE(r.c.idProblem(), why);
        QVERIFY(!r.c.canWrite() && r.c.trusted());
        r.c.applyTarget(1, fixedSt(0.6));
        r.round();
        QVERIFY2(r.p.log.isEmpty(), qPrintable(r.p.log.join(u", "_s)));
        QCOMPARE(r.c.targetFans(), QList<int>{ 1 });           // (by position)
        r.c.applyTarget(1, autoSt());                          // giving back still works
        QCOMPARE(r.p.log, QStringList{ u"auto 1"_s });
    }
    // Another config, in both orders the plugin may tell it: the signal before the new list (NBFC: the old list is still
    // there when forgetFans runs) or after it (the old ids are gone). Either way every fan goes back to automatic in one
    // command, and each is checked as it goes back.
    void anotherConfigWithIds_data()
    {
        QTest::addColumn<bool>("listFirst");
        QTest::newRow("signal, then the new list") << false;
        QTest::newRow("the new list, then the signal") << true;
    }
    void anotherConfigWithIds()
    {
        QFETCH(bool, listFirst);
        Rig r(2);
        r.p.autoFinish = true;
        r.p.fanList[0].id = u"nbfc:A:0"_s;
        r.p.fanList[1].id = u"nbfc:A:1"_s;
        r.temp(50);
        r.c.applyTarget(0, fixedSt(0.6));
        QCOMPARE(r.p.log.last(), u"spd 0 60"_s);
        auto newList = [&] { r.p.fanList[0].id = u"nbfc:B:0"_s; r.p.fanList[1].id = u"nbfc:B:1"_s; };
        r.p.log.clear();
        if (listFirst) newList();
        r.c.forgetFans();
        if (!listFirst) newList();
        QCOMPARE(r.p.log, QStringList{ u"auto all"_s });
        QVERIFY(r.c.targetFans().isEmpty());
        r.round();                                             // (the fake took it: both automatic, both confirmed)
        r.t += 5000;
        r.p.log.clear();
        r.round();
        QVERIFY2(r.p.log.isEmpty(), qPrintable(r.p.log.join(u", "_s)));
    }
    // The ids become unusable while Solwind drives a fan (one now given twice): nothing can be written to the right
    // fan, so every fan goes back to automatic at once and is checked; nothing is held at a fixed speed when hot
    void idsBreakWhileDriving()
    {
        Rig r(2);
        r.p.autoFinish = true;
        r.p.fanList[0].id = u"json:a"_s;
        r.p.fanList[1].id = u"json:b"_s;
        r.temp(50);
        r.c.applyTarget(0, fixedSt(0.3));
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
        r.p.log.clear();
        r.p.fanList[1].id = u"json:a"_s;
        r.p.fanList[0].temp = 99;
        r.round();
        QCOMPARE(r.p.log, QStringList{ u"auto all"_s });
        QVERIFY(r.p.fanList[0].autoControl && r.p.fanList[1].autoControl);
        // Manual again at 99 C (a driver that doesn't finish commands): 100 % to it (the command goes by position: safe
        // for whichever fan is there), no hand-back asked while it is hot, and no other speed
        r.p.autoFinish = false;
        r.p.fanList[0].autoControl = false;
        r.p.log.clear();
        for (int n = 0; n < 4; ++n) { r.t += 5000; r.round(); }
        QVERIFY2(r.p.log.contains(u"spd 0 100"_s), qPrintable(r.p.log.join(u", "_s)));
        QVERIFY2(!r.p.log.contains(u"auto 0"_s) && !r.p.log.contains(u"spd 0 30"_s) && !r.p.log.contains(u"spd 1 100"_s),
                 qPrintable(r.p.log.join(u", "_s)));
        // Usable again: the setting kept by id applies again
        r.p.finishAll(true);
        r.p.autoFinish = true;
        r.p.fanList[1].id = u"json:b"_s;
        r.p.fanList[0].temp = 50;
        r.p.log.clear();
        r.round();
        QCOMPARE(r.p.log, QStringList{ u"spd 0 30"_s });
    }

    // The ids break while a fan runs at 30 % and it is 99 C; the driver ignores the hand-back, and a newer auto for a
    // fan would replace its waiting speed (FanPlugin allows that). The fan must end up at 100 %: the hand-back isn't
    // asked again while it is hot. Once it cooled, it is asked back to automatic again.
    void hotFanHeldWhenTheHandBackDoesntTake()
    {
        Rig r(2);
        r.p.listOnRead = true;
        r.p.autoReplacesSpeed = true;
        r.p.fanList[0].id = u"json:a"_s;
        r.p.fanList[1].id = u"json:b"_s;
        r.temp(50);
        r.c.applyTarget(0, fixedSt(0.3));
        r.p.finishAll();
        r.round();
        QVERIFY(!r.p.fanList[0].autoControl && r.p.fanList[0].target == 30);
        r.p.ignoreAuto = true;
        r.p.fanList[1].id = u"json:a"_s;
        r.p.fanList[0].temp = 99;
        r.p.log.clear();
        for (int n = 0; n < 8; ++n) { r.t += 2000; r.round(); r.p.finishAll(); }   // (the driver runs each round's commands)
        r.p.read();
        QVERIFY2(!r.p.fanList[0].autoControl && r.p.fanList[0].target == 100, qPrintable(r.p.log.join(u", "_s)));
        const qsizetype first = r.p.log.indexOf(u"spd 0 100"_s);
        QVERIFY(first >= 0);
        QVERIFY2(!r.p.log.mid(first).contains(u"auto 0"_s), qPrintable(r.p.log.join(u", "_s)));
        QVERIFY(!r.p.log.contains(u"spd 0 30"_s) && !r.p.log.contains(u"spd 1 100"_s));
        // Cooled down (3 C below the limit): back to automatic, and it takes
        r.p.ignoreAuto = false;
        r.temp(85);
        r.p.log.clear();
        for (int n = 0; n < 4; ++n) { r.t += 2000; r.round(); r.p.finishAll(); }
        r.p.read();
        QVERIFY2(r.p.log.contains(u"auto 0"_s), qPrintable(r.p.log.join(u", "_s)));
        QVERIFY(r.p.fanList[0].autoControl);
    }
    // The hand-back was given up on (asked 5 times) while it was cool; it got hot, was held at 100 %, cooled again: it
    // is asked back to automatic again (nothing else would ask any more)
    void heldFanHandedBackAfterTheHandBackWasGivenUp()
    {
        Rig r(2);
        r.p.autoFinish = true;
        r.p.fanList[0].id = u"json:a"_s;
        r.p.fanList[1].id = u"json:b"_s;
        r.temp(50);
        r.c.applyTarget(0, fixedSt(0.3));
        r.round();
        QSignalSpy failed(&r.c, &FanController::releaseFailed);
        r.p.ignoreAuto = true;
        r.p.fanList[1].id = u"json:a"_s;
        for (int n = 0; n < 10 && failed.isEmpty(); ++n) { r.t += 5000; r.round(); }
        QCOMPARE(failed.size(), 1);
        r.p.fanList[0].temp = 99;
        r.t += 5000;
        r.round();
        r.round();
        QVERIFY(!r.p.fanList[0].autoControl && r.p.fanList[0].target == 100);
        r.p.ignoreAuto = false;
        r.temp(85);
        r.p.log.clear();
        r.t += 5000;
        r.round();
        r.round();
        QVERIFY2(r.p.log.contains(u"auto 0"_s), qPrintable(r.p.log.join(u", "_s)));
        QVERIFY(r.p.fanList[0].autoControl);
    }
    // The same while the driver answers no command at all (they are dropped): the 100 % is sent again every few reads,
    // and no hand-back takes its place
    void hotFanFullSentAgainWithoutAnswers()
    {
        Rig r(2);
        r.p.listOnRead = true;
        r.p.fanList[0].id = u"json:a"_s;
        r.p.fanList[1].id = u"json:b"_s;
        r.temp(50);
        r.c.applyTarget(0, fixedSt(0.3));
        r.p.finishAll();
        r.round();
        r.p.fanList[1].id = u"json:a"_s;
        r.p.fanList[0].temp = 99;
        r.p.log.clear();
        for (int n = 0; n < 8; ++n) {
            r.t += 2000;
            r.round();
            r.p.commands.clear();
            r.p.fanList[0].autoControl = false;
            r.p.fanList[0].target = 30;
        }
        QVERIFY2(r.p.log.count(u"spd 0 100"_s) >= 2, qPrintable(r.p.log.join(u", "_s)));
        const qsizetype first = r.p.log.indexOf(u"spd 0 100"_s);
        QVERIFY2(!r.p.log.mid(first).contains(u"auto 0"_s), qPrintable(r.p.log.join(u", "_s)));
    }

    // WriteBlocked (Fans.WriteBlocked): the code a client acts on, in the order the refusals are checked
    void writeBlockedCodes()
    {
        Rig r(2);
        auto code = [&](const QString &id = u"fake"_s) { return writeBlocked(r.p, r.c, r.i18n, id); };
        QCOMPARE(code().code, QString());                                       // it can write
        QCOMPARE(code(QString()).code, u"no-plugin"_s);
        QCOMPARE(code(QString()).command, u"solwind plugins"_s);      // (what there is for this laptop, before a draft of one's own)
        r.p.isRunning = false;
        QCOMPARE(code().code, u"service-stopped"_s);
        QCOMPARE(code().action, u"StartService"_s);
        r.p.hasService = false;
        QCOMPARE(code().code, u"driver-missing"_s);
        r.p.hasService = true;
        r.p.isRunning = true;
        r.p.isReadOnly = true;
        QCOMPARE(code().code, u"service-read-only"_s);
        QCOMPARE(code().action, u"SetReadOnly"_s);
        r.p.hasService = false;
        QCOMPARE(code().code, u"read-only"_s);
        r.p.hasService = true;
        r.p.isReadOnly = false;
        r.p.fanList[0].id = u"json:a"_s;                                        // (one fan has an id, the other doesn't)
        QCOMPARE(code().code, u"fan-ids"_s);
        r.p.fanList[0].id.clear();
        r.p.trustLevel = FanPlugin::Trust::Untested;
        QCOMPARE(code().code, u"untested"_s);
        QCOMPARE(code().command, u"solwind plugin test fake"_s);
        r.p.isReadOnly = true;                                                  // (a test wouldn't make it write)
        QCOMPARE(code().code, u"untested"_s);
        QCOMPARE(code().command, QString());
        QVERIFY2(code().reason.contains(r.p.blockedReason(false)), qPrintable(code().reason));
        r.p.isReadOnly = false;
        r.p.trustLevel = FanPlugin::Trust::ReadOnly;
        QCOMPARE(code().code, u"read-only-plugin"_s);
        r.p.trustLevel = FanPlugin::Trust::WriteTested;
        r.c.quit([](const FanController::QuitResult &) {});
        QCOMPARE(code().code, u"quitting"_s);
    }

    // Fans handed back on purpose (a fan that doesn't turn, the firmware taking them) end max fan: else every round
    // would write 100 % to them again
    void handedBackEndsBoost()
    {
        Rig r(2);
        r.p.autoFinish = true;
        r.temp(50);
        r.c.applyTarget(0, fixedSt(0.3));
        QVERIFY(r.c.setBoost(-1));
        r.round();
        QVERIFY(r.p.log.contains(u"spd 0 100"_s) && r.p.log.contains(u"spd 1 100"_s));
        emit r.p.handedBack(-1, u"why"_s);
        QTest::qWait(10);                                      // (after the read that said so)
        QVERIFY(!r.c.boosting());
        r.p.log.clear();
        r.round();
        QVERIFY2(!r.p.log.contains(u"spd 0 100"_s) && !r.p.log.contains(u"spd 1 100"_s), qPrintable(r.p.log.join(u", "_s)));
        // without max fan nothing changes
        emit r.p.handedBack(0, u"why"_s);
        QTest::qWait(10);
        QVERIFY(!r.c.boosting());
    }

    // As a real plugin: the list shows a command only after the next read. The round the ids break sends "auto all"
    // and no 100 % yet (the fan still looks manual only because the list wasn't read); 100 % only once a read started
    // after the hand-back still shows it manual; a failed 100 % is tried again
    void fullSpeedOnlyAfterTheHandBackIsSeen()
    {
        Rig r(2);
        r.p.autoFinish = true;
        r.p.listOnRead = true;
        r.p.fanList[0].id = u"json:a"_s;
        r.p.fanList[1].id = u"json:b"_s;
        r.temp(50);
        r.c.applyTarget(0, fixedSt(0.3));
        r.round();                                             // (the list shows 30 %)
        r.p.log.clear();
        r.p.fanList[1].id = u"json:a"_s;
        r.p.fanList[0].temp = 99;
        r.round();
        QCOMPARE(r.p.log, QStringList{ u"auto all"_s });
        r.round();                                             // the hand-back took: automatic, nothing more
        QCOMPARE(r.p.log, QStringList{ u"auto all"_s });
        // A driver that doesn't take it: still manual after a read
        Rig s(2);
        s.p.autoFinish = true;
        s.p.listOnRead = true;
        s.p.fanList[0].id = u"json:a"_s;
        s.p.fanList[1].id = u"json:b"_s;
        s.temp(50);
        s.c.applyTarget(0, fixedSt(0.3));
        s.round();
        s.p.log.clear();
        s.p.fanList[1].id = u"json:a"_s;
        s.p.fanList[0].temp = 99;
        s.round();
        s.p.autoFinish = false;                                // (the auto never finishes)
        s.p.read();                                            // (shows the hand-back)
        s.p.fanList[0].autoControl = false;                    // the driver took it but the fan is manual again
        s.c.control();
        QVERIFY2(s.p.log.contains(u"spd 0 100"_s), qPrintable(s.p.log.join(u", "_s)));
        // it fails: tried again next round
        s.p.finishAll(false);
        s.p.log.clear();
        s.p.read();
        s.c.control();
        QVERIFY2(s.p.log.contains(u"spd 0 100"_s), qPrintable(s.p.log.join(u", "_s)));
    }

    // A fan Solwind drives goes from the plugin's list (a list that is still usable): for two reads nothing happens
    // (a read in between), at the third every fan goes back to automatic, once; back in the list, its setting applies
    void goneFanHandsBack()
    {
        Rig r(2);
        r.p.autoFinish = true;
        r.p.fanList[0].id = u"json:a"_s;
        r.p.fanList[1].id = u"json:b"_s;
        r.temp(50);
        r.c.applyTarget(1, fixedSt(0.6));
        QCOMPARE(r.p.log.last(), u"spd 1 60"_s);
        const FanPlugin::Fan b = r.p.fanList.takeAt(1);
        r.p.log.clear();
        r.round();
        r.round();
        QVERIFY2(r.p.log.isEmpty(), qPrintable(r.p.log.join(u", "_s)));
        r.round();
        QCOMPARE(r.p.log, QStringList{ u"auto all"_s });
        r.p.log.clear();
        for (int n = 0; n < 5; ++n) { r.t += 5000; r.round(); }
        QVERIFY2(!r.p.log.contains(u"auto all"_s), qPrintable(r.p.log.join(u", "_s)));   // once
        r.p.fanList.append(b);
        r.p.fanList[1].autoControl = true;
        r.p.log.clear();
        r.round();
        QCOMPARE(r.p.log, QStringList{ u"spd 1 60"_s });
    }

    // ---------- the safety limit ----------
    void safetyLimit()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(89);
        r.c.applyTarget(0, fixedSt(0.3));
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
        r.temp(90); r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        QVERIFY(r.c.hot(0));
        r.temp(87.5); r.round();                               // not 3 °C below yet: held
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        r.temp(NaN); r.round();                                // unreadable: held
        QVERIFY(r.c.hot(0));
        r.temp(86.9); r.round();                               // below 87: back to its setting
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
        QVERIFY(!r.c.hot(0));
    }
    // No readable temperature at all: never held, the fixed speed is written; once held, held
    void safetyWithNoTemperature()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(NaN);
        r.p.driverTemp = NaN;
        r.c.applyTarget(0, fixedSt(0.3));
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
        QVERIFY(!r.c.hot(0));
        r.round();
        QVERIFY(!r.c.hot(0));
        r.gpu = 91; r.round();                                 // only the GPU readable: it counts
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        r.gpu = NaN; r.round();
        QVERIFY(r.c.hot(0));
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
    }
    // A Fixed fan with no temperature at all for 15 s: nothing would notice it overheat, so full speed; its setting
    // again once one is read
    void fixedWithNoTemperatureForLong()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(NaN);
        r.p.driverTemp = NaN;
        r.c.applyTarget(0, fixedSt(0.3));
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
        r.t += 14000; r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);              // a moment: its setting
        r.t += 2000; r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        r.temp(50); r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
        r.temp(NaN); r.t += 1000; r.round();                  // the 15 s start again
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
    }
    // A temperature no running CPU has is no temperature: one such read moves nothing (not a curve down to its lowest
    // speed at 0 °C, not the safety limit at 200), 15 s of it is full speed
    void implausibleTemperature_data()
    {
        QTest::addColumn<double>("celsius");
        QTest::newRow("0") << 0.0;
        QTest::newRow("below 0") << -273.2;
        QTest::newRow("just above 125") << 125.1;
        QTest::newRow("far above") << 65535.0;
    }
    void implausibleTemperature()
    {
        QFETCH(double, celsius);
        for (const FanSt &st : { fixedSt(0.5), curveSt({ { 40, 20 }, { 80, 100 } }) }) {
            Rig r(1);
            r.p.autoFinish = true;
            r.temp(70);
            r.c.applyTarget(0, st);
            r.round();
            const QStringList before = r.p.log;
            r.temp(celsius);
            r.t += 2000; r.round();
            QCOMPARE(r.p.log, before);
            QVERIFY(!r.c.hot(0));
            r.temp(70);
            r.t += 2000; r.round();
            QCOMPARE(r.p.log, before);
            r.temp(celsius);
            r.t += 2000; r.round();
            r.t += 14000; r.round();
            QCOMPARE(r.p.log, before);
            r.t += 1000; r.round();
            QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        }
    }
    // The kernel's own CPU temperature stands in for a plugin's impossible one, and is held to the same rule
    void implausibleTemperatureElsewhere()
    {
        Rig r(1);
        r.p.autoFinish = true;
        double kernel = 60;
        r.c.cpuTemp = [&] { return kernel; };
        r.temp(0);
        QCOMPARE(r.c.cpuNow(), 60.0);
        r.c.applyTarget(0, curveSt({ { 40, 20 }, { 80, 100 } }));
        QCOMPARE(r.p.log.last(), u"spd 0 60"_s);
        kernel = 0;
        QVERIFY(std::isnan(r.c.cpuNow()));
        QCOMPARE(r.c.follows(0), u"none"_s);
        r.temp(125);                                           // the hottest that counts
        r.round();
        QVERIFY(r.c.hot(0));
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
    }
    // The CPU's temperature gone while the GPU's is read (cool): that says nothing about the CPU. A fan held at 100 % by
    // the safety limit stays there, any other one keeps its speed for 15 s and then runs at full speed, whatever its
    // setting follows
    void cpuTemperatureGoneWhileTheGpuIsRead_data()
    {
        QTest::addColumn<int>("which");
        QTest::newRow("fixed") << 0;
        QTest::newRow("curve on the CPU") << 1;
        QTest::newRow("curve on the GPU") << 2;
        QTest::newRow("curve on both") << 3;
    }
    void cpuTemperatureGoneWhileTheGpuIsRead()
    {
        QFETCH(int, which);
        using D = FanController::Doing;
        const QList<CurvePoint> pts{ { 40, 20 }, { 80, 100 } };
        const FanSt st = which == 0 ? fixedSt(0.3) : curveSt(pts, true, 3, which == 1 ? u"cpu"_s : which == 2 ? u"gpu"_s : u"max"_s);
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(70);
        r.gpu = 45;
        r.c.applyTarget(0, st);
        r.round();
        const QStringList before = r.p.log;
        const D own = which == 0 ? D::Fixed : D::Curve;
        r.temp(NaN);                                           // one read without it, and back: nothing moves
        r.t += 2000; r.round();
        QCOMPARE(r.p.log, before);
        r.temp(70);
        r.t += 2000; r.round();
        QCOMPARE(r.p.log, before);
        r.temp(NaN);
        r.t += 2000; r.round();
        r.t += 14999; r.round();
        QCOMPARE(r.p.log, before);
        QCOMPARE(r.c.doing(0), own);
        r.t += 1; r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        QCOMPARE(r.c.doing(0), D::Safety);
        r.t += 60000; r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        r.temp(70);
        r.t += 2000; r.round();
        QCOMPARE(r.c.doing(0), own);
        QVERIFY(r.p.log.last() != u"spd 0 100"_s);
        // Held by the safety limit, then the CPU's temperature goes: held until it is read again and is cool
        r.temp(95);
        r.t += 2000; r.round();
        QVERIFY(r.c.hot(0));
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        r.temp(NaN);
        for (int n = 0; n < 12; ++n) {
            r.t += 2000; r.round();
            QVERIFY(r.c.hot(0));
            QCOMPARE(r.c.doing(0), D::Safety);
            QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        }
        r.temp(70);
        r.t += 2000; r.round();
        QVERIFY(!r.c.hot(0));
        QVERIFY(r.p.log.last() != u"spd 0 100"_s);
    }
    // ... and the GPU's heat still speeds up a fan that follows both, and still sets off the safety limit
    void gpuStillCountsWithoutTheCpu()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(50);
        r.gpu = 45;
        r.c.applyTarget(0, curveSt({ { 40, 20 }, { 80, 100 } }, true, 3, u"max"_s));
        QCOMPARE(r.p.log.last(), u"spd 0 40"_s);
        r.temp(NaN);
        r.gpu = 70;
        r.t += 2000; r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 80"_s);
        r.gpu = 91;
        r.t += 2000; r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
        QVERIFY(r.c.hot(0));
    }
    // The same while the fan ids can't be used: a fan the hand-back didn't take is held at 100 % after 15 s without the
    // CPU's temperature, and a held one isn't let go by a cool GPU
    void cpuTemperatureGoneWithoutUsableIds()
    {
        Rig r(2);
        r.p.autoFinish = true;
        r.gpu = 45;
        r.p.fanList[0].id = u"json:a"_s;
        r.p.fanList[1].id = u"json:b"_s;
        r.temp(50);
        r.c.applyTarget(0, fixedSt(0.3));
        r.round();
        r.p.ignoreAuto = true;
        r.p.fanList[1].id = u"json:a"_s;
        r.temp(NaN);
        for (int n = 0; n < 10; ++n) { r.t += 2000; r.round(); }
        QCOMPARE(r.p.fanList[0].target, 100.0);
        QCOMPARE(r.c.doing(0), FanController::Doing::Safety);
        for (int n = 0; n < 5; ++n) { r.t += 2000; r.round(); }
        QCOMPARE(r.p.fanList[0].target, 100.0);
        QCOMPARE(r.c.doing(0), FanController::Doing::Safety);
    }
    void safetyWatchesTheGpuEvenForCpuCurves()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(50);
        r.c.applyTarget(0, curveSt({ { 40, 20 }, { 60, 40 } }));   // follows the CPU
        r.gpu = 91;
        r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
    }
    void safetyLimitChange()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(75);
        r.c.setSafety(80);
        r.c.applyTarget(0, fixedSt(0.3));
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
        r.c.setSafety(70);
        r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
    }

    // ---------- curves ----------
    void curveAt()
    {
        const FanSt s = curveSt({ { 40, 20 }, { 60, 60 }, { 80, 100 } });
        QCOMPARE(FanController::curveAt(s, 30), 20.0);         // below the first point: its speed
        QCOMPARE(FanController::curveAt(s, 40), 20.0);
        QCOMPARE(FanController::curveAt(s, 50), 40.0);         // smooth: in between
        QCOMPARE(FanController::curveAt(s, 70), 80.0);
        QCOMPARE(FanController::curveAt(s, 95), 100.0);        // above the last: its speed
        FanSt stepped = s;
        stepped.smooth = false;
        QCOMPARE(FanController::curveAt(stepped, 59.9), 20.0);  // stepped: the lower point's speed
        QCOMPARE(FanController::curveAt(stepped, 60), 60.0);
        QVERIFY(std::isnan(FanController::curveAt(FanSt{}, 50)));   // no points
    }
    void curveLevelSlowsDownGently()
    {
        Rig r(1);
        const FanSt s = curveSt({ { 40, 20 }, { 60, 60 } }, true, 3);
        QCOMPARE(r.c.curveLevel(0, s, 55), 50.0);              // no level yet: the curve
        r.c.setLevel(0, 50);
        QCOMPARE(r.c.curveLevel(0, s, 58), 56.0);              // up: at once
        QCOMPARE(r.c.curveLevel(0, s, 54), 50.0);              // 54 + 3 = 57 is still above 50: held
        QCOMPARE(r.c.curveLevel(0, s, 50), 46.0);              // 50 + 3 -> 46, within 5 of 50
        QCOMPARE(r.c.curveLevel(0, s, 40), 45.0);              // 43 -> 26, but at most 5 down per round
    }
    void curveRunsTheRampOverRounds()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(60);
        r.c.applyTarget(0, curveSt({ { 40, 20 }, { 60, 60 } }, true, 3));
        QCOMPARE(r.p.log.last(), u"spd 0 60"_s);
        r.temp(40);
        QStringList sent;
        for (int i = 0; i < 10; ++i) { r.p.log.clear(); r.round(); sent << r.p.log; }
        QCOMPARE(sent, (QStringList{ u"spd 0 55"_s, u"spd 0 50"_s, u"spd 0 45"_s, u"spd 0 40"_s, u"spd 0 35"_s,
                                     u"spd 0 30"_s, u"spd 0 26"_s }));   // 5 per round, down to curveAt(43) = 26
    }
    void curveWithUnknownTemperatureIsSkipped()
    {
        Rig r(1);
        r.temp(NaN);
        r.c.applyTarget(0, curveSt({ { 40, 20 }, { 60, 60 } }));
        QVERIFY(r.p.log.isEmpty());
    }

    // ---------- handing a fan back ----------
    void releaseConfirmedByALaterRead()
    {
        Rig r(1);
        r.p.fanList[0].autoControl = false;
        QSignalSpy failed(&r.c, &FanController::releaseFailed);
        r.c.applyTarget(0, autoSt());
        r.p.finishAll();                                        // the fake sets auto
        r.round();                                              // seen in a later read: done
        r.t += 60000;
        for (int i = 0; i < 3; ++i) r.round();
        QCOMPARE(r.p.log, QStringList{ u"auto 0"_s });
        QCOMPARE(failed.count(), 0);
    }
    void releaseRetriedThenReported()
    {
        Rig r(1);
        r.p.fanList[0].autoControl = false;
        QSignalSpy failed(&r.c, &FanController::releaseFailed);
        r.c.applyTarget(0, autoSt());
        auto ignore = [&] { r.p.commands.clear(); r.p.fanList[0].autoControl = false; };   // the fan ignores "auto"
        ignore();
        r.round();
        QCOMPARE(r.p.log.size(), 1);                            // less than 4 s: wait
        for (int k = 1; k <= 5; ++k) {
            r.t += 4000;
            r.round();
            QCOMPARE(r.p.log.size(), 1 + k);                    // asked again every 4 s
            ignore();
        }
        r.t += 4000;
        r.p.isQuiet = true;                                     // an admin action: wait
        r.round();
        QCOMPARE(failed.count(), 0);
        r.p.isQuiet = false;
        r.round();
        QCOMPARE(failed.count(), 1);
        QCOMPARE(failed[0][0].toString(), u"Fan 1 could not be handed back to automatic control (NBFC)"_s);
        r.t += 60000;
        r.round();
        QCOMPARE(r.p.log.size(), 6);                            // given up: nothing more
    }
    void releaseClockJumpBack()
    {
        Rig r(1);
        r.p.fanList[0].autoControl = false;
        r.c.applyTarget(0, autoSt());
        r.p.commands.clear();
        r.t -= 100000;                                          // the clock went back: counts as time up
        r.round();
        QCOMPARE(r.p.log.size(), 2);
    }

    // ---------- max fan ----------
    void boostOnOff()
    {
        Rig r;
        r.p.autoFinish = true;
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.log.clear();
        QVERIFY(r.c.setBoost(15));
        QCOMPARE(r.c.boostUntil(), r.t + 15 * 60000);
        QCOMPARE(r.p.log, (QStringList{ u"spd 0 100"_s, u"spd 1 100"_s }));
        r.p.log.clear();
        r.c.applyTarget(0, fixedSt(0.6));                      // while max fan runs: kept for later, not sent
        QVERIFY(r.p.log.isEmpty());
        r.round();                                              // the new setting forgot what was sent: 100 again,
        QCOMPARE(r.p.log, QStringList{ u"spd 0 100"_s });       // as in Nbfc.qml (applyTarget clears lastSent)
        r.p.log.clear();
        QVERIFY(r.c.setBoost(0));                               // off: fan 0 its setting, fan 1 back to auto
        QCOMPARE(r.p.log, (QStringList{ u"auto 1"_s, u"spd 0 60"_s }));
        QVERIFY(!r.c.boosting());
    }
    void boostBlocked()
    {
        Rig r;
        r.p.isRunning = false;
        QVERIFY(!r.c.setBoost(5));
        QCOMPARE(r.c.boostBlocked(), u"The NBFC service is not running"_s);
        r.p.isRunning = true;
        r.p.isReadOnly = true;
        QVERIFY(!r.c.setBoost(-1));
        r.p.isReadOnly = false;
        r.p.isHolding = true;
        QCOMPARE(r.c.boostBlocked(), u"Waiting for the NBFC service action to finish"_s);
        QVERIFY(r.c.setBoost(0));                               // turning it off always works
        r.p.isHolding = false;
        QVERIFY(r.c.setBoost(-1));
        QCOMPARE(r.c.boostUntil(), -1);
        r.p.isRunning = false;                                  // on stays on through a stop
        r.round();
        QVERIFY(r.c.boosting());
    }
    void boostEnds()
    {
        Rig r;
        r.p.autoFinish = true;
        QSignalSpy ended(&r.c, &FanController::boostEnded);
        QVERIFY(r.c.setBoost(1));
        r.t += 59000;
        r.round();
        QVERIFY(r.c.boosting());
        r.t += 1000;
        r.round();
        QVERIFY(!r.c.boosting());
        QCOMPARE(ended.count(), 1);
        QVERIFY(r.p.log.contains(u"auto 0"_s) && r.p.log.contains(u"auto 1"_s));
    }

    // Max fan's end in real time: a sleep counts, the wall clock being set doesn't; clients see the end as a time of day,
    // which moves with a clock that was set
    void boostEndSleepAndClockChange()
    {
        Rig r;
        r.p.autoFinish = true;
        qint64 awake = 5000, withSleep = 9000, wall = 1'800'000'000'000;
        r.c.awake = [&] { return awake; };
        r.c.withSleep = [&] { return withSleep; };
        r.c.now = [&] { return wall; };
        const auto pass = [&](qint64 ms) { awake += ms; withSleep += ms; wall += ms; };
        QVERIFY(r.c.setBoost(15));
        const qint64 end = wall + 15 * 60000;
        QCOMPARE(r.c.boostUntil(), end);
        pass(60000);
        QSignalSpy changed(&r.c, &FanController::changed);
        r.round();
        QCOMPARE(r.c.boostUntil(), end);
        QCOMPARE(changed.count(), 0);                          // (clients aren't told the same end again)
        wall += 86400000;                                      // set a day ahead: max fan goes on
        r.round();
        QVERIFY(r.c.boosting());
        QCOMPARE(r.c.boostUntil(), end + 86400000);
        QCOMPARE(changed.count(), 1);
        wall -= 2 * 86400000LL;                                // and back
        r.round();
        QCOMPARE(r.c.boostUntil(), end - 86400000);
        withSleep += 13 * 60000;                               // asleep for 13 minutes
        wall += 13 * 60000;
        r.round();
        QVERIFY(r.c.boosting());
        pass(60000);
        r.round();
        QVERIFY(!r.c.boosting());
    }
    // A sleep doesn't use up the 15 s without a temperature: right after waking up a sensor may not answer yet
    void noTemperatureAcrossASleep()
    {
        Rig r(1);
        r.p.autoFinish = true;
        r.temp(NaN);
        r.c.applyTarget(0, fixedSt(0.3));
        qint64 slept = 0;
        r.c.withSleep = r.c.now = [&] { return r.t + slept; };
        slept = 3600000;
        r.t += 5000; r.round();
        QCOMPARE(r.p.log.last(), u"spd 0 30"_s);
        r.t += 10000; r.round();                               // awake for 15 s
        QCOMPARE(r.p.log.last(), u"spd 0 100"_s);
    }
    // Without a test's clock: the loop's rules by CLOCK_MONOTONIC, never by the wall clock
    void loopClockIsNotTheWallClock()
    {
        FakePlugin p(1);
        I18n i18n;
        FanController c(p, i18n);
        p.autoFinish = true;
        p.driverTemp = p.fanList[0].temp = NaN;
        timespec ts{};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        const qint64 up = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        const qint64 got = c.awake();
        QVERIFY2(got >= up && got - up < 5000, qPrintable(QString::number(got - up)));
    }

    // ---------- another config ----------
    void forgetFans()
    {
        Rig r(3);
        r.p.autoFinish = true;
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.fanList[2].autoControl = false;
        r.p.autoFinish = false;
        r.c.applyTarget(2, autoSt());                            // releasing, not confirmed
        r.p.commands.clear();
        r.p.log.clear();
        r.c.forgetFans();
        // (since 806649d's review: every fan in one command, whatever the list shows at this moment)
        QCOMPARE(r.p.log, QStringList{ u"auto all"_s });
        QVERIFY(r.c.targetFans().isEmpty());
        QVERIFY(!r.c.controlling());
    }
    void forgetFansNotWhileBoostingOrStopped()
    {
        Rig r;
        r.p.autoFinish = true;
        r.c.applyTarget(0, fixedSt(0.4));
        QVERIFY(r.c.setBoost(5));
        r.p.log.clear();
        r.c.forgetFans();
        QVERIFY(r.p.log.isEmpty());                             // max fan holds 100 anyway
        Rig s;
        s.p.autoFinish = true;
        s.c.applyTarget(0, fixedSt(0.4));
        s.p.isRunning = false;
        s.p.log.clear();
        s.c.forgetFans();
        QVERIFY(s.p.log.isEmpty());
    }

    // ---------- quitting ----------
    void quitHandsBack()
    {
        Rig r;
        r.p.autoFinish = true;
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.autoFinish = false;
        int done = 0;
        bool fixed = true;
        bool failed = true;
        r.c.quit([&](const FanController::QuitResult &q) { ++done; fixed = q.fixedSpeedsSaved; failed = q.handBackFailed; });
        QCOMPARE(r.p.pending(), QStringList{ u"release"_s });
        QCOMPARE(done, 0);                                      // only once NBFC has it
        r.p.finishAll();
        QCOMPARE(done, 1);
        QVERIFY(!fixed);
        QVERIFY(!failed);
        r.p.log.clear();
        r.round();
        QVERIFY(r.p.log.isEmpty());                             // nothing written after quitting
    }
    void quitWithNbfcStopped()
    {
        Rig r;
        r.p.autoFinish = true;
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.isRunning = false;
        r.p.fixedSaved = true;
        bool fixed = false;
        r.c.quit([&](const FanController::QuitResult &q) { fixed = q.fixedSpeedsSaved; });
        QVERIFY(fixed);
    }
    // A hand-back the driver didn't take is reported
    void quitHandBackFailed()
    {
        Rig r;
        r.p.autoFinish = true;
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.autoFinish = false;
        FanController::QuitResult got;
        int done = 0;
        r.c.quit([&](const FanController::QuitResult &q) { got = q; ++done; });
        r.p.finishOne(false, u"Error: not running"_s);
        QCOMPARE(done, 1);
        QVERIFY(got.handBackFailed);
        QCOMPARE(got.error, u"Error: not running"_s);
        QVERIFY(!got.fixedSpeedsSaved);
    }
    // A fan still being handed back counts as owned
    void quitWithAFanStillBeingHandedBack()
    {
        Rig r;
        r.p.autoFinish = true;
        r.c.applyTarget(0, fixedSt(0.4));
        r.p.autoFinish = false;
        r.c.applyTarget(0, autoSt());                           // asked back, not confirmed yet
        QVERIFY(!r.c.owned());
        r.p.finishAll(false);                                   // ... and NBFC didn't take it
        r.p.log.clear();
        r.c.quit([](const FanController::QuitResult &) {});
        QCOMPARE(r.p.log, QStringList{ u"release"_s });
    }
    void quitOwningNothing()
    {
        Rig r;
        bool called = false;
        r.c.quit([&](const FanController::QuitResult &) { called = true; });
        QVERIFY(r.p.log.isEmpty());
        QTRY_VERIFY(called);                                    // (from the event loop)
    }
    void quitWhileBoosting()
    {
        Rig r;
        r.p.autoFinish = true;
        QVERIFY(r.c.setBoost(-1));
        r.p.log.clear();
        r.c.quit([](const FanController::QuitResult &) {});
        QCOMPARE(r.p.log, QStringList{ u"release"_s });
        QVERIFY(!r.c.boosting());
    }
};

QTEST_GUILESS_MAIN(TstControl)
#include "tst_control.moc"
