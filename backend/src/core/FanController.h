#pragma once

#include "Settings.h"
#include "plugins/FanPlugin.h"

#include <QMap>
#include <QObject>

#include <functional>
#include <limits>
#include <optional>

class I18n;

// The fan control loop. Runs after every status read of the fan plugin; writes only through it, and only while the
// plugin may write and takes speeds now. Every rule here is the core's, never a plugin's: the safety limit, curves,
// "did the speed take", handing fans back, max fan.
class FanController : public QObject
{
    Q_OBJECT
public:
    // Writing is allowed only through a plugin trusted to write (WriteTested), or an Untested one the user is testing
    // on this laptop (solwind plugin test: a marker file next to it, see PluginLoader)
    bool canWrite() const;                                // trusted, and the plugin's fan ids are usable
    bool trusted() const;                                 // trusted (enough to give fans back, whatever their ids)
    // Why the plugin's fan ids can't be used ("" = they can, or it gives none): every fan has a good, unique id, or
    // none has one. Until then nothing but "back to automatic" is written.
    QString idProblem() const;
    // A fan's id for clients (Fans.Fans "id"): the plugin's stable id, or "#<position>" when it gives none (or its
    // ids can't be used); and back, -1 for none
    QString fanId(int fan) const { return keyOf(fan); }
    int fanIndex(const QString &id) const
    {
        for (int i = 0; i < int(m_plugin.fans().size()); ++i) if (keyOf(i) == id) return i;
        return -1;
    }
    void setTesting(bool on) { m_testing = on; }
    bool testing() const { return m_testing; }
    FanController(FanPlugin &plugin, const I18n &i18n, QObject *parent = nullptr);

    std::function<double()> gpuTemp;      // the discrete GPU's temperature (NaN while asleep / absent)
    std::function<double()> cpuTemp;      // the kernel's CPU temperature (NaN if unknown)
    // The CPU temperature everything goes by: the fan driver's, else the kernel's while it reports none (NBFC stopped)
    double cpuNow() const;
    // The clocks, ms (tests set them). The loop's rules go by the time awake, max fan ends by the time with sleep
    std::function<qint64()> awake;        // Clock::awakeMs
    std::function<qint64()> withSleep;    // Clock::withSleepMs
    // The time of day, since the epoch: only for max fan's end as clients see it (boostUntil), never for "how long"
    std::function<qint64()> now;

    // ---------- settings ----------
    double safety() const { return m_safety; }           // at this temperature Fixed/Curve fans go to 100%
    void setSafety(double v) { m_safety = v; }
    static constexpr int safetyHyst = 3;                  // released this far below the limit
    static constexpr int rampDown = 5;                    // % per round at most when slowing down

    // ---------- control ----------
    // idx = fan index, -1 = all current fans; st.mode 0 hands the fan back to the driver's automatic control
    void applyTarget(int idx, const FanSt &st);
    void control();                                       // after every successful status read
    void checkBoost();                                    // after every successful status read
    // The computer slept: a driver can still say a speed its firmware dropped meanwhile, so every speed is written again
    void wokeUp() { for (FanRuntime &r : m_fans) r.lastSent.reset(); }
    void forgetFans();                                    // another config: the old one's settings don't apply

    // Max fan: minutes > 0 for that long, < 0 until turned off, 0 off. false if it can't be turned on now
    bool setBoost(qint64 minutes);
    bool boosting() const { return m_boost.has_value(); }
    qint64 boostUntil() const { return m_boost ? m_boost->shown : 0; }  // 0 off, -1 until turned off, else the end (by now())
    QString boostBlocked() const;                         // why it can't be turned on now ("" = it can)

    // Fans in Fixed/Curve mode (the sensors are needed), and whether Solwind drives fans at all (fast pace)
    bool hasTargets() const;                              // a fan has a Fixed/Curve setting
    bool needsSensors() const { return hasTargets(); }
    bool controlling() const { return needsSensors() || boosting(); }
    bool owned() const { return controlling(); }          // something to hand back when quitting
    QList<int> targetFans() const;                        // the fans with a Fixed/Curve setting
    std::optional<FanSt> target(int fan) const;
    bool hot(int fan) const;                              // held at 100% by the safety limit
    bool quitting() const { return m_quitting; }
    // What Solwind does with a fan now (Fans.Fans "state"). Auto: nothing, the laptop drives it (its setting is Auto, or
    // Solwind can't write). Safety: 100 %, too hot or without a temperature for noTempMs. Boost: max fan
    enum class Doing { Auto, Fixed, Curve, Boost, Safety };
    Doing doing(int fan) const;

    // Quit: nothing is written any more; owned fans go back to automatic first, then done()
    struct QuitResult {
        bool fixedSpeedsSaved = false;    // the driver isn't running, and sets fixed speeds again when it starts
        bool handBackFailed = false;      // the driver didn't take "everything back to automatic"
        QString error;                    // why (its first line)
    };
    void quit(std::function<void(const QuitResult &)> done);

