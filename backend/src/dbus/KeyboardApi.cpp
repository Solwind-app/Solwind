#include "KeyboardApi.h"

#include "ClientHints.h"

#include "core/I18n.h"
#include "core/JsCompat.h"
#include "core/KeyboardController.h"
#include "core/KeyboardText.h"
#include "core/Settings.h"
#include "core/WriteBlocked.h"

#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace {
const QString notRgb = u"This keyboard light is not RGB"_s;
const QString noBrightness = u"This keyboard light has no brightness setting (color only)"_s;
// "#rrggbb" of "#rrggbb" or "rrggbb" (a shell takes a bare # for a comment); "" if it is neither
QString colorOf(const QString &hex)
{
    static const QRegularExpression re(u"\\A#?[0-9a-fA-F]{6}\\z"_s);
    return !re.match(hex).hasMatch() ? QString() : hex.startsWith(u'#') ? hex : u'#' + hex;
}
QStringList hexes(const QList<QColor> &l)
{
    QStringList out;
    for (const QColor &c : l) out << Qml::hex(c);
    return out;
}
} // namespace

KeyboardApi::KeyboardApi(KeyboardController &kbd, const I18n &i18n, ClientHints &clients, QObject *parent)
    : QObject(parent), m_kbd(kbd), m_i18n(i18n), m_clients(clients)
{
}

bool KeyboardApi::available() const { return m_kbd.available(); }
bool KeyboardApi::ready() const { return m_kbd.ready(); }
QString KeyboardApi::backend() const { return m_kbd.backend(); }
QString KeyboardApi::name() const { return m_kbd.name(); }
QString KeyboardApi::driver() const { return m_kbd.driver(); }
int KeyboardApi::zones() const { return int(m_kbd.zones().size()); }
QStringList KeyboardApi::zoneNames() const { return m_kbd.zoneNames(); }
QStringList KeyboardApi::zoneColors() const { return m_kbd.zoneColors(); }
QVariantMap KeyboardApi::dmi() const
{
    const QStringList d = m_kbd.dmi();
    return { { u"vendor"_s, d.value(0) }, { u"product"_s, d.value(1) }, { u"family"_s, d.value(2) }, { u"board"_s, d.value(3) } };
}
QString KeyboardApi::kernel() const { return m_kbd.kernel(); }
QStringList KeyboardApi::notes() const { return m_kbd.notes(); }
bool KeyboardApi::rgb() const { return m_kbd.rgb(); }
bool KeyboardApi::hasBrightness() const { return m_kbd.hasBrightness(); }
bool KeyboardApi::effectsAllowed() const { return m_kbd.effectsAllowed(); }
bool KeyboardApi::tested() const { return m_kbd.tested(); }
bool KeyboardApi::writable() const { return m_kbd.writable(); }
QVariantMap KeyboardApi::writeBlocked() const { return ::writeBlocked(m_kbd, m_i18n).map(); }
QString KeyboardApi::ruleAt() const { return m_kbd.ruleAt(); }
bool KeyboardApi::ruleLegacy() const { return m_kbd.ruleLegacy(); }
bool KeyboardApi::ruleOld() const { return false; }
bool KeyboardApi::permBusy() const { return m_kbd.permBusy(); }
QString KeyboardApi::error() const { return m_kbd.error(); }
int KeyboardApi::maxBrightness() const { return m_kbd.maxBrightness(); }
int KeyboardApi::brightness() const { return m_kbd.brightness(); }
int KeyboardApi::brightnessPercent() const
{
    return m_kbd.maxBrightness() > 0 ? qBound(0, qRound(m_kbd.brightness() * 100.0 / m_kbd.maxBrightness()), 100) : 0;
}
QString KeyboardApi::color() const { return Qml::hex(m_kbd.color()); }
bool KeyboardApi::colorKnown() const { return m_kbd.colorKnown(); }
DoubleList KeyboardApi::colorF() const
{
    const QColor c = m_kbd.color();
    return { double(c.redF()), double(c.greenF()), double(c.blueF()) };
}
QString KeyboardApi::effect() const { return m_kbd.effect(); }
QString KeyboardApi::source() const { return m_kbd.source(); }
QStringList KeyboardApi::colors() const { return m_kbd.colors(); }
double KeyboardApi::speed() const { return m_kbd.speed(); }
double KeyboardApi::period() const { return m_kbd.period(); }
double KeyboardApi::minLevel() const { return m_kbd.minLevel(); }
double KeyboardApi::maxLevel() const { return m_kbd.maxLevel(); }
int KeyboardApi::themeCount() const { return m_kbd.themeCount(); }
QStringList KeyboardApi::themeColors() const { return hexes(m_kbd.themeColors()); }
bool KeyboardApi::effectActive() const { return m_kbd.effectActive(); }
bool KeyboardApi::paused() const { return m_kbd.paused(); }
int KeyboardApi::cycleIndex() const { return m_kbd.cycleIndex(); }
QString KeyboardApi::kindText() const { return kbdtext::kind(m_kbd, m_i18n); }
QString KeyboardApi::supportText() const { return kbdtext::support(m_kbd, m_i18n); }
QString KeyboardApi::noPermissionText() const { return kbdtext::noPermission(m_i18n); }
QStringList KeyboardApi::noteTexts() const
{
    QStringList out;
    for (const QString &n : m_kbd.notes()) out << kbdtext::note(m_kbd, n, m_i18n);
    return out;
}

