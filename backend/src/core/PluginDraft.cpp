// SAFETY: only reads /sys (through Paths, so the tests' fake one works the same).
#include "PluginDraft.h"

#include "JsonPlugin.h"
#include "KeyboardParse.h"
#include "KeyboardScan.h"
#include "plugins/Sysfs.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace {
// A JSON string, escaped
QString q(const QString &s)
{
    const QByteArray a = QJsonDocument(QJsonArray{ s }).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(a.mid(1, a.size() - 2));
}

QString clean(const QString &s, int max)
{
    QString out;
    for (const QChar c : s) {
        if (c.isLetterOrNumber() && c.unicode() < 128) out += c;
        else if ((c == u'-' || c == u'_') && !out.isEmpty()) out += c;
        if (out.size() >= max) break;
    }
    return out;
}

bool exists(const QString &dir, const QString &f) { return QFileInfo::exists(dir + u'/' + f); }
} // namespace

QStringList plugindraft::hwmonDirs(const Paths &paths)
{
    const QString base = paths.sys(u"/class/hwmon"_s);
    QStringList names = QDir(base).entryList({ u"hwmon*"_s }, QDir::Dirs | QDir::NoDotAndDotDot | QDir::System);
    std::sort(names.begin(), names.end(), [](const QString &a, const QString &b) { return a.mid(5).toInt() < b.mid(5).toInt(); });
    QStringList out;
    for (const QString &n : names) out << base + u'/' + n;
    return out;
}

namespace {
using Tr = std::function<QString(const QString &)>;

// How a driver's fans are set, as a draft says it
struct Way {
    int fans = 0;                          // fan 1 to this one
    QString mode;                          // the JSON's "mode"
    QString speedFile;                     // (%1: the fan's number)
    QStringList read, verify;
};

// pwm<N> with pwm<N>_enable: the kernel's usual way (sysfs-class-hwmon). nullopt: no such files, or not usable (noted)
std::optional<Way> pwmWay(const QString &dir, const QString &where, QStringList *notes, const Tr &t)
{
    static const QRegularExpression pwmRe(u"^pwm([1-9][0-9]?)$"_s);
    QList<int> pwm;
    for (const QString &f : QDir(dir).entryList(QDir::Files | QDir::System)) {
        const auto m = pwmRe.match(f);
        if (m.hasMatch()) pwm << m.captured(1).toInt();
    }
    if (pwm.isEmpty()) return std::nullopt;               // (no fan speed files: not a fan driver)
    std::sort(pwm.begin(), pwm.end());
    // The fans a plugin can name: pwm1, pwm2, ... without a gap (a per-fan mode file is pwm{n}_enable of fan n)
    int k = 0;
    while (k < pwm.size() && pwm[k] == k + 1) ++k;
    for (int i = k; i < pwm.size(); ++i)
        notes->append(t(u"%1: pwm%2 is left out (the fans must be pwm1, pwm2, ... without a gap)"_s).arg(where).arg(pwm[i]));
    int perFan = 0;
    while (perFan < k && exists(dir, u"pwm%1_enable"_s.arg(perFan + 1))) ++perFan;
    Way w;
    w.speedFile = u"pwm%1"_s;
    QString modeFile;
    if (perFan == k && k > 0 && (k == 1 || exists(dir, u"pwm2_enable"_s))) { w.fans = k; modeFile = k == 1 ? u"pwm1_enable"_s : u"pwm{n}_enable"_s; }
    else if (perFan >= 1 && std::none_of(pwm.begin() + 1, pwm.begin() + k, [&](int n) { return exists(dir, u"pwm%1_enable"_s.arg(n)); })) {
        w.fans = k;                                       // one mode file, pwm1_enable, for all of them
        modeFile = u"pwm1_enable"_s;
    } else if (perFan >= 1) {
        w.fans = perFan;
        for (int n = perFan + 1; n <= k; ++n)
            notes->append(t(u"%1: pwm%2 is left out (it has no mode file of its own, and the others do)"_s).arg(where).arg(n));
        modeFile = perFan == 1 ? u"pwm1_enable"_s : u"pwm{n}_enable"_s;
    }
    if (w.fans == 0) {
        notes->append(t(u"%1: no mode file (pwm<N>_enable): a plugin can't switch it between manual and automatic"_s).arg(where));
        return std::nullopt;
    }
    const bool shared = !modeFile.contains(u"{n}"_s);
    // The automatic value: what the mode files say now, if that is an automatic mode (2 and up) and the same for all
    QList<int> modes;
    for (int i = 0; i < (shared ? 1 : w.fans); ++i)
        modes << int(sysfs::readInt(dir + u"/pwm%1_enable"_s.arg(i + 1)).value_or(-1));
    int autoValue = 2;
    const bool sameAuto = std::all_of(modes.begin(), modes.end(), [&](int m) { return m >= 2 && m <= 9 && m == modes.first(); });
    if (sameAuto) {
        autoValue = modes.first();
        w.verify << t(u"\"auto\": %1 is what the mode file says now; that is taken for the firmware's automatic mode. If something had set it (another fan program), it may not be: check the driver's documentation"_s).arg(autoValue);
    } else {
        QStringList now;
        for (int m : modes) now << QString::number(m);
        w.verify << t(u"\"auto\": the mode file says %1 now, not one automatic mode: 2 is written (the kernel's first automatic value). Check the driver's documentation, or read it with nothing else driving the fans"_s).arg(now.join(u", "_s));
    }
    w.mode = u"{ \"file\": "_s + q(modeFile) + u", \"manual\": 1, \"auto\": "_s + QString::number(autoValue) + u" }"_s;
    w.read << t(u"\"manual\": 1 and \"pwmMax\": 255: the kernel's meaning of these files (sysfs-class-hwmon); a driver may differ, check its documentation"_s);
    w.read << (shared ? t(u"one mode file for all %1 fans: %2"_s).arg(w.fans).arg(modeFile)
                      : t(u"%1 fan(s), each with its own mode file"_s).arg(w.fans));
    return w;
}
} // namespace

