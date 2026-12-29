#pragma once

#include "DBusUtil.h"

#include <QDBusContext>
#include <QObject>
#include <QStringList>
#include <QVariantMap>

class ClientHints;
class I18n;
class KeyboardController;

// D-Bus: /solwind/Keyboard, interface solwind.Keyboard - the keyboard light: what was found, its colour, brightness,
// effect and permission. Changes come as PropertiesChanged. The methods check what the terminal commands checked
// (solwind kbd ...) with the same messages, and answer the same texts ("Color: #FF0000", ...).
// Errors: solwind.Error.Usage (a wrong argument), solwind.Error.Failed (refused now: no light, not RGB, no permission,
// effects not available, quitting; why, as a code: Daemon.LastRefusal). Messages in the UI language.
class KeyboardApi : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "solwind.Keyboard")
    Q_PROPERTY(bool Available READ available)
    Q_PROPERTY(bool Ready READ ready)                        // the first read is done
    Q_PROPERTY(QString Backend READ backend)                 // the keyboard plugin's: led-rgb | hp-zoned | hp-rgbzones | led-mono | openrgb | ""
    Q_PROPERTY(QString Name READ name)
    Q_PROPERTY(QString Driver READ driver)
    Q_PROPERTY(int Zones READ zones)
    // (API 6) A colour per zone, on an RGB light with more than one; both empty elsewhere
    Q_PROPERTY(QStringList ZoneNames READ zoneNames)         // left | wasd | center | right | ...: the order of the colours; "" unknown
    Q_PROPERTY(QStringList ZoneColors READ zoneColors)       // "#RRGGBB" each; empty: every zone has Color
    Q_PROPERTY(QVariantMap Dmi READ dmi)                     // vendor, product, family, board
    Q_PROPERTY(QString Kernel READ kernel)
    Q_PROPERTY(QStringList Notes READ notes)                 // legion-usb | rog-usb | openrgb-down | hp-none | no-plugin
    Q_PROPERTY(bool Rgb READ rgb)
    Q_PROPERTY(bool HasBrightness READ hasBrightness)
    Q_PROPERTY(bool EffectsAllowed READ effectsAllowed)      // software effects (only where tested)
    Q_PROPERTY(bool Tested READ tested)
    Q_PROPERTY(bool Writable READ writable)                  // write permission
    // (API 3) Why the light can't be changed now and what fixes it: code, reason, command, action (as Fans.WriteBlocked)
    Q_PROPERTY(QVariantMap WriteBlocked READ writeBlocked)
    Q_PROPERTY(QString RuleAt READ ruleAt)                   // the permission rule: etc | lib | ""
    Q_PROPERTY(bool RuleLegacy READ ruleLegacy)              // an older, less strict rule is installed
    Q_PROPERTY(bool RuleOld READ ruleOld)                    // always false since API 2 (was: the rule had Ccenter's name)
    Q_PROPERTY(bool PermBusy READ permBusy)                  // granting / removing the permission
    Q_PROPERTY(QString Error READ error)
    Q_PROPERTY(int MaxBrightness READ maxBrightness)
    Q_PROPERTY(int Brightness READ brightness)
    Q_PROPERTY(int BrightnessPercent READ brightnessPercent) // (API 3) the same as SetBrightness takes it, 0..100
    Q_PROPERTY(QString Color READ color)                     // the chosen colour, "#RRGGBB"
    Q_PROPERTY(DoubleList ColorF READ colorF)                // the same unrounded: r, g, b 0..1 (the UI's colour wheel)
    Q_PROPERTY(bool ColorKnown READ colorKnown)              // (API 7) false: the light's can't be read, none chosen yet
    Q_PROPERTY(QString Effect READ effect)                   // static | breathing | cycle
    Q_PROPERTY(QString Source READ source)                   // single | multi | theme
    Q_PROPERTY(QStringList Colors READ colors)               // the colour list ("#rrggbb", 1..6)
    Q_PROPERTY(double Speed READ speed)                      // 0..1
    Q_PROPERTY(double Period READ period)                    // seconds per breath / colour
    Q_PROPERTY(double MinLevel READ minLevel)
    Q_PROPERTY(double MaxLevel READ maxLevel)
    Q_PROPERTY(int ThemeCount READ themeCount)
    Q_PROPERTY(QStringList ThemeColors READ themeColors)     // the desktop theme's as an effect uses them; empty: none were given
    Q_PROPERTY(bool EffectActive READ effectActive)
    Q_PROPERTY(bool Paused READ paused)
    Q_PROPERTY(int CycleIndex READ cycleIndex)               // the colour the effect shows now (the UI highlights it)
    // Texts the UI shows, in the UI language
    Q_PROPERTY(QString KindText READ kindText)               // "RGB, single zone", ...
    Q_PROPERTY(QString SupportText READ supportText)         // "full (tested)", ...
    Q_PROPERTY(QString NoPermissionText READ noPermissionText)
    Q_PROPERTY(QStringList NoteTexts READ noteTexts)         // one per Notes entry