// Changes are refused once quitting has begun
bool KeyboardApi::changeRefused()
{
    if (!m_kbd.quitting()) return false;
    refuseBlocked();                                      // "quitting"
    return true;
}
// What WriteBlocked says is what the call gets
void KeyboardApi::refuseBlocked()
{
    const WriteBlock b = ::writeBlocked(m_kbd, m_i18n);
    failed(b.reason, b.code);
}
// Something this light can't do: without a light, why there is none, as WriteBlocked says it
QString KeyboardApi::codeOfLack() const
{
    return m_kbd.available() ? QString(DBusUtil::codeUnsupported) : ::writeBlocked(m_kbd, m_i18n).code;
}
bool KeyboardApi::lacksLight(bool has, const QString &why)
{
    if (m_kbd.available() && has) return false;
    failed(m_i18n.t(m_kbd.available() ? why : u"No keyboard light found"_s), codeOfLack());
    return true;
}
bool KeyboardApi::lacksEffects()
{
    if (m_kbd.effectsAllowed()) return false;
    failed(m_i18n.t(u"Effects are not available for this keyboard"_s), codeOfLack());
    return true;
}
bool KeyboardApi::lacksPermission()
{
    if (m_kbd.writable()) return false;
    const QString code = ::writeBlocked(m_kbd, m_i18n).code;   // "no-permission", "busy" while it is being given
    m_kbd.refresh();                                      // (it may have been granted meanwhile)
    failed(kbdtext::noPermission(m_i18n), code);
    return true;
}
QString KeyboardApi::usage(const QString &msg) { if (calledFromDBus()) sendErrorReply(QString(DBusUtil::errUsage), msg); return QString(); }
QString KeyboardApi::failed(const QString &msg, const QString &code) { m_clients.refuse(*this, msg, code); return QString(); }

void KeyboardApi::Refresh() { m_kbd.refresh(); }
QString KeyboardApi::StatusText() const { return kbdtext::status(m_kbd, m_i18n); }
QString KeyboardApi::InfoText() const { return kbdtext::info(m_kbd, m_i18n); }
QString KeyboardApi::DetectionText() const { return m_kbd.detectionText(); }

