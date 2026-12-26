#pragma once

#include <limits>

#include "Settings.h"

#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>

class FanController;
class FanPlugin;
class I18n;
class Notifier;

// Fan settings and profiles.
// The one source of the fans' settings: what the clients show and change, restored at start for the config the fans
// belong to, saved per config in settings.json.
class FanState : public QObject
{
    Q_OBJECT
public:
    FanState(FanPlugin &plugin, FanController &control, Settings &settings, const I18n &i18n, Notifier &notifier,
             QObject *parent = nullptr);

    // A built-in or user profile. Built-ins: `name` is the id saved as active, `label` is translated
    struct ProfileEntry {
        QString name;
        QString label;
        bool builtin = false;
        QString icon;
        Profile profile;              // fans + global (built-ins: global only; "auto": nothing)
    };
    struct Result {
        bool ok = false;
        bool usage = false;           // the name matched no profile (a wrong argument)
        QString text;
    };

    // ---------- the defaults ----------
    static QList<CurvePoint> defaultCurve();
    static FanSt autoSt();
    static FanSt full(const FanSt &s);   // a curve with fewer than 2 points becomes the default curve

    // ---------- state ----------
    const QList<FanSt> &fanSt() const { return m_fanSt; }
    const FanSt &globalSt() const { return m_globalSt; }
    bool globalOn() const { return m_globalOn; }
    bool restored() const { return m_restored; }
    QString notReadYet() const;           // the answer while the fans weren't read yet
    // What a fan runs by: the Global setting while it is on, else its own
    const FanSt &settingOf(int i) const { return m_globalOn ? m_globalSt : m_fanSt[i]; }

    // Startup and every status read (deferred): the saved settings of the config the fans belong to
    void restore();
    void unrestore();                                            // another config: restored on the next read

    // ---------- changes from clients ----------
    // A setting shows, and is saved, at once. The fans get the first change at once and, while the same thing keeps
    // changing (a slider being dragged), the newest one every applyEveryMs: each write goes to the laptop's controller.
    // (0: every one of them)
    int applyEveryMs = 250;
    void setFan(int i, const FanSt &st);
    void setGlobal(const FanSt &st);
    void setGlobalOn(bool on);
    // This fan runs by st from now on, whatever ruled it: with the Global setting on, it goes off and the other fans
    // keep it as their own, so nothing changes for them
    void changeFan(int i, const FanSt &st);
    void changeAll(const FanSt &st);                             // every fan runs by st: the Global setting, on
    // The fan plugin says the firmware took fans back on purpose (FanPlugin::handedBack): their setting becomes Auto,
    // saved, as if the user chose it, so the core never fights the firmware. fan -1, or any fan while the global
    // setting is on: every fan. Nothing before the saved settings are restored.
    void handedBack(int fan);

    // ---------- profiles ----------
    QList<ProfileEntry> builtins() const;
    QList<ProfileEntry> allProfiles() const;
    QString displayName(const ProfileEntry &p) const;
    QString activeId() const;
    QString activeName() const;
    QStringList namesOf(const ProfileEntry &p) const;
    bool isAutoProfile(const QString &name) const;
    bool reservedName(const QString &name) const;
    QStringList reservedNames() const;                          // every name the built-ins answer to (lower case)
    Profile snapshot(const QString &name) const;
    void applyProfile(const ProfileEntry &p);
    // By any name it answers to (UI, terminal, tray); fromClient: a terminal / keybind, notified if notify.profile
    Result applyByName(const QString &name, bool fromClient);
    QString profileList() const;
    // `solwind status` (statusText); gpu: the discrete GPU's temperature, NaN if none; cpu: Solwind's own CPU reading,
    // shown when the fan driver gives none (NBFC stopped)
    QString statusText(double gpu, double cpu = std::numeric_limits<double>::quiet_NaN()) const;
    // SaveProfile from a client: name trimmed, 1..32 characters, not a built-in's; "" = saved, else why not
    QString saveProfile(const QString &name);
    QString removeProfile(const QString &name);                 // "" = removed (built-ins can't be)

signals:
    void changed();

private:
    void reapply();
    void manualEdit();
    void apply(int which, int before);    // which: a fan, everyFan = the Global setting
    void applyNow(int which);
    void applyWaiting();
    void dropWaiting();

    FanPlugin &m_plugin;
    FanController &m_control;
    Settings &m_settings;
    const I18n &m_i18n;
    Notifier &m_notifier;
    QList<FanSt> m_fanSt;
    FanSt m_globalSt;
    bool m_globalOn = false;
    bool m_restored = false;
    bool m_applying = false;          // loading from settings / a profile: not a manual edit
    // A slider being dragged (applyEveryMs): what went to the fans since the timer started, and what waits for its end
    static constexpr int everyFan = -1;
    QTimer m_applyTimer;
    QSet<int> m_applied, m_waiting;
};
