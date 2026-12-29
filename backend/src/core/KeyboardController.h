#pragma once

#include "Cmd.h"
#include "KbdIo.h"
#include "KeyboardParse.h"
#include "Paths.h"

#include <QColor>
#include <QHash>
#include <QObject>
#include <QThread>
#include <QTimer>

#include <functional>
#include <optional>

class I18n;
class Settings;

// The keyboard light, on top of the keyboard plugins:
// detection (one read at a time), the chosen colour and brightness, writing (colour first, then brightness), software
// effects (breathing, colour cycle), recovery after a write error, the brightness fix after waking up, granting and
// removing the write permission (pkexec). What it is called in words is KeyboardText's.
// control false (tests, probes): it only reads, nothing is ever written, no effect runs.
// Deliberate differences: writes go through a thread of the daemon instead of an awk process (no
// lost writes while it restarts; nothing is created in /sys; an effect skips a frame while the last one is still being
// written), and once quitting has begun nothing is written but the static colour.
class KeyboardController : public QObject
{
    Q_OBJECT
public:
    KeyboardController(const Paths &paths, Settings &settings, const I18n &i18n, bool control = true, QObject *parent = nullptr);
    // The loaded keyboard plugins, in the order they are asked (before start())
    void setPlugins(const QList<const KeyboardPlugin *> &plugins) { m_plugins = plugins; m_io->setPlugins(plugins); }
    ~KeyboardController() override;

    void start();                                         // the first read
    std::function<qint64()> now;                          // the clock (tests)

    // ---------- what was found ----------
    const KeyboardPlugin *plugin() const { return m_plugin; }
    QString backend() const { return m_plugin ? m_plugin->id() : QString(); }
    bool available() const { return m_plugin; }
    QStringList zones() const { return m_zones; }
    QString name() const { return m_name; }
    QString driver() const { return m_driver; }
    QStringList dmi() const { return m_dmi; }             // vendor, product, family, board
    QString kernel() const { return m_kernel; }
    QStringList notes() const { return m_notes; }
    // A light no plugin takes (the note no-plugin): its name and driver
    QString unsupportedName() const { return m_unsupportedName; }
    QString unsupportedDriver() const { return m_unsupportedDriver; }
    bool rgb() const { return m_plugin && m_plugin->rgb(); }
    bool hasBrightness() const { return m_plugin && m_plugin->hasBrightness(); }
    bool effectsAllowed() const { return rgb() && m_plugin->effectsTested(m_driver); }
    bool tested() const { return m_plugin && m_plugin->tested(m_driver); }
    bool writable() const { return m_writable; }
    bool ruleLegacy() const { return m_ruleLegacy; }
    QString detectionText() const { return m_lastScan; }  // the last detection's lines (KeyboardScan), for reports
    QString ruleAt() const { return m_ruleAt; }
    bool ready() const { return m_ready; }
    bool permBusy() const { return m_permBusy; }
    bool control() const { return m_control; }
    bool quitting() const { return m_quitting; }

    // ---------- state ----------
    int maxBrightness() const { return m_maxBrightness; }
    int brightness() const { return m_brightness; }
    QColor color() const { return m_color; }
    // false: color() is only the default - the light's can't be read back (ASUS TUF) and none was chosen yet
    bool colorKnown() const;
    // A colour per zone, on an RGB light with more than one: the zones' names in the order their colours are given, left to
    // right where that is known ("" = not known); empty: one colour for the whole keyboard
    QStringList zoneNames() const { return rgb() && m_zones.size() > 1 ? m_zoneNames : QStringList(); }
    // "#RRGGBB" per zone as zoneNames orders them; empty: every zone has color()
    // (colours saved for another keyboard's number of zones don't count)
    QStringList zoneColors() const { return m_zoneColors.size() == zoneNames().size() ? m_zoneColors : QStringList(); }
    QString error() const { return m_error; }
    QString effect() const { return m_effect; }
    QString source() const { return m_source; }
    QStringList colors() const { return m_colors; }
    double speed() const { return m_speed; }
    double period() const { return 8 - 7 * m_speed; }     // one breath / one colour (s): 8 .. 1
    bool paused() const { return m_paused; }
    bool effectActive() const { return m_control && !m_quitting && m_effect != QLatin1String("static") && effectsAllowed() && m_writable && !m_paused; }
    int cycleIndex() const { return m_cycleIndex; }
    int themeCount() const { return m_themeCount; }
    double minLevel() const { return m_minLevel; }
    double maxLevel() const { return m_maxLevel; }
    bool lostEffect() const { return m_lostEffect; }
    QList<QColor> themeColors() const;                    // the theme's as an effect uses them; none given yet: empty
    QList<QColor> cycle() const;                          // the colours the effect goes through

    // ---------- actions ----------
    void refresh(std::function<void()> done = nullptr);
    void setBrightness(double b);
    void setColor(const QColor &c);                       // (also "#rrggbb" through QColor::fromString); on every zone
    void setZoneColors(const QStringList &colors);        // "#rrggbb" each, as many as zoneNames; else nothing
    void setEffect(const QString &e);
    bool setSource(const QString &s);
    // The desktop theme's colours ("#rrggbb", the main one first), from whoever has them; kept for the next start.
    // Solwind knows no desktop: a window or the color system's own hook gives them (docs/THEMES.md)
    void setTheme(const QStringList &colors);
    void setThemeCount(double n);
    void setColors(const QStringList &list);
    void setSpeed(double v);
    void setRange(double lo, double hi);
    void grantPermission();
    void revokePermission();
    void flushSaves();
    // Before quitting: back to the chosen static colour, pending writes done; then done (also at once)
    void restoreForQuit(std::function<void()> done);
    // systemd-logind's PrepareForSleep (SleepWatch): the brightness before sleeping is kept, the fix after waking up
    // runs at once. Without logind the jump of the wall clock still finds a wake-up (wakeGap).
    void goingToSleep();
    void wokeUp();

