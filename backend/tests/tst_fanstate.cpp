// FanState: restoring the saved settings, changes, and profiles, with the real Settings in a temporary folder, the
// real FanController and an in-process fake plugin. Notifications go to a bus that doesn't exist (the `sent` signal is
// checked), never to the desktop.
#include "FakePlugin.h"
#include "core/FanController.h"
#include "core/FanState.h"
#include "core/I18n.h"
#include "core/Notifier.h"
#include "core/Settings.h"

#include <QDBusConnection>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;

namespace {
QDBusConnection noBus() { return QDBusConnection::connectToBus(u"unix:path=/nonexistent/solwind-test"_s, u"none"_s); }

struct Rig {
    QTemporaryDir dir;
    FakePlugin p;
    I18n i18n;
    Settings settings{ dir.path() };
    Notifier notifier{ noBus() };
    FanController c{ p, i18n };
    FanState s{ p, c, settings, i18n, notifier };
    explicit Rig(const QByteArray &json = QByteArray(), int fans = 2) : p(fans)
    {
        p.autoFinish = true;
        i18n.savedLanguage = [this] { return settings.uiLang(); };
        notifier.enabled = [this] { return settings.notifyOn(u"enabled"_s); };
        if (!json.isEmpty()) {
            QFile f(settings.path());
            if (f.open(QIODevice::WriteOnly)) f.write(json);
            f.close();
            settings.load();
        }
    }
};
FanSt fixedSt(double f)
{
    FanSt s = FanState::autoSt();
    s.mode = 1;
    s.fixed = f;
    return s;
}
} // namespace

class TstFanState : public QObject
{
    Q_OBJECT
private slots:
    // solwind status: whose service (NBFC by name, else the fan driver), the CPU from Solwind's own reading when the
    // driver gives none, max fan on every fan's line
    void statusText()
    {
        Rig r;
        r.p.driverTemp = std::numeric_limits<double>::quiet_NaN();     // (NBFC stopped: no temperature of its own)
        QString t = r.s.statusText(std::numeric_limits<double>::quiet_NaN(), 61.0);
        QVERIFY2(t.startsWith(u"NBFC service: running"_s) && t.contains(u"CPU: 61.0°C"_s), qPrintable(t));
        r.p.driverTemp = 55;
        t = r.s.statusText(std::numeric_limits<double>::quiet_NaN(), 61.0);
        QVERIFY2(t.contains(u"CPU: 55.0°C"_s), qPrintable(t));          // (the driver's, when it has one)
        r.p.hasService = false;
        r.p.isRunning = false;
        t = r.s.statusText(std::numeric_limits<double>::quiet_NaN());
        QVERIFY2(t.startsWith(u"Fan driver: not found"_s), qPrintable(t));
        r.p.isRunning = true;
        QVERIFY(r.c.setBoost(-1));
        t = r.s.statusText(std::numeric_limits<double>::quiet_NaN());
        QVERIFY2(t.contains(u"Fan 1 (Fan 1): Max fan"_s) && t.contains(u"Fan 2 (Fan 2): Max fan"_s), qPrintable(t));
    }
    void initTestCase() { qputenv("LANG", "en_US.UTF-8"); }