QString KeyboardApi::SetColor(const QString &hex)
{
    if (changeRefused()) return QString();
    if (lacksLight(m_kbd.rgb(), notRgb)) return QString();
    const QString color = colorOf(hex);
    if (color.isEmpty()) return usage(m_i18n.t(u"The color must look like #rrggbb (e.g. #ff0000)"_s));
    if (lacksPermission()) return QString();
    m_kbd.setColor(QColor::fromString(color));
    return m_i18n.t(u"Color: %1"_s).arg(Qml::hex(m_kbd.color()));
}

QString KeyboardApi::SetZoneColors(const QStringList &colors)
{
    if (changeRefused()) return QString();
    if (lacksLight(m_kbd.rgb(), notRgb)) return QString();
    const qsizetype zones = m_kbd.zoneNames().size();
    if (zones == 0)
        return failed(m_i18n.t(u"This keyboard light has one color for the whole keyboard"_s), QString(DBusUtil::codeUnsupported));
    QStringList chosen;
    for (const QString &c : colors) chosen << colorOf(c);
    if (chosen.size() != zones || chosen.contains(QString()))
        return usage(m_i18n.t(u"This keyboard has %1 zones: give %1 colors like #rrggbb, in this order: %2"_s)
                         .arg(zones).arg(kbdtext::zoneList(m_kbd)));
    if (lacksPermission()) return QString();
    m_kbd.setZoneColors(chosen);
    return kbdtext::zoneColors(m_kbd, m_i18n);
}

QString KeyboardApi::SetEffect(const QString &name)
{
    if (changeRefused()) return QString();
    if (!QStringList{ u"static"_s, u"breathing"_s, u"cycle"_s }.contains(name))
        return usage(m_i18n.t(u"Effect: %1"_s).arg(u"static | breathing | cycle"_s));
    if (lacksEffects()) return QString();
    if (lacksPermission()) return QString();
    m_kbd.setEffect(name);
    return m_i18n.t(u"Effect: %1"_s).arg(name);
}

QString KeyboardApi::SetSource(const QString &name)
{
    if (changeRefused()) return QString();
    if (!QStringList{ u"single"_s, u"multi"_s, u"theme"_s }.contains(name))
        return usage(m_i18n.t(u"Color source: single | multi | theme"_s));
    if (name == u"theme"_s && m_kbd.themeColors().isEmpty())
        return failed(m_i18n.t(u"There are no theme colors yet. Your desktop gives them with: solwind kbd theme <#rrggbb> ... (docs/THEMES.md)"_s),
                      QString(DBusUtil::codeNoColors));
    if (!m_kbd.setSource(name))
        return failed(m_i18n.t(u"A color cycle needs several colors: multi | theme"_s), QString(DBusUtil::codeNoColors));
    return m_i18n.t(u"Color source: %1"_s).arg(name);
}

QString KeyboardApi::SetSpeed(int percent)
{
    if (changeRefused()) return QString();
    if (lacksEffects()) return QString();
    m_kbd.setSpeed(qBound(0, percent, 100) / 100.0);
    return m_i18n.t(u"Speed: %1% (%2 s per breath / color)"_s)
        .arg(Qml::number(js::round(m_kbd.speed() * 100)), m_i18n.num(m_kbd.period(), 1));
}

// Also without a light, or one that isn't RGB: a color system's hook runs whenever the theme changes, and the colours are
// there when they are wanted
QString KeyboardApi::SetThemeColors(const QStringList &colors)
{
    if (changeRefused()) return QString();
    QStringList theme;
    for (const QString &c : colors) theme << colorOf(c);
    if (theme.isEmpty() || theme.size() > KbdSettings::maxTheme || theme.contains(QString()))
        return usage(m_i18n.t(u"Theme colors: 1 to %1, like #rrggbb, the main one first"_s).arg(KbdSettings::maxTheme));
    m_kbd.setTheme(theme);
    return m_i18n.t(u"Theme colors: %1"_s).arg(hexes(m_kbd.themeColors()).join(u' '));
}