public:
    static constexpr const char *path = "/solwind/Keyboard";
    KeyboardApi(KeyboardController &kbd, const I18n &i18n, ClientHints &clients, QObject *parent = nullptr);

    bool available() const;
    bool ready() const;
    QString backend() const;
    QString name() const;
    QString driver() const;
    int zones() const;
    QStringList zoneNames() const;
    QStringList zoneColors() const;
    QVariantMap dmi() const;
    QString kernel() const;
    QStringList notes() const;
    bool rgb() const;
    bool colorKnown() const;
    bool hasBrightness() const;
    bool effectsAllowed() const;
    bool tested() const;
    bool writable() const;
    QVariantMap writeBlocked() const;
    QString ruleAt() const;
    bool ruleLegacy() const;
    bool ruleOld() const;
    bool permBusy() const;
    QString error() const;
    int maxBrightness() const;
    int brightness() const;
    int brightnessPercent() const;
    QString color() const;
    DoubleList colorF() const;
    QString effect() const;
    QString source() const;
    QStringList colors() const;
    double speed() const;
    double period() const;
    double minLevel() const;
    double maxLevel() const;
    int themeCount() const;
    QStringList themeColors() const;
    bool effectActive() const;
    bool paused() const;
    int cycleIndex() const;
    QString kindText() const;
    QString supportText() const;
    QString noPermissionText() const;
    QStringList noteTexts() const;

public slots:
    Q_SCRIPTABLE void Refresh();                             // detection again (the Keyboard page opened, ...)
    Q_SCRIPTABLE QString StatusText() const;                 // `solwind kbd`
    Q_SCRIPTABLE QString InfoText() const;                   // `solwind kbd info`
    Q_SCRIPTABLE QString DetectionText() const;              // the last detection's lines
    Q_SCRIPTABLE QString SetColor(const QString &hex);       // "#rrggbb" or "rrggbb"; on every zone
    // (API 6) One colour per zone, as many as ZoneNames and in that order; SetColor makes them one colour again
    Q_SCRIPTABLE QString SetZoneColors(const QStringList &colors);
    Q_SCRIPTABLE QString SetBrightness(int percent);         // 0..100 (clamped)
    Q_SCRIPTABLE QString SetEffect(const QString &name);     // static | breathing | cycle
    Q_SCRIPTABLE QString SetSource(const QString &name);     // single | multi | theme
    Q_SCRIPTABLE QString SetSpeed(int percent);              // 0..100 (clamped)
    // (API 4) The desktop theme's colours, 1..32 "#rrggbb" or "rrggbb", the main one first: whoever has them gives them
    // whenever they change. Kept; used while Source is "theme"
    Q_SCRIPTABLE QString SetThemeColors(const QStringList &colors);
    Q_SCRIPTABLE QString SetThemeCount(int n);               // 3..6 (clamped): how many of them an effect uses
    Q_SCRIPTABLE QString SetRange(int low, int high);        // breathing levels, percent
    Q_SCRIPTABLE void SetColors(const QStringList &colors);  // 1..6 colours "#rrggbb"
    // The same for a UI's colour wheel and sliders, without rounding to percent or 8 bits; no answer text
    Q_SCRIPTABLE void SetColorF(double r, double g, double b);   // 0..1 each
    Q_SCRIPTABLE void SetBrightnessRaw(double level);            // in the light's own steps, 0..MaxBrightness
    Q_SCRIPTABLE void SetSpeedF(double v);                       // 0..1
    Q_SCRIPTABLE void SetRangeF(double low, double high);        // 0..1 each
    Q_SCRIPTABLE void GrantPermission();                     // the admin password dialog (pkexec); PermBusy until it is over
    Q_SCRIPTABLE void RevokePermission();

private:
    bool changeRefused();
    void refuseBlocked();
    QString codeOfLack() const;
    // What a change of the light needs; missing: refused, saying which, and true
    bool lacksLight(bool has, const QString &why);
    bool lacksEffects();
    bool lacksPermission();
    bool permissionBusy();
    QString usage(const QString &msg);
    QString failed(const QString &msg, const QString &code);

    KeyboardController &m_kbd;
    const I18n &m_i18n;
    ClientHints &m_clients;                              // refuses and keeps why
};