QList<plugindraft::Draft> plugindraft::fans(const Paths &paths, QStringList *notes, const std::function<QString(const QString &)> &tr)
{
    const auto t = [&](const QString &s) { return tr ? tr(s) : s; };
    QList<Draft> out;
    static const QRegularExpression hwmonRe(u"^[A-Za-z0-9_-]{1,64}$"_s);
    const QString vendor = sysfs::dmi(paths, u"sys_vendor"_s), board = sysfs::dmi(paths, u"board_name"_s);
    QString brand = clean(vendor.section(u' ', 0, 0), 32);
    if (brand.isEmpty()) brand = u"Laptop"_s;
    const bool cpuTemp = !sysfs::cpuTempFile(paths).isEmpty();
    for (const QString &dir : hwmonDirs(paths)) {
        const QString name = sysfs::readText(dir + u"/name"_s);
        const QString where = u"%1 (%2)"_s.arg(QFileInfo(dir).fileName(), name);
        const auto way = pwmWay(dir, where, notes, t);
        if (!way) continue;
        if (!hwmonRe.match(name).hasMatch()) {
            notes->append(t(u"%1: its name isn't one a plugin can match (letters, digits, _ and -)"_s).arg(where));
            continue;
        }
        Draft d;
        d.dir = dir;
        d.read = way->read;
        d.verify = way->verify;
        d.id = brand + u'/' + clean(name, 48) + u"-fan"_s;
        // (two drivers of the same name: the second one's draft gets another id)
        for (int n = 2; std::any_of(out.begin(), out.end(), [&](const Draft &o) { return o.id == d.id; }); ++n)
            d.id = brand + u'/' + clean(name, 48) + u"-fan-"_s + QString::number(n);
        // Names and readings
        QStringList fanLines;
        for (int i = 1; i <= way->fans; ++i) {
            QString label = sysfs::readText(dir + u"/fan%1_label"_s.arg(i)).simplified().left(32);
            if (label.isEmpty()) label = u"Fan %1"_s.arg(i);
            const auto rpm = sysfs::readInt(dir + u"/fan%1_input"_s.arg(i));
            // (fan<N>_input next to pwm<N>: the usual pairing, not a rule of the kernel's: said to check)
            fanLines << u"            { \"name\": "_s + q(label) + u", \"pwm\": \"pwm"_s + QString::number(i) + u"\""_s
                            + (rpm ? u", \"rpm\": \"fan"_s + QString::number(i) + u"_input\""_s : QString()) + u" }"_s;
            if (rpm)
                d.verify << t(u"\"rpm\": fan%1_input is taken for the fan pwm%1 drives (a fan that doesn't turn at half its speed or more is handed back). Check it: set one fan faster than the others and watch which RPM follows"_s).arg(i);
            const auto now = sysfs::readInt(dir + u"/pwm%1"_s.arg(i));
            d.read << t(u"pwm%1 = %2 now%3"_s).arg(i).arg(now ? QString::number(*now) : u"?"_s)
                          .arg(rpm ? u", fan%1_input = %2 RPM"_s.arg(i).arg(*rpm) : t(u" (no fan%1_input: the RPM can't be watched)"_s).arg(i));
        }
        QString temperature = u"cpu"_s;
        if (!cpuTemp && exists(dir, u"temp1_input"_s)) {
            temperature = u"temp1_input"_s;
            d.verify << t(u"\"temperature\": no CPU temperature driver (coretemp / k10temp); this driver's temp1_input is used. Check what it measures"_s);
        } else if (!cpuTemp) {
            d.verify << t(u"\"temperature\": no CPU temperature found (coretemp / k10temp): the safety limit can't work without one"_s);
        }
        d.verify << t(u"\"minPercent\": 100 in the draft (the fans never go slower than full speed while Solwind drives them). Find the lowest speed your fans really run at, and lower it to that: it can't be read from the files"_s);
        d.verify << t(u"\"match\": only this board (%1). Another laptop with the same driver needs its board added, after it was tried there"_s).arg(board.isEmpty() ? u"?"_s : board);
        // (pieces joined, not .arg(): a label read from the driver could hold a "%1")
        QString json = u"{\n    \"solwind\": 1,\n    \"id\": "_s + q(d.id) + u",\n    \"kind\": \"fan\",\n"_s
            + u"    \"version\": \"0.1.0\",\n    \"module\": "_s + q(name) + u",\n"_s
            + u"    \"description\": "_s + q((u"Fans of "_s + vendor + u' ' + sysfs::dmi(paths, u"product_name"_s) + u" through the "_s
                                             + name + u" driver (made by solwind plugin probe)"_s).simplified()) + u",\n"_s
            + u"    \"fan\": {\n        \"trust\": \"untested\",\n"_s;
        if (!board.isEmpty()) json += u"        \"match\": { \"dmi\": { \"board_name\": ["_s + q(board) + u"] } },\n"_s;
        json += u"        \"hwmon\": { \"name\": "_s + q(name) + u" },\n"_s
            + u"        \"mode\": "_s + way->mode + u",\n"_s
            + u"        \"fans\": [\n"_s + fanLines.join(u",\n"_s) + u"\n        ],\n"_s
            + u"        \"pwmMax\": 255,\n        \"minPercent\": 100,\n"_s
            + u"        \"temperature\": "_s + q(temperature) + u",\n"_s
            + u"        \"configId\": "_s + q(brand + u" {board_name}"_s) + u",\n"_s
            + u"        \"conflicts\": [\"nbfc\"]\n    }\n}\n"_s;
        d.json = json.toUtf8();
        // (what it wrote must be what solwindd reads: a draft that doesn't parse would be a bug here)
        QString why;
        if (!JsonPlugin::parse(d.json, d.id, &why)) {
            notes->append(t(u"%1: the draft isn't valid (%2): please report this"_s).arg(where, why));
            continue;
        }
        out << d;
    }
    return out;
}