QString KeyboardApi::SetThemeCount(int n)
{
    if (changeRefused()) return QString();
    if (lacksEffects()) return QString();
    m_kbd.setThemeCount(n);
    return m_i18n.t(u"Number of theme colors: %1 (%2)"_s).arg(QString::number(m_kbd.themeCount()), hexes(m_kbd.themeColors()).join(u' '));
}

QString KeyboardApi::SetRange(int low, int high)
{
    if (changeRefused()) return QString();
    if (lacksEffects()) return QString();
    m_kbd.setRange(low / 100.0, high / 100.0);
    return m_i18n.t(u"Breathing range: %1% – %2%"_s)
        .arg(Qml::number(js::round(m_kbd.minLevel() * 100)), Qml::number(js::round(m_kbd.maxLevel() * 100)));
}

QString KeyboardApi::SetBrightness(int percent)
{
    if (changeRefused()) return QString();
    if (lacksLight(m_kbd.hasBrightness(), noBrightness)) return QString();
    if (lacksPermission()) return QString();
    const int p = qBound(0, percent, 100);
    m_kbd.setBrightness(double(p) * m_kbd.maxBrightness() / 100);
    return m_i18n.t(u"Brightness: %1%"_s).arg(p);
}

// The colour list (the UI's colour editor): 1..6 colours "#rrggbb" (a wrong colour here would
// break the effect, so it is checked)
void KeyboardApi::SetColors(const QStringList &colors)
{
    if (changeRefused()) return;
    static const QRegularExpression re(u"\\A#[0-9a-fA-F]{6}\\z"_s);
    if (colors.isEmpty() || colors.size() > 6) return void(usage(u"1 to 6 colors"_s));
    for (const QString &c : colors) if (!re.match(c).hasMatch()) return void(usage(u"not a color #rrggbb: "_s + c));
    if (lacksEffects()) return;
    m_kbd.setColors(colors);
}

// (NaN and infinities can come over D-Bus; the UI never sends them)
void KeyboardApi::SetColorF(double r, double g, double b)
{
    if (changeRefused()) return;
    if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) return void(usage(u"not a number"_s));
    if (lacksLight(m_kbd.rgb(), notRgb) || lacksPermission()) return;
    m_kbd.setColor(QColor::fromRgbF(float(qBound(0.0, r, 1.0)), float(qBound(0.0, g, 1.0)), float(qBound(0.0, b, 1.0))));
}

void KeyboardApi::SetBrightnessRaw(double level)
{
    if (changeRefused()) return;
    if (!std::isfinite(level)) return void(usage(u"not a number"_s));
    if (lacksLight(m_kbd.hasBrightness(), noBrightness) || lacksPermission()) return;
    m_kbd.setBrightness(level);
}

void KeyboardApi::SetSpeedF(double v)
{
    if (changeRefused()) return;
    if (!std::isfinite(v)) return void(usage(u"not a number"_s));
    if (lacksEffects()) return;
    m_kbd.setSpeed(v);
}

void KeyboardApi::SetRangeF(double low, double high)
{
    if (changeRefused()) return;
    if (!std::isfinite(low) || !std::isfinite(high)) return void(usage(u"not a number"_s));
    if (lacksEffects()) return;
    m_kbd.setRange(low, high);
}

bool KeyboardApi::permissionBusy()
{
    if (m_kbd.permBusy()) failed(m_i18n.t(u"The write permission is being changed"_s), QString(DBusUtil::codeBusy));
    return m_kbd.permBusy();
}
void KeyboardApi::GrantPermission()
{
    if (changeRefused() || permissionBusy()) return;
    if (!m_kbd.available()) {                             // (nothing the permission would be for)
        refuseBlocked();
        return;
    }
    m_kbd.grantPermission();
    // (it didn't start, from a source folder: said why)
    if (!m_kbd.permBusy()) failed(m_kbd.error(), QString(DBusUtil::codeUnsupported));
}
void KeyboardApi::RevokePermission() { if (!changeRefused() && !permissionBusy()) m_kbd.revokePermission(); }
