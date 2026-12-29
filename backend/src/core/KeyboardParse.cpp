#include "KeyboardParse.h"

#include "JsCompat.h"

#include <QRegularExpression>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace {
struct Usb { QString vid, pid, name; };

// A zone light that says which one it is: "kbd_zoned_backlight-<zone>" (the kernel's, leds-class.rst) or
// "kbd_backlight-<zone>" (Casper's excalibur-wmi)
bool namedZone(const QString &function)
{
    return function.startsWith(u"kbd_zoned_backlight-"_s) || function.startsWith(u"kbd_backlight-"_s);
}

// tuxedo-drivers' three zone Clevo registers one LED name three times (clevo_leds.h), so the kernel appends _1 and _2;
// clevo_interfaces.h calls these zones left, center, right. Their place in that order, -1: not one of them
qsizetype clevoZone(const KbdLight &l)
{
    static const QStringList functions{ u"kbd_backlight"_s, u"kbd_backlight_1"_s, u"kbd_backlight_2"_s };
    return l.driver == u"tuxedo_keyboard"_s ? functions.indexOf(l.name.mid(l.name.lastIndexOf(u':') + 1)) : -1;
}

// Which part of the keyboard a zone light is, if its name says it: the named ones do, HP's numbers and Clevo's do by
// the driver's table (HP: WMI zone 0 right, 1 centre, 2 left, 3 WASD); "" otherwise
QString zoneName(const KbdLight &l)
{
    if (const qsizetype z = clevoZone(l); z >= 0) return QStringList{ u"left"_s, u"center"_s, u"right"_s }[z];
    const QString function = l.name.mid(l.name.lastIndexOf(u':') + 1);
    if (namedZone(function)) return function.mid(function.indexOf(u'-') + 1);
    if (l.driver != u"hp-wmi"_s) return {};
    static const QRegularExpression hp(u"\\A(?:kbd_backlight_zone|hp-wmi/rgb_zones/zone0)([0-3])\\z"_s);
    const QRegularExpressionMatch m = hp.match(function);
    const QStringList table{ u"right"_s, u"center"_s, u"left"_s, u"wasd"_s };
    return m.hasMatch() ? table[m.captured(1).toInt()] : QString();
}

// The order colours are given in: left to right when every zone's place is known, else as detection found them
// (excalibur's "corners" is no place from left to right: last)
void orderZones(const QList<KbdLight> &lights, KbdFound &r)
{
    static const QStringList leftToRight{ u"left"_s, u"wasd"_s, u"center"_s, u"middle"_s, u"right"_s, u"corners"_s };
    QStringList names;
    QList<qsizetype> order;
    for (const KbdLight &l : lights) {
        order << names.size();
        names << zoneName(l);
    }
    if (std::all_of(names.begin(), names.end(), [](const QString &n) { return leftToRight.contains(n); }))
        std::stable_sort(order.begin(), order.end(), [&](qsizetype a, qsizetype b) {
            return leftToRight.indexOf(names[a]) < leftToRight.indexOf(names[b]);
        });
    r.zonePlace.resize(order.size());
    for (qsizetype place = 0; place < order.size(); ++place) {
        r.zoneNames << names[order[place]];
        r.zonePlace[order[place]] = place;
    }
}
}

KbdCandidates KeyboardParse::candidates(const QString &text)
{
    QList<KbdLight> leds, rgbZones;
    QHash<QString, std::pair<bool, qsizetype>> byName;     // name -> (rgb_zones?, index): the latest with that name
    for (const QString &line : text.split(u'\n')) {
        const QStringList p = line.split(u'|');
        const QString k = p[0];
        if ((k == u"led"_s || k == u"zone"_s) && p.size() >= 4) {
            KbdLight l{ p[1], p[2], p.mid(3).join(u'|'), {}, {}, {} };
            QList<KbdLight> &list = k == u"led"_s ? leds : rgbZones;
            list << l;
            byName.insert(p[1], { k == u"zone"_s, list.size() - 1 });
        } else if ((k == u"v"_s || k == u"w"_s || k == u"x"_s) && p.size() >= 2 && byName.contains(p[1])) {
            const auto [zone, i] = byName.value(p[1]);
            KbdLight &l = zone ? rgbZones[i] : leds[i];
            // (a line without a file name: a key nobody reads)
            const QString file = p.size() >= 3 ? p[2] : u"undefined"_s;
            if (k == u"v"_s) l.v.insert(file, p.mid(3).join(u'|'));
            else (k == u"w"_s ? l.w : l.x).insert(file);
        }
    }
    // Numbered zone lights of one driver are one keyboard too, never a single light (that would write one zone only)
    KbdCandidates c;
    c.leds = leds;
    c.rgbZones = rgbZones;
    // (by the function part of the name, after its last ':' - the kernel's devicename:color:function)
    const auto function = [](const QString &name) { return name.mid(name.lastIndexOf(u':') + 1); };
    static const QRegularExpression numberedRe(u"\\Akbd_backlight_zone[0-9]+\\z"_s);
    QList<KbdLight> numbered, named, clevo;
    for (const KbdLight &l : leds) {
        if (numberedRe.match(function(l.name)).hasMatch()) numbered << l;
        if (namedZone(function(l.name))) named << l;
        if (clevoZone(l) >= 0) clevo << l;
    }
    if (clevo.size() < 2) clevo.clear();                  // (one of them alone: the one zone keyboard)
    const bool oneDriver = std::all_of(numbered.begin(), numbered.end(), [&](const KbdLight &l) { return l.driver == numbered[0].driver; });
    c.zoned = !named.isEmpty() ? named : !numbered.isEmpty() && oneDriver ? numbered : clevo;
    auto inZoned = [&](const KbdLight &l) {
        // (the same entry, not just the same name)
        return std::any_of(c.zoned.begin(), c.zoned.end(), [&](const KbdLight &z) { return z.path == l.path && z.name == l.name && z.v == l.v; });
    };
    for (const KbdLight &l : leds) if (function(l.name) == u"kbd_backlight"_s && !inZoned(l)) { c.single = l; break; }
    if (!c.single)
        for (const KbdLight &l : leds) if (function(l.name).startsWith(u"kbd_backlight_"_s) && !inZoned(l)) { c.single = l; break; }
    return c;
}