    static constexpr int wakeGap = 15000;                 // a wall-clock jump this long between wake checks = slept

signals:
    void changed();
    void wroteFrame(const QString &value);                // (tests)
    void wrote(const QStringList &pathsAndValues, const QString &error);   // (tests: every batch, in order)

private:
    friend struct KeyboardProbe;                          // (tst_keyboard: reaches the recovery timers)
    void parse(const QString &text, quint64 readTag);
    void loadSaved();
    void queueColor();                                    // the chosen colours, as they are now
    void flushSoon();
    void showIfDark();
    void writeNext();
    void write(const QStringList &pathsAndValues, std::function<void(const QString &)> done, bool frame = false);
    // What to write for every zone: path, value, path, value... The colour first, then the brightness, so the light never
    // shows the new colour at the old brightness. colors: one value per zone, in m_zones' order
    QStringList batch(const std::optional<QStringList> &colors, const std::optional<QString> &brightness) const;
    QStringList chosenValues() const;                     // what each zone shows when no effect runs
    void sendFrame(const QString &value);
    void writeFailed(const QString &why);
    void scheduleRecover();
    void tryRecover();
    void recoverAgain();
    void restoreSavedEffect();
    void tick();
    void afterWake(const char *how);
    void verifyWake();
    // The light as it is after waking up. The key (Fn) only counts if it changed brightness_hw_changed to "0" since that
    // was last looked at
    struct WakeLook { std::optional<int> brightness; bool keyTurnedOff = false; QString hw; };
    void lookAfterWake(std::function<void(const WakeLook &)> done);
    void seedHwChanged();
    void permDone(int code, const QByteArray &out, const QByteArray &err);
    void updateTimers();
    QString colorPath(const QString &zone) const;
    QString colorValue(const QColor &c, double level) const;   // as the light takes it
    QString dir() const { return m_zones.isEmpty() ? QString() : m_zones[0]; }
    void readFiles(const QStringList &files, std::function<void(const QStringList &, const QList<bool> &)> done);

    Paths m_paths;
    Settings &m_settings;
    const I18n &m_i18n;
    const bool m_control;

    QThread m_ioThread;
    KbdIo *m_io = nullptr;
    quint64 m_tag = 0;
    QHash<quint64, std::function<void(const QString &)>> m_scans, m_writes;
    QHash<quint64, std::function<void(const QStringList &, const QList<bool> &)>> m_reads;

    // found
    const KeyboardPlugin *m_plugin = nullptr;
    QStringList m_zones, m_zoneNames;
    QList<qsizetype> m_zonePlace;   // m_zones[i]'s place in zoneNames
    QString m_name, m_driver, m_kernel, m_ruleAt, m_error;
    QStringList m_dmi{ QString(), QString(), QString(), QString() }, m_notes;
    bool m_writable = false, m_ruleLegacy = false, m_ready = false, m_permBusy = false;
    QString m_lastScan;
    QList<const KeyboardPlugin *> m_plugins;
    QString m_unsupportedName, m_unsupportedDriver;   // a light no plugin takes (note no-plugin)
    int m_maxBrightness = 255, m_brightness = 0;
    KbdFormat m_format;
    QColor m_color{ Qt::white };
    bool m_colorShown = false;      // the light's colour can be read
    QStringList m_zoneColors;       // "#RRGGBB" per zone, as zoneNames; empty: m_color on every zone

    // effect settings
    QString m_effect = QStringLiteral("static"), m_source = QStringLiteral("single");
    QStringList m_colors{ QStringLiteral("#ff0000"), QStringLiteral("#00ff00"), QStringLiteral("#0040ff") };
    QStringList m_theme;
    double m_speed = 0.5, m_minLevel = 0, m_maxLevel = 1;
    bool m_paused = false;
    int m_cycleIndex = 0, m_themeCount = 3;

    // reads
    QList<std::function<void()>> m_readWaiting, m_readCurrent;
    bool m_reading = false, m_readAgain = false;
    // writes
    std::optional<QStringList> m_pendingColor;            // one value per zone
    std::optional<QString> m_pendingBrightness;
    bool m_frameInFlight = false;
    qint64 m_brightAt = 0;
    quint64 m_brightTag = 0;        // the last write with a brightness in it (a read asked before it has the old one)
    bool m_brightReading = false, m_wakeReading = false;
    // after waking up: the brightness while awake (a read after the wake-up can't change it), and the last
    // brightness_hw_changed seen (the module changes it only for the key, so an old "0" isn't the key this time)
    int m_awakeBrightness = 0, m_wakeFixed = 0;
    QString m_hwSeen;
    bool m_wakeVerified = true;
    // recovery
    bool m_lostEffect = false, m_lightMissing = false;
    int m_recoverTries = 0, m_externalTries = 0;
    // effects
    double m_t0 = 0;                                      // (a double: setSpeed keeps the phase)
    QString m_lastFrame;
    qint64 m_lastAwake = 0;
    bool m_quitting = false;

    QTimer m_flush, m_recover, m_healthy, m_effectTimer, m_saveSpeed, m_saveRange, m_wake, m_wakeVerify, m_externalRetry;
    Cmd m_perm;
};
