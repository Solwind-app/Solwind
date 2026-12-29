#include "KeyboardText.h"

#include "I18n.h"
#include "JsCompat.h"
#include "KeyboardController.h"

using namespace Qt::StringLiterals;

namespace kbdtext {

QString kind(const KeyboardController &k, const I18n &i18n)
{
    if (k.rgb() && k.zones().size() > 1)
        return i18n.t(k.zoneColors().isEmpty() ? u"RGB, %1 zones (same color on all)"_s : u"RGB, %1 zones (a color each)"_s)
            .arg(k.zones().size());
    if (k.backend() == u"led-rgb"_s) return i18n.t(u"RGB, single zone"_s);
    if (k.rgb()) return i18n.t(u"RGB, one color on the whole keyboard"_s);
    return i18n.t(u"single color, %1 brightness levels"_s).arg(k.maxBrightness());
}

// A zone by its name, or by its number where the name isn't known
static QString zoneLabel(const QStringList &names, qsizetype i)
{
    return names[i].isEmpty() ? QString::number(i + 1) : names[i];
}

QString zoneList(const KeyboardController &k)
{
    const QStringList names = k.zoneNames();
    QStringList l;
    for (qsizetype i = 0; i < names.size(); ++i) l << zoneLabel(names, i);
    return l.join(u", "_s);
}

QString zoneColors(const KeyboardController &k, const I18n &i18n)
{
    const QStringList names = k.zoneNames(), colors = k.zoneColors();
    QStringList l;
    for (qsizetype i = 0; i < colors.size(); ++i) l << zoneLabel(names, i) + u' ' + colors[i];
    return i18n.t(u"Zone colors: %1"_s).arg(l.join(u" · "_s));
}

// Detection report (solwind kbd info): what was found, step by step, for bug reports
QString info(const KeyboardController &k, const I18n &i18n)
{
    QStringList laptop;
    const QStringList dmi = k.dmi();
    for (const QString &x : { dmi[0], dmi[1] }) if (!x.isEmpty()) laptop << x;
    const QString perm = !k.available() ? u"-"_s
                       : k.writable() ? i18n.t(u"yes"_s) + (k.ruleLegacy() ? u" ("_s + i18n.t(u"old, less strict rule"_s) + u")"_s : QString())
                       : i18n.t(u"no"_s);
    QStringList lines{
        i18n.t(u"Laptop: %1"_s).arg(laptop.isEmpty() ? u"?"_s : laptop.join(u" · "_s)) + (dmi[3].isEmpty() ? QString() : u" ("_s + dmi[3] + u")"_s),
        i18n.t(u"Kernel: %1"_s).arg(k.kernel().isEmpty() ? u"?"_s : k.kernel()),
        i18n.t(u"Driver: %1"_s).arg(k.driver().isEmpty() ? u"-"_s : k.driver()),
        i18n.t(u"Light: %1"_s).arg(k.available() ? k.name() + u" ("_s + kind(k, i18n) + u")"_s : i18n.t(u"none found"_s)),
        i18n.t(u"Permission: %1"_s).arg(perm),
        i18n.t(u"Support: %1"_s).arg(support(k, i18n)),
    };
    if (!k.zoneNames().isEmpty()) lines.insert(4, i18n.t(u"Zones, in the order of solwind kbd zones: %1"_s).arg(zoneList(k)));
    for (const QString &n : k.notes()) lines << u"- "_s + note(k, n, i18n);
    return lines.join(u'\n');
}

QString support(const KeyboardController &k, const I18n &i18n)
{
    if (!k.available()) return i18n.t(u"not supported"_s);
    if (k.tested()) return i18n.t(u"full (tested)"_s);
    if (k.rgb() && !k.hasBrightness()) return i18n.t(u"color only (not tested on this model)"_s);
    if (k.rgb()) return i18n.t(u"color and brightness (not tested on this model)"_s);
    return i18n.t(u"brightness only"_s);
}

QString note(const KeyboardController &k, const QString &n, const I18n &i18n)
{
    if (n == u"legion-usb"_s)
        return i18n.t(u"This Lenovo has a USB RGB keyboard controller (ITE). Its colors are not exposed by the kernel; tools like L5P-Keyboard-RGB or OpenRGB control it."_s);
    if (n == u"rog-usb"_s)
        return i18n.t(u"This ASUS has an Aura (N-KEY) USB keyboard. Its colors are controlled by asusctl, not through the kernel light."_s);
    if (n == u"openrgb-down"_s)
        return i18n.t(u"OpenRGB's server doesn't answer. Start it yourself (openrgb --server, or OpenRGB's own autostart with its SDK server on); Solwind finds it within half a minute."_s);
    if (n == u"no-plugin"_s)
        return i18n.t(u"Found the keyboard light %1 (driver %2), but no installed plugin supports it."_s)
            .arg(k.unsupportedName(), k.unsupportedDriver().isEmpty() ? u"?"_s : k.unsupportedDriver());
    if (n == u"hp-none"_s)
        return i18n.t(u"No HP keyboard light found. If this laptop has an RGB keyboard: the official kernel doesn't support HP keyboard lights yet, they need the extra hp-wmi-fan-and-backlight-control module (see the README). White (single-color) backlights and per-key RGB keyboards aren't supported by it either; their light only changes with the Fn key."_s);
    return n;
}

QString noPermission(const I18n &i18n)
{
    return i18n.t(u"Solwind has no permission to write the keyboard light. To give it: solwind kbd allow"_s);
}

QString status(const KeyboardController &k, const I18n &i18n)
{
    // (a light no installed plugin takes: say which)
    if (!k.available()) return k.notes().contains(u"no-plugin"_s) ? note(k, u"no-plugin"_s, i18n) : i18n.t(u"No keyboard light found"_s);
    const QString src = k.source() == u"single"_s ? i18n.t(u"chosen color"_s)
                      : k.source() == u"multi"_s ? i18n.t(u"%1 colors"_s).arg(k.colors().size())
                      : k.source() == u"theme"_s ? (k.themeColors().isEmpty() ? i18n.t(u"theme, no colors yet"_s)
                                                                              : i18n.t(u"theme, %1 colors"_s).arg(k.themeColors().size()))
                                               : u"undefined"_s;   // (src[source] of an unknown source)
    const QString fx = !k.effectsAllowed() ? i18n.t(u"static"_s)
        : k.effect() == u"breathing"_s
            ? i18n.t(u"breathing (%1, %2 s, %3%–%4%)"_s).arg(src, i18n.num(k.period(), 1))
                  .arg(Qml::number(js::round(k.minLevel() * 100)), Qml::number(js::round(k.maxLevel() * 100)))
        : k.effect() == u"cycle"_s ? i18n.t(u"color cycle (%1, %2 s per color)"_s).arg(src, i18n.num(k.period(), 1))
                                 : i18n.t(u"static"_s);
    return i18n.t(u"Keyboard light: %1"_s).arg(k.name()) + u" ("_s + kind(k, i18n) + u")"_s
        + u"\n"_s + i18n.t(u"Color: %1"_s).arg(!k.rgb() ? u"-"_s : k.colorKnown() ? Qml::hex(k.color()) : i18n.t(u"unknown"_s))
        + (k.zoneColors().isEmpty() ? QString() : u"\n"_s + zoneColors(k, i18n))
        + (k.hasBrightness() ? u"\n"_s + i18n.t(u"Brightness: %1%"_s).arg(Qml::number(js::round(k.brightness() * 100.0 / k.maxBrightness()))) : QString())
        + u"\n"_s + i18n.t(u"Effect: %1"_s).arg(fx)
        + (k.writable() ? QString() : u"\n"_s + noPermission(i18n));
}

}
