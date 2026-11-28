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
    bool canWrite() const;
    void setTesting(bool on) { m_testing = on; }
    bool testing() const { return m_testing; }
    FanController(FanPlugin &plugin, const I18n &i18n, QObject *parent = nullptr);

    std::function<double()> gpuTemp;      // the discrete GPU's temperature (NaN while asleep / absent)
    std::function<double()> cpuTemp;      // the kernel's CPU temperature, when the plugin reports none (NaN if unknown)
    std::function<qint64()> now;          // the clock (tests)

    // ---------- settings ----------
    double safety() const { return m_safety; }           // at this temperature Fixed/Curve fans go to 100% (C-7)
    void setSafety(double v) { m_safety = v; }
    static constexpr int safetyHyst = 3;                  // released this far below the limit
    static constexpr int rampDown = 5;                    // % per round at most when slowing down

    // ---------- control ----------
    // idx = fan index, -1 = all current fans; st.mode 0 hands the fan back to the driver's automatic control (C-2)
    void applyTarget(int idx, const FanSt &st);
    void control();                                       // after every successful status read (C-1..C-11)
    void checkBoost();                                    // after every successful status read (B-5)
    void forgetFans();                                    // another config: the old one's settings don't apply (CF-1)

    // Max fan (B-1..B-4): minutes > 0 for that long, < 0 until turned off, 0 off. false if it can't be turned on now
    bool setBoost(qint64 minutes);
    bool boosting() const { return m_boostUntil != 0; }
    qint64 boostUntil() const { return m_boostUntil; }  // 0 off, -1 until turned off, else the end (ms)
    QString boostBlocked() const;                         // why it can't be turned on now ("" = it can)

    // Fans in Fixed/Curve mode (sensors are needed, P-1), and whether Solwind drives fans at all (fast pace)
    bool needsSensors() const;
    bool controlling() const { return needsSensors() || boosting(); }
    bool owned() const { return controlling(); }          // something to hand back when quitting
    QList<int> targetFans() const;                        // the fans with a Fixed/Curve setting
    std::optional<FanSt> target(int fan) const { return m_fans.value(fan).target; }
    bool hot(int fan) const { return m_fans.value(fan).hot; }   // held at 100% by the safety limit
    bool quitting() const { return m_quitting; }

    // Quit (QT-2, QT-3): nothing is written any more; owned fans go back to automatic first, then done()
    struct QuitResult {
        bool fixedSpeedsSaved = false;    // the driver isn't running, and sets fixed speeds again when it starts
        bool handBackFailed = false;      // the driver didn't take "everything back to automatic"
        QString error;                    // why (its first line)
    };
    void quit(std::function<void(const QuitResult &)> done);

    // ---------- the maths ----------
    static double curveAt(const FanSt &st, double t);
    // Speed up at once; slow down only when the temperature is st.hyst °C below the curve, by at most rampDown (C-9)
    double curveLevel(int fan, const FanSt &st, double t) const;
    double sourceTemp(int fan, const QString &src) const;   // C-6: cpu (the driver's) | gpu | max, GPU falls back
    double hottest(int fan) const { return sourceTemp(fan, QStringLiteral("max")); }
    double level(int fan) const { return m_fans.value(fan).level.value_or(std::numeric_limits<double>::quiet_NaN()); }
    void setLevel(int fan, double v) { m_fans[fan].level = v; }   // (tests)

signals:
    void commandFailed(const QString &msg);               // a speed could not be written (C-11)
    void releaseFailed(const QString &msg);               // a fan could not be handed back (C-12)
    void boostEnded();                                    // a timed max fan run ended (B-5)
    void changed();                                       // targets, max fan or held fans changed

private:
    bool m_testing = false;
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
        std::optional<qint64> noTempSince;    // since when it has no temperature (Curve: its source; Fixed: any)
        std::optional<Release> releasing;     // handed back to automatic, not confirmed yet
    };
    QMap<int, FanRuntime> m_fans;
    qint64 m_boostUntil = 0;
    bool m_quitting = false;
};