    // ---------- restoring the saved settings ----------
    void restoreSaved()
    {
        Rig r("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        r.p.fanList[1].autoControl = false;                     // set from outside, no saved setting
        r.p.fanList[1].target = 63;
        r.s.restore();
        QVERIFY(r.s.restored());
        QCOMPARE(r.p.log, QStringList{ u"spd 0 40"_s });        // fan 1 gets no command (nothing saved for it)
        QCOMPARE(r.s.fanSt()[1].mode, 1);                      // only shown as it is
        QCOMPARE(r.s.fanSt()[1].fixed, 0.63);
        QCOMPARE(r.s.fanSt()[0].curve, FanState::defaultCurve());   // full(): the default curve filled in
        r.p.log.clear();
        r.s.restore();                                          // once, while the fan count stays
        QVERIFY(r.p.log.isEmpty());
        r.p.fanList.append({ u"Fan 3"_s, 50, true, false, 30, 30 });
        r.s.restore();                                          // a fan more: again
        QCOMPARE(r.s.fanSt().size(), 3);
    }
    void restoreGlobal()
    {
        Rig r("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}},\"global\":{\"on\":true,\"st\":{\"mode\":1,\"fixed\":0.7}}}}}");
        r.s.restore();
        QCOMPARE(r.p.log, (QStringList{ u"spd 0 70"_s, u"spd 1 70"_s }));   // global wins, on every fan
        QVERIFY(r.s.globalOn());
    }
    void restoreNoFans()
    {
        Rig r(QByteArray(), 0);
        r.s.restore();
        QVERIFY(!r.s.restored());
    }
    void restorePerConfig()
    {
        Rig r("{\"configs\":{\"TestB\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        r.s.restore();                                          // TestA has nothing saved
        QVERIFY(r.p.log.isEmpty());
        r.p.config = u"TestB"_s;
        r.s.unrestore();
        r.s.restore();
        QCOMPARE(r.p.log, QStringList{ u"spd 0 40"_s });
    }
    void restoreKeepsAnOldGlobal()
    {
        // A config without a saved global keeps the previous globalSt (only globalOn goes off)
        Rig r("{\"configs\":{\"TestA\":{\"global\":{\"on\":true,\"st\":{\"mode\":1,\"fixed\":0.7}}},\"TestB\":{}}}");
        r.s.restore();
        r.p.config = u"TestB"_s;
        r.s.unrestore();
        r.s.restore();
        QVERIFY(!r.s.globalOn());
        QCOMPARE(r.s.globalSt().fixed, 0.7);
    }

    // ---------- changes: saved, the active profile becomes custom ----------
    void setFanSavesAndApplies()
    {
        Rig r("{\"configs\":{\"TestA\":{\"active\":\"quiet\"}}}");
        r.s.restore();
        r.s.setFan(1, fixedSt(0.55));
        QCOMPARE(r.p.log, QStringList{ u"spd 1 55"_s });
        QCOMPARE(r.settings.fanOf(u"TestA"_s, 1)->fixed, 0.55);
        QCOMPARE(r.settings.activeOf(u"TestA"_s), QString());  // a manual change: no profile any more
    }
    void setFanWhileGlobalOn()
    {
        Rig r("{\"configs\":{\"TestA\":{\"global\":{\"on\":true,\"st\":{\"mode\":1,\"fixed\":0.7}}}}}");
        r.s.restore();
        r.p.log.clear();
        r.s.setFan(0, fixedSt(0.2));                            // saved, but Global drives the fans
        QVERIFY(r.p.log.isEmpty());
        QCOMPARE(r.settings.fanOf(u"TestA"_s, 0)->fixed, 0.2);
    }
    void globalOnOff()
    {
        Rig r("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        r.s.restore();
        r.p.log.clear();
        r.s.setGlobal(fixedSt(0.8));                            // off: only saved
        QVERIFY(r.p.log.isEmpty());
        r.s.setGlobalOn(true);
        QCOMPARE(r.p.log, (QStringList{ u"spd 0 80"_s, u"spd 1 80"_s }));
        r.p.log.clear();
        r.s.setGlobalOn(false);                                 // each fan its own again: fan 1 mirrored "auto"
        QCOMPARE(r.p.log, (QStringList{ u"spd 0 40"_s, u"auto 1"_s }));
        QCOMPARE(r.settings.globalOf(u"TestA"_s)->on, false);
    }

    // One fan changed while the Global setting (a built-in profile) rules every fan: that fan gets it, the others keep
    // what they run by, without a new command
    void changeFanLeavesGlobal()
    {
        Rig r;
        r.s.restore();
        QVERIFY(r.s.applyByName(u"quiet"_s, false).ok);
        const FanSt quiet = r.s.globalSt();
        QCOMPARE(r.s.settingOf(0).curve, quiet.curve);          // (what the fan runs by, not its own "auto")
        QCOMPARE(r.s.fanSt()[0].mode, 0);
        r.p.log.clear();
        r.s.changeFan(0, fixedSt(0.55));
        QVERIFY(!r.s.globalOn());
        QCOMPARE(r.p.log, QStringList{ u"spd 0 55"_s });
        QCOMPARE(r.s.settingOf(0).fixed, 0.55);
        QCOMPARE(r.s.settingOf(1).mode, 2);
        QCOMPARE(r.s.settingOf(1).curve, quiet.curve);
        QCOMPARE(r.c.target(1)->curve, quiet.curve);
        QCOMPARE(r.settings.fanOf(u"TestA"_s, 1)->curve, quiet.curve);   // saved: the same after a restart
        QCOMPARE(r.settings.globalOf(u"TestA"_s)->on, false);
        QCOMPARE(r.settings.activeOf(u"TestA"_s), QString());
    }
    // ... also when the newest Global setting hadn't reached the fans yet: the others get that one
    void changeFanLeavesGlobalWhileDragged()
    {
        Rig r;
        r.s.restore();
        r.s.changeAll(fixedSt(0.30));
        r.s.changeAll(fixedSt(0.40));
        r.s.changeAll(fixedSt(0.50));                            // (waits)
        QCOMPARE(r.c.target(1)->fixed, 0.40);
        r.s.changeFan(0, fixedSt(0.90));
        QCOMPARE(r.c.target(0)->fixed, 0.90);
        QCOMPARE(r.c.target(1)->fixed, 0.50);
    }
    void changeAllTurnsGlobalOn()
    {
        Rig r("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        r.s.restore();
        r.p.log.clear();
        r.s.changeAll(fixedSt(0.8));
        QVERIFY(r.s.globalOn());
        QCOMPARE(r.p.log, (QStringList{ u"spd 0 80"_s, u"spd 1 80"_s }));
        QCOMPARE(r.settings.globalOf(u"TestA"_s)->on, true);
        QCOMPARE(r.settings.fanOf(u"TestA"_s, 0)->fixed, 0.4);   // the fans' own settings stay
    }

    // ---------- a slider being dragged ----------
    // Every step shows and is saved at once; the fans get the first and then the newest one, not each of them
    void draggingWritesTheNewest()
    {
        Rig r;
        r.s.applyEveryMs = 60;
        r.s.restore();
        r.s.setFan(0, fixedSt(0.30));
        r.p.log.clear();
        for (int i = 31; i <= 60; ++i) {
            r.s.setFan(0, fixedSt(i / 100.0));
            QCOMPARE(r.s.fanSt()[0].fixed, i / 100.0);
        }
        QCOMPARE(r.p.log, QStringList());                        // (30 % went out; the next waits)
        QCOMPARE(r.settings.fanOf(u"TestA"_s, 0)->fixed, 0.60);
        r.s.setFan(1, fixedSt(0.44));                            // another fan doesn't wait for this one
        QCOMPARE(r.p.log, QStringList{ u"spd 1 44"_s });
        QTRY_COMPARE(r.p.log, (QStringList{ u"spd 1 44"_s, u"spd 0 60"_s }));
        QTest::qWait(150);
        QCOMPARE(r.p.log.size(), 2);                             // (and nothing after it)
        r.s.setFan(0, fixedSt(0.70));                            // a pause: at once again
        QCOMPARE(r.p.log.last(), u"spd 0 70"_s);
    }
    // Another mode is no drag: automatic above all goes at once, and what waited is dropped
    void draggingThenAuto()
    {
        Rig r;
        r.s.applyEveryMs = 60;
        r.s.restore();
        r.s.setFan(0, fixedSt(0.30));
        r.s.setFan(0, fixedSt(0.90));                            // (waits)
        r.p.log.clear();
        r.s.setFan(0, FanState::autoSt());
        QCOMPARE(r.p.log, QStringList{ u"auto 0"_s });
        r.s.setFan(0, FanState::autoSt());                       // (asked twice: twice at once)
        QCOMPARE(r.p.log.size(), 2);
        QTest::qWait(150);
        QCOMPARE(r.p.log.size(), 2);
        QVERIFY(!r.c.target(0));
    }
    // What waits never reaches fans it isn't for any more: a profile, the firmware taking the fan back, another
    // config, quitting
    void draggingDropped_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("profile") << 0;
        QTest::newRow("handed back") << 1;
        QTest::newRow("another config") << 2;
        QTest::newRow("quitting") << 3;
    }
    void draggingDropped()
    {
        QFETCH(int, how);
        Rig r;
        r.s.applyEveryMs = 60;
        r.s.restore();
        r.s.setFan(0, fixedSt(0.30));
        r.s.setFan(0, fixedSt(0.93));                            // (waits)
        if (how == 0) QVERIFY(r.s.applyByName(u"auto"_s, false).ok);
        if (how == 1) r.s.handedBack(0);
        if (how == 2) { r.c.forgetFans(); r.s.unrestore(); }
        if (how == 3) r.c.quit([](const FanController::QuitResult &) {});
        QTest::qWait(150);
        QVERIFY2(!r.p.log.contains(u"spd 0 93"_s), qPrintable(r.p.log.join(u", "_s)));
        QVERIFY(!r.c.target(0));
    }

    // The ids can't be used for a moment while a step waits (nothing could be written to the right fan): it goes to the
    // fan once they can, so the fan runs at what is shown and saved
    void draggingWhileTheIdsBreak()
    {
        Rig r;
        r.s.applyEveryMs = 60;
        r.p.fanList[0].id = u"json:a"_s;
        r.p.fanList[1].id = u"json:b"_s;
        r.s.restore();
        r.s.setFan(0, fixedSt(0.30));
        r.s.setFan(0, fixedSt(0.90));                            // (waits)
        r.p.log.clear();
        r.p.fanList[1].id = u"json:a"_s;
        QTest::qWait(150);
        QVERIFY2(!r.p.log.contains(u"spd 0 90"_s), qPrintable(r.p.log.join(u", "_s)));
        r.p.fanList[1].id = u"json:b"_s;
        r.c.control();                                           // (the next round sees it)
        QTRY_COMPARE_WITH_TIMEOUT(r.c.target(0)->fixed, 0.90, 1000);
    }
    // A change is said once it is whole: no client is shown a mix of the old and the new settings
    void changeFanSaysOnlyTheResult()
    {
        Rig r("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.11},\"1\":{\"mode\":1,\"fixed\":0.22}}}}}");
        r.s.restore();
        r.s.changeAll(fixedSt(0.70));
        QStringList said;
        const auto say = [&] { said << u"%1 %2 %3"_s.arg(r.s.globalOn()).arg(r.s.settingOf(0).fixed).arg(r.s.settingOf(1).fixed); };
        connect(&r.settings, &Settings::changed, &r.s, say);
        connect(&r.s, &FanState::changed, &r.s, say);
        r.s.changeFan(0, fixedSt(0.55));
        QVERIFY(!said.isEmpty());
        said.removeDuplicates();
        QCOMPARE(said, QStringList{ u"0 0.55 0.7"_s });
    }

    // ---------- built-in profiles, applying one ----------
    void builtinQuiet()
    {
        Rig r;
        r.s.restore();
        const auto res = r.s.applyByName(u"quiet"_s, false);
        QVERIFY(res.ok);
        QCOMPARE(res.text, u"Applied: Quiet"_s);
        QVERIFY(r.s.globalOn());
        QCOMPARE(r.s.globalSt().src, u"max"_s);
        QCOMPARE(r.s.globalSt().hyst, 4);
        QCOMPARE(r.s.globalSt().curve.first(), (CurvePoint{ 45, 0 }));
        QCOMPARE(r.settings.activeOf(u"TestA"_s), u"quiet"_s);
        QCOMPARE(r.settings.fanOf(u"TestA"_s, 0)->mode, 0);     // the fans' own settings: auto
    }
    void builtinAuto()
    {
        Rig r("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        r.s.restore();
        r.p.log.clear();
        QVERIFY(r.s.applyByName(u"NBFC Auto"_s, false).ok);     // the English label works too
        QVERIFY(!r.s.globalOn());
        QCOMPARE(r.p.log, (QStringList{ u"auto 0"_s, u"auto 1"_s }));
        QVERIFY(!r.c.controlling());
    }

    // ---------- applying by name ----------
    void nameLookup()
    {
        Rig r("{\"configs\":{\"TestA\":{\"profiles\":[{\"name\":\"Gece\",\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.3}}}, {\"name\":\"gece\",\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.6}}}, {\"name\":\"quiet\",\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.9}}}]}}}");
        r.s.restore();
        QVERIFY(r.s.applyByName(u" gece "_s, false).ok);        // the exact (trimmed) name first
        QCOMPARE(r.s.fanSt()[0].fixed, 0.6);
        QVERIFY(r.s.applyByName(u"GECE"_s, false).ok);          // then any case: the first one
        QCOMPARE(r.s.fanSt()[0].fixed, 0.3);
        QVERIFY(r.s.applyByName(u"quiet"_s, false).ok);         // a built-in's name: the built-in, not the user's
        QVERIFY(r.s.globalOn());
        QVERIFY(r.s.applyByName(u"Sessiz"_s, false).ok);        // the Turkish label too
        QCOMPARE(r.settings.activeOf(u"TestA"_s), u"quiet"_s);
        const auto none = r.s.applyByName(u"nope"_s, false);
        QVERIFY(!none.ok && none.usage);
        QVERIFY(none.text.startsWith(u"Profile not found: nope\n"_s));
        QVERIFY(none.text.contains(u"* Quiet  (quiet)"_s));     // the list, the active one marked
    }
    void refusedStates()
    {
        Rig r;
        auto res = r.s.applyByName(u"quiet"_s, false);          // not restored yet
        QVERIFY(!res.ok && !res.usage);
        QCOMPARE(res.text, u"Fans not read yet (is NBFC running?), try again"_s);
        r.s.restore();
        r.p.isRunning = false;
        QCOMPARE(r.s.applyByName(u"quiet"_s, false).text, u"The NBFC service is not running"_s);
        r.p.isRunning = true;
        r.p.isReadOnly = true;
        QCOMPARE(r.s.applyByName(u"quiet"_s, false).text, u"NBFC is in read-only mode, fan speeds can't be written"_s);
    }
    void notification()
    {
        Rig r;
        QSignalSpy sent(&r.notifier, &Notifier::sent);
        r.s.restore();
        QVERIFY(r.s.applyByName(u"quiet"_s, false).ok);         // from the UI: no notification
        QCOMPARE(sent.count(), 0);
        QVERIFY(r.s.applyByName(u"balanced"_s, true).ok);       // from a terminal: one notification
        QCOMPARE(sent.count(), 1);
        QCOMPARE(sent[0][0].toString(), u"Fan profile: Balanced"_s);
        QCOMPARE(sent[0][2].toInt(), int(Notifier::Low));
        r.settings.setNotify(u"profile"_s, false);
        QVERIFY(r.s.applyByName(u"quiet"_s, true).ok);
        QCOMPARE(sent.count(), 1);
        r.settings.setNotify(u"profile"_s, true);
        r.settings.setNotify(u"enabled"_s, false);
        QVERIFY(r.s.applyByName(u"quiet"_s, true).ok);
        QCOMPARE(sent.count(), 1);
    }
    void turkish()
    {
        Rig r("{\"ui\":{\"lang\":\"tr\"}}");
        r.s.restore();
        QCOMPARE(r.s.applyByName(u"quiet"_s, false).text, u"Uygulandı: Sessiz"_s);
    }

    // The firmware took fans back (FanPlugin::handedBack): their setting becomes Auto and is saved; nothing before the
    // saved settings are restored; the global setting on: all of them
    void handedBack()
    {
        Rig r("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4},\"1\":{\"mode\":1,\"fixed\":0.5}}}}}");
        r.s.handedBack(-1);                                       // not restored yet: nothing
        r.s.restore();
        QCOMPARE(r.s.fanSt()[0].mode, 1);
        r.s.handedBack(1);
        QCOMPARE(r.s.fanSt()[1].mode, 0);
        QCOMPARE(r.s.fanSt()[0].mode, 1);
        QCOMPARE(r.settings.fanOf(u"TestA"_s, 1)->mode, 0);
        r.s.handedBack(-1);
        QCOMPARE(r.s.fanSt()[0].mode, 0);
        r.s.setGlobalOn(true);
        r.s.setGlobal(fixedSt(0.7));
        r.s.handedBack(0);
        QCOMPARE(r.s.globalSt().mode, 0);
    }

    // ---------- saving, removing ----------
    void saveAndRemove()
    {
        Rig r("{\"configs\":{\"TestA\":{\"fans\":{\"0\":{\"mode\":1,\"fixed\":0.4}}}}}");
        QCOMPARE(r.s.saveProfile(u"Night"_s), u"Fans not read yet (is NBFC running?), try again"_s);
        r.s.restore();
        QCOMPARE(r.s.saveProfile(u"   "_s), u"A profile needs a name"_s);
        QCOMPARE(r.s.saveProfile(QString(33, u'x')), u"A profile name can have at most 32 characters"_s);
        QCOMPARE(r.s.saveProfile(u"Sessiz"_s), u"This name belongs to a built-in profile, pick another one."_s);
        QCOMPARE(r.s.saveProfile(u"  Night "_s), QString());
        const auto saved = r.settings.profilesOf(u"TestA"_s);
        QCOMPARE(saved.size(), 1);
        QCOMPARE(saved[0].name, u"Night"_s);
        QCOMPARE(saved[0].fans.value(u"0"_s).fixed, 0.4);      // the snapshot
        QVERIFY(saved[0].global && !saved[0].global->on);
        QCOMPARE(r.settings.activeOf(u"TestA"_s), u"Night"_s);
        QCOMPARE(r.s.removeProfile(u"night"_s), u"Profile not found: night"_s);   // the exact name
        QCOMPARE(r.s.removeProfile(u"Night"_s), QString());
        QVERIFY(r.settings.profilesOf(u"TestA"_s).isEmpty());
        QCOMPARE(r.settings.activeOf(u"TestA"_s), QString());
    }
};

QTEST_GUILESS_MAIN(TstFanState)
#include "tst_fanstate.moc"
