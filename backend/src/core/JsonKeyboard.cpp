// SAFETY: a keyboard plugin's file names a kind of light, never a path: what is written goes to the lights detection found.
#include "JsonKeyboard.h"

#include "JsCompat.h"
#include "fan/JsonRead.h"
#include "openrgb/OpenRgbKeyboard.h"

#include <QRegularExpression>

#include <algorithm>

using namespace Qt::StringLiterals;
using jsonread::Reader;

std::unique_ptr<KeyboardPlugin> parseKeyboard(const QJsonObject &part, QString *error)
{
    Reader r{ error };
    const QString w = u"keyboard"_s;
    const QJsonObject &k = part;
    const QString backend = r.str(k, u"backend"_s, w, true), lights = r.str(k, u"lights"_s, w, true);
    static const QRegularExpression backendRe(u"^[a-z0-9-]{1,32}$"_s);
    if (r.ok && !backendRe.match(backend).hasMatch()) r.fail(u"keyboard: \"backend\" may only have a-z, 0-9 and -"_s);
    if (lights == u"openrgb"_s) {
        r.only(k, { u"backend"_s, u"lights"_s }, w);
        return r.ok ? std::make_unique<OpenRgbKeyboard>(backend) : nullptr;
    }
    if (lights == u"rgbZones"_s) {
        r.only(k, { u"backend"_s, u"lights"_s, u"driver"_s }, w);
        const QString driver = r.str(k, u"driver"_s, w, true);
        return r.ok ? std::make_unique<RgbZonesKeyboard>(backend, driver) : nullptr;
    }
    r.only(k, { u"backend"_s, u"lights"_s, u"name"_s, u"driver"_s, u"rgb"_s, u"brightness"_s, u"tested"_s,
                u"effectsTested"_s, u"atStart"_s, u"colorFormat"_s }, w);
    JsonKeyboardSpec s;
    s.backend = backend;
    s.lights = lights;
    if (r.ok && s.lights != u"single"_s && s.lights != u"zoned"_s && s.lights != u"named"_s)
        r.fail(u"keyboard: \"lights\" must be single, zoned, named, rgbZones or openrgb"_s);
    s.name = r.str(k, u"name"_s, w, s.lights == u"named"_s);
    s.driver = r.str(k, u"driver"_s, w, false);
    s.rgb = r.boolean(k, u"rgb"_s, w, false);
    s.brightness = r.boolean(k, u"brightness"_s, w, true);
    if (r.ok && !s.rgb && !s.brightness) r.fail(u"keyboard: a light needs a colour (rgb) or a brightness"_s);
    s.tested = r.strings(k, u"tested"_s, w);
    s.effectsTested = r.strings(k, u"effectsTested"_s, w);
    const QString format = r.str(k, u"colorFormat"_s, w, false);
    s.asusMode = format == u"asus-mode"_s;
    if (r.ok && !format.isEmpty() && (!s.asusMode || !s.rgb || !s.effectsTested.isEmpty()))   // (effects write multi_intensity)
        r.fail(u"keyboard: \"colorFormat\" can only be asus-mode, with \"rgb\" and without \"effectsTested\""_s);
    const QString at = r.str(k, u"atStart"_s, w, false, u"never"_s);
    if (at == u"never"_s) s.atStart = KeyboardPlugin::AtStart::Never;
    else if (at == u"whenStaticAndOn"_s) s.atStart = KeyboardPlugin::AtStart::WhenStaticAndOn;
    else if (at == u"always"_s) s.atStart = KeyboardPlugin::AtStart::Always;
    else r.fail(u"keyboard: \"atStart\" must be never, whenStaticAndOn or always"_s);
    if (!r.ok) return nullptr;
    return std::make_unique<JsonKeyboard>(std::move(s));
}

QList<KbdLight> JsonKeyboard::match(const KbdCandidates &c) const
{
    const auto fits = [&](const KbdLight &l) {
        if (!m_spec.driver.isEmpty() && l.driver != m_spec.driver) return false;
        return multi() ? KbdCandidates::isRgb(l) : l.x.contains(m_spec.rgb ? colorFile() : u"brightness"_s);
    };
    if (m_spec.lights == u"single"_s) return c.single && fits(*c.single) ? QList<KbdLight>{ *c.single } : QList<KbdLight>();
    if (m_spec.lights == u"zoned"_s) {
        if (c.zoned.isEmpty() || !std::all_of(c.zoned.begin(), c.zoned.end(), fits)) return {};
        return c.zoned;
    }
    for (const KbdLight &l : c.leds) if (l.name == m_spec.name && fits(l)) return { l };
    return {};
}

bool JsonKeyboard::writable(const QList<KbdLight> &lights) const
{
    if (lights.isEmpty()) return false;
    return std::all_of(lights.begin(), lights.end(), [&](const KbdLight &l) {
        return (!m_spec.brightness || l.w.contains(u"brightness"_s)) && (!m_spec.rgb || l.w.contains(colorFile()));
    });
}

std::optional<QColor> JsonKeyboard::shownColor(const KbdLight &first, const KbdFormat &f) const
{
    return multi() ? kbd::multiColor(first, f) : std::nullopt;
}

QString JsonKeyboard::colorValue(const QColor &c, double level, const KbdFormat &f) const
{
    if (!m_spec.asusMode) return KeyboardPlugin::colorValue(c, level, f);
    // "cmd mode r g b speed" (asus-wmi.c kbd_rgb_mode_store): cmd 0 applies and never anything else (1 would also save it
    // to the BIOS), mode 0 is static, where speed does nothing
    return u"0 0 "_s + kbd::intensity(c, level, {}) + u" 0"_s;
}

QList<KbdLight> RgbZonesKeyboard::match(const KbdCandidates &c) const
{
    const bool mine = !c.rgbZones.isEmpty() && std::all_of(c.rgbZones.begin(), c.rgbZones.end(), [&](const KbdLight &l) {
        return l.driver == m_driver && KbdCandidates::isHex(l);
    });
    return mine ? c.rgbZones : QList<KbdLight>();
}

bool RgbZonesKeyboard::writable(const QList<KbdLight> &l) const
{
    return kbd::every(l, [](const KbdLight &x) { return x.w.contains(u"color"_s); });
}

std::optional<QColor> RgbZonesKeyboard::shownColor(const KbdLight &first, const KbdFormat &) const
{
    return QColor::fromString(u'#' + first.v.value(u"color"_s));   // (isHex: six hex digits)
}

QString RgbZonesKeyboard::colorValue(const QColor &c, double level, const KbdFormat &) const
{
    const auto at = [&](float x) { return js::max(0, js::min(1, x * level)); };
    return Qml::hex(Qml::rgba(at(c.redF()), at(c.greenF()), at(c.blueF()), 1)).mid(1);
}