KbdFound KeyboardParse::parse(const QString &text, const QString &prevVendor, const QList<const KeyboardPlugin *> &plugins)
{
    KbdFound r;
    QList<Usb> usb;
    QString rule, ruleLib;
    bool libLegacy = false;
    for (const QString &line : text.split(u'\n')) {
        const QStringList p = line.split(u'|');
        const QString k = p[0];
        auto at = [&](qsizetype i) { return i < p.size() ? p[i] : QString(); };
        if (k == u"dmi"_s && p.size() >= 6) r.dmi = QStringList{ p[1], p[2], p[4], p[5] };
        else if (k == u"kernel"_s) r.kernel = at(1);
        else if (k == u"usb"_s) {
            usb.append({ at(1), at(2), at(3) });
        } else if (k == u"rule"_s && at(1) == u"etc"_s) {
            if (rule.isEmpty()) rule = at(2) == u"legacy"_s ? u"etc-legacy"_s : u"etc"_s;
        } else if (k == u"rule"_s && at(1) == u"lib"_s) {
            ruleLib = u"lib"_s;
            if (at(2) == u"legacy"_s) libLegacy = true;
        }
    }
    r.ruleAt = rule.startsWith(u"etc"_s) ? u"etc"_s : ruleLib;
    r.ruleLegacy = rule == u"etc-legacy"_s || libLegacy;
    const KbdCandidates c = candidates(text);

    QList<KbdLight> use;
    for (const KeyboardPlugin *pl : plugins) {
        use = pl->match(c);
        if (!use.isEmpty()) { r.plugin = pl; break; }
    }
    for (const KbdLight &l : use) r.zones << l.path;
    orderZones(use, r);
    if (!use.isEmpty() && !c.rgbZones.isEmpty() && use[0].path == c.rgbZones[0].path) r.name = u"hp-wmi rgb_zones ×%1"_s.arg(use.size());
    else if (use.size() > 1) {
        static const QRegularExpression suffix(u"(-[^-]*|_zone[0-9]+)\\z"_s);
        QString n = use[0].name;
        const QRegularExpressionMatch m = suffix.match(n);
        if (m.hasMatch()) n.remove(m.capturedStart(), m.capturedLength());
        r.name = n + u" ×%1"_s.arg(use.size());
    } else r.name = use.isEmpty() ? QString() : use[0].name;
    r.driver = use.isEmpty() ? QString() : use[0].driver;
    r.writable = r.plugin && r.plugin->writable(use);
    if (!use.isEmpty()) {
        const KbdLight &first = use[0];
        const double mb = js::parseInt(first.v.value(u"max_brightness"_s));
        r.maxBrightness = mb == 0 || std::isnan(mb) ? 255 : int(mb);
        if (!r.plugin->hasBrightness()) r.brightness = r.maxBrightness;   // (no brightness: always full)
        else {
            const double b = js::parseInt(first.v.value(u"brightness"_s));
            r.brightness = b == 0 || std::isnan(b) ? 0 : int(b);
        }
        r.format = r.plugin->format(first);
        r.shownColor = r.plugin->shownColor(first, r.format);
    }

    // Findings worth explaining (RGB the kernel doesn't expose)
    const QString vendor = (r.dmi ? r.dmi->at(0) : prevVendor).toLower();
    static const QRegularExpression c9(u"\\Ac9"_s, QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression nkey(u"n-key"_s, QRegularExpression::CaseInsensitiveOption);
    const QString id = r.plugin ? r.plugin->id() : QString();
    if (vendor.contains(u"lenovo"_s) && std::any_of(usb.begin(), usb.end(), [](const Usb &u) { return u.vid == u"048d"_s && c9.match(u.pid).hasMatch(); }))
        r.notes << u"legion-usb"_s;
    if (vendor.contains(u"asus"_s)
        && std::any_of(usb.begin(), usb.end(), [](const Usb &u) { return u.vid == u"0b05"_s && nkey.match(u.name).hasMatch(); }))
        r.notes << u"rog-usb"_s;
    if (id.isEmpty())
        for (const KeyboardPlugin *pl : plugins) if (const QString n = pl->externalNote(); !n.isEmpty()) r.notes << n;
    // A light is there, but no installed plugin takes it (since 1.0: plugins are installed one by one). Otherwise, on an
    // HP without any light: the extra module is missing.
    const std::optional<KbdLight> found = c.single ? c.single
                                        : !c.zoned.isEmpty() ? std::optional<KbdLight>(c.zoned[0])
                                        : !c.rgbZones.isEmpty() ? std::optional<KbdLight>(c.rgbZones[0]) : std::nullopt;
    if (id.isEmpty() && found) {
        r.notes << u"no-plugin"_s;
        r.unsupportedName = found->name;
        r.unsupportedDriver = found->driver;
    } else if ((vendor == u"hp"_s || vendor.contains(u"hewlett"_s)) && id.isEmpty()) {
        r.notes << u"hp-none"_s;
    }
    return r;
}
