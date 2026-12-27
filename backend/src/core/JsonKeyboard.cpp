// SAFETY: a keyboard plugin's file names a kind of light, never a path: what is written goes to the lights detection found.
#include "JsonKeyboard.h"

#include "fan/JsonRead.h"

#include <QRegularExpression>

#include <algorithm>

using namespace Qt::StringLiterals;
using jsonread::Reader;

std::unique_ptr<KeyboardPlugin> parseKeyboard(const QJsonObject &part, QString *error)
{
    Reader r{ error };
    const QString w = u"keyboard"_s;
    const QJsonObject &k = part;
    r.only(k, { u"backend"_s, u"lights"_s, u"name"_s, u"driver"_s, u"rgb"_s, u"brightness"_s, u"tested"_s,
                u"effectsTested"_s, u"atStart"_s }, w);
    JsonKeyboardSpec s;
    s.backend = r.str(k, u"backend"_s, w, true);
    static const QRegularExpression backendRe(u"^[a-z0-9-]{1,32}$"_s);
    if (r.ok && !backendRe.match(s.backend).hasMatch()) r.fail(u"keyboard: \"backend\" may only have a-z, 0-9 and -"_s);
    s.lights = r.str(k, u"lights"_s, w, true);
    if (r.ok && s.lights != u"single"_s && s.lights != u"zoned"_s && s.lights != u"named"_s)
        r.fail(u"keyboard: \"lights\" must be single, zoned or named"_s);
    s.name = r.str(k, u"name"_s, w, s.lights == u"named"_s);
    s.driver = r.str(k, u"driver"_s, w, false);
    s.rgb = r.boolean(k, u"rgb"_s, w, false);
    s.brightness = r.boolean(k, u"brightness"_s, w, true);
    if (r.ok && !s.rgb && !s.brightness) r.fail(u"keyboard: a light needs a colour (rgb) or a brightness"_s);
    s.tested = r.strings(k, u"tested"_s, w);
    s.effectsTested = r.strings(k, u"effectsTested"_s, w);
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
        return m_spec.rgb ? KbdCandidates::isRgb(l) : l.x.contains(u"brightness"_s);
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
        return (!m_spec.brightness || l.w.contains(u"brightness"_s)) && (!m_spec.rgb || l.w.contains(u"multi_intensity"_s));
    });
}

std::optional<QColor> JsonKeyboard::shownColor(const KbdLight &first, const KbdFormat &f) const
{
    return m_spec.rgb ? kbd::multiColor(first, f) : std::nullopt;
}