QList<plugindraft::Draft> plugindraft::keyboard(const Paths &paths, QStringList *notes, const std::function<QString(const QString &)> &tr)
{
    const auto t = [&](const QString &s) { return tr ? tr(s) : s; };
    QList<Draft> out;
    const KbdCandidates c = KeyboardParse::candidates(KeyboardScan::scan(paths));
    QString vendor = clean(sysfs::dmi(paths, u"sys_vendor"_s).section(u' ', 0, 0), 32);
    if (vendor.isEmpty()) vendor = u"Laptop"_s;
    // The light Solwind would pick: zone lights of one keyboard first, then the single one (KeyboardParse's order)
    QList<KbdLight> lights;
    QString kind;
    if (!c.zoned.isEmpty()) { lights = c.zoned; kind = u"zoned"_s; }
    else if (c.single) { lights = { *c.single }; kind = u"single"_s; }
    if (lights.isEmpty()) {
        if (!c.rgbZones.isEmpty())
            notes->append(t(u"Keyboard: hp-wmi's rgb_zones files are there; a JSON plugin can't describe them (the C++ HP/hp-wmi-rgb-zones does)"_s));
        else if (c.leds.isEmpty())
            notes->append(t(u"Keyboard: no keyboard light in /sys/class/leds (*:kbd_backlight). A keyboard with a USB protocol of its own needs OpenRGB or a C++ plugin"_s));
        return out;
    }
    const KbdLight &first = lights.first();
    const bool rgb = std::all_of(lights.begin(), lights.end(), [](const KbdLight &l) { return KbdCandidates::isRgb(l); });
    const bool brightness = std::all_of(lights.begin(), lights.end(), [](const KbdLight &l) { return l.x.contains(u"brightness"_s); });
    if (!rgb && !brightness) {
        notes->append(t(u"Keyboard: %1 has neither multi_intensity nor brightness: nothing a plugin can set"_s).arg(first.name));
        return out;
    }
    Draft d;
    d.dir = first.path;
    d.id = vendor + u'/' + clean(first.driver.isEmpty() ? u"led"_s : first.driver, 48) + u"-keyboard"_s;
    d.read << (kind == u"zoned"_s ? t(u"%1 zone lights of one keyboard (%2 ...), driver %3"_s).arg(lights.size()).arg(first.name, first.driver)
                                  : t(u"the light %1, driver %2"_s).arg(first.name, first.driver));
    d.read << (rgb ? t(u"colour: multi_intensity with multi_index %1"_s).arg(first.v.value(u"multi_index"_s))
                   : t(u"no colour (no multi_intensity with red, green, blue): brightness only"_s));
    if (brightness) d.read << t(u"brightness: max_brightness %1"_s).arg(first.v.value(u"max_brightness"_s, u"?"_s));
    for (const KbdLight &l : c.leds)
        if (l.name.contains(u"kbd_backlight"_s) && std::none_of(lights.begin(), lights.end(), [&](const KbdLight &x) { return x.name == l.name; }))
            notes->append(t(u"Keyboard: %1 isn't the light Solwind picks; a plugin for it says \"lights\": \"named\", \"name\": \"%1\""_s).arg(l.name));
    d.verify << t(u"\"tested\" and \"effectsTested\" are empty: the colour and brightness are written, but the window says it isn't tested, and software effects (breathing, colour cycle: many writes a second) don't run. Add the driver to them after watching it work"_s);
    d.verify << t(u"Writing needs the keyboard permission: solwind kbd allow"_s);
    d.verify << t(u"\"driver\": only lights of %1. Another laptop's keyboard of the same driver may need other values"_s).arg(first.driver);
    QString json = u"{\n    \"solwind\": 1,\n    \"id\": "_s + q(d.id) + u",\n    \"kind\": \"keyboard\",\n"_s
        + u"    \"version\": \"0.1.0\",\n    \"module\": "_s + q(first.driver) + u",\n"_s
        + u"    \"description\": "_s + q(u"Keyboard light "_s + first.name + u" (made by solwind plugin probe)"_s) + u",\n"_s
        + u"    \"keyboard\": {\n        \"backend\": "_s + q(rgb ? u"led-rgb"_s : u"led-mono"_s) + u",\n"_s
        + u"        \"lights\": "_s + q(kind) + u",\n"_s;
    if (!first.driver.isEmpty()) json += u"        \"driver\": "_s + q(first.driver) + u",\n"_s;
    json += u"        \"rgb\": "_s + (rgb ? u"true"_s : u"false"_s) + u",\n"_s
        + u"        \"brightness\": "_s + (brightness ? u"true"_s : u"false"_s) + u",\n"_s
        + u"        \"tested\": [],\n        \"effectsTested\": [],\n        \"atStart\": \"never\"\n    }\n}\n"_s;
    d.json = json.toUtf8();
    QString why;
    if (!JsonPlugin::parse(d.json, d.id, &why)) {
        notes->append(t(u"Keyboard: the draft isn't valid (%1): please report this"_s).arg(why));
        return out;
    }
    out << d;
    return out;
}