    // ---------- the maths ----------
    static double curveAt(const FanSt &st, double t);
    // Speed up at once; slow down only when the temperature is st.hyst °C below the curve, by at most rampDown
    double curveLevel(int fan, const FanSt &st, double t) const;
    double sourceTemp(int fan, const QString &src) const;
    // What a fan's Curve follows right now (Fans.Fans "follows"): "cpu", "gpu", "max" (the hotter of both), "none" (no
    // temperature can be read: after 15 s the safety rule runs it at 100 %), or "" (no Curve setting of Solwind's drives it).
    // "gpu" asked while the GPU can't be read says "cpu": that is what the curve follows then
    QString follows(int fan) const;   // cpu (the driver's) | gpu | max; no GPU: the CPU
    double followsTemp(int fan) const;                    // that temperature now (NaN: none, or it follows none)
    double hottest(int fan) const { return sourceTemp(fan, QStringLiteral("max")); }
    double level(int fan) const;
    void setLevel(int fan, double v) { m_fans[keyOf(fan)].level = v; }   // (tests)

signals:
    void commandFailed(const QString &msg);               // a speed could not be written
    void releaseFailed(const QString &msg);               // a fan could not be handed back
    void boostEnded();                                    // a timed max fan run ended
    void changed();                                       // targets, max fan or held fans changed

private:
    bool m_testing = false;
    // idProblem() as of the last look (refreshIds, at every entry point: control, applyTarget, ...): what keys use
    QString m_idProblem;
    void refreshIds();
    // Every fan back to automatic in one command, each one then checked as it goes back (another config, ids that
    // became unusable): what is safe whatever the plugin's list looks like right now
    void handBackAll();
    // Ids that can't be used: a fan the hand-back didn't take, hot or without a temperature for long, gets 100 % (the
    // command goes to a position, and 100 % is safe for whichever fan is there); no other speed
    void unkeyedFan(int fan, qint64 now);                 // one round for a fan while the ids can't be used
    void sendFull(int fan);                               // 100 % to it, by position (unkeyedFan only)
    bool active() const;                                  // it may write speeds now (the loop's first question)
    double tempOf(int fan) const;
    void markReleasing(int fan);
    void checkRelease(int fan, qint64 now);
    void send(int fan, int pct);
    void sendAuto(int fan);

    FanPlugin &m_plugin;
    const I18n &m_i18n;
    double m_safety = 90;
    static constexpr qint64 noTempMs = 15000;
    // Everything the loop knows about one fan, by its index (an entry may outlive the current fan list)
    struct Release { qint64 at; quint64 seq; int tries; };
    struct FanRuntime {
        std::optional<FanSt> target;          // its Fixed/Curve setting (none: automatic)
        std::optional<int> lastSent;          // the speed sent last (none: nothing sent, or to be written again)
        bool inFlight = false;                // a speed is on its way to the driver
        quint64 takenAt = 0;                  // the read count by which the driver had taken lastSent
        std::optional<double> level;          // a Curve fan's current level (%)
        bool hot = false;                     // held at 100% by the safety limit
        std::optional<qint64> noTempSince;    // since when its CPU side (tempOf) can't be read, whatever the GPU says
        std::optional<Release> releasing;     // handed back to automatic, not confirmed yet
        int missingReads = 0;                 // reads in a row it wasn't in the plugin's list (a fan with an id)
        // While the ids can't be used: held at 100 % because it stayed manual while hot (no hand-back asked then)
        bool heldFull = false;
        quint64 sentAt = 0;                   // the read count when 100 % was sent last (sendFull)
    };
    // After each look at the fan's CPU side: a cool GPU says nothing about a CPU that can't be read
    static void noteCpu(FanRuntime &r, double cpu, qint64 t);
    // Without a temperature for so long that the fan runs at 100 %
    static bool noTempLong(const FanRuntime &r, qint64 t);
    static constexpr int resendReads = 3;     // a 100 % not seen taken this many reads after it was sent goes again
    static constexpr int missingReadsMax = 3;  // then every fan is handed back: the gone one may still be manual
    // By fan key: the fan's id, or "#<position>" for a fan the plugin gives no id (FanId::positional)
    QMap<QString, FanRuntime> m_fans;
    QString keyOf(int fan) const;                         // the key of the fan at this position (as of refreshIds)
    int indexOf(const QString &key) const;                // its position now, -1 if it isn't in the list
    struct Boost {
        std::optional<qint64> end;            // by withSleep(); none: until turned off
        qint64 shown = -1;                    // the same end by now(), for clients
    };
    std::optional<Boost> m_boost;             // max fan runs
    bool m_quitting = false;
};
