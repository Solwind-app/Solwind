// SAFETY: only reads /sys (through Paths, so the tests' fake one works the same).
#include "PluginDraft.h"

#include "JsonPlugin.h"
#include "KeyboardParse.h"
#include "KeyboardScan.h"
#include "plugins/Sysfs.h"

#include <QDir>
#include <QFile>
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

// Whose ready-made body this is, told by what is in it, not by the model's name (a PCI subsystem vendor of 1558 is
// Clevo, of 1d05 AIstone: Uniwill / Tongfang; pci.ids). Empty: neither; `told` says what told it
QString body(const Paths &paths, QString *told)
{
    const QStringList acpi = QDir(paths.sys(u"/bus/acpi/devices"_s)).entryList({ u"CLV0001:*"_s, u"CLV0002:*"_s }, QDir::Dirs);
    if (!acpi.isEmpty()) { *told = u"ACPI "_s + acpi.first().section(u':', 0, 0); return u"Clevo"_s; }
    const QDir pci(paths.sys(u"/bus/pci/devices"_s));
    for (const QString &d : pci.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString vendor = sysfs::readText(pci.filePath(d) + u"/subsystem_vendor"_s);
        if (vendor != u"0x1558"_s && vendor != u"0x1d05"_s) continue;
        *told = u"PCI subsystem "_s + vendor.mid(2);
        return vendor == u"0x1558"_s ? u"Clevo"_s : u"Uniwill"_s;
    }
    return {};
}
} // namespace

namespace {
using Tr = std::function<QString(const QString &)>;

// How a driver's fans are set, as a draft says it
struct Way {
    QList<int> fans;                       // their numbers
    QStringList names;                     // what the fans are called without a fan<N>_label ("Fan <N>" if empty)
    QString automatic;                     // the JSON's "mode" or "zeroIsAutomatic"
    QString speedFile;                     // (%1: the fan's number)
    bool pwmMax = true;                    // 0-255
    bool rpmTaken = false;                 // fan<N>_input is only taken for this fan's: to be checked
    int minPercent = 100;
    QStringList read, verify;
};

// The files of a hwmon folder that set something for a fan
QStringList controlFiles(const QString &dir)
{
    static const QRegularExpression re(u"\\A(pwm[1-9][0-9]?(_enable|_auto_point[0-9]+_pwm)?|fan[1-9][0-9]?_(target|boost|enable))\\z"_s);
    QStringList out;
    for (const QString &f : QDir(dir).entryList(QDir::Files | QDir::System)) if (re.match(f).hasMatch()) out << f;
    return out;
}

// The numbers <N> of the files fitting a pattern like fan%1_target
QList<int> numbers(const QString &dir, const QString &pattern)
{
    QList<int> out;
    for (int n = 1; n <= 8; ++n) if (exists(dir, pattern.arg(n))) out << n;
    return out;
}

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
    int fans = 0;
    w.speedFile = u"pwm%1"_s;
    w.rpmTaken = true;
    QString modeFile;
    if (perFan == k && k > 0 && (k == 1 || exists(dir, u"pwm2_enable"_s))) { fans = k; modeFile = k == 1 ? u"pwm1_enable"_s : u"pwm{n}_enable"_s; }
    else if (perFan >= 1 && std::none_of(pwm.begin() + 1, pwm.begin() + k, [&](int n) { return exists(dir, u"pwm%1_enable"_s.arg(n)); })) {
        fans = k;                                         // one mode file, pwm1_enable, for all of them
        modeFile = u"pwm1_enable"_s;
    } else if (perFan >= 1) {
        fans = perFan;
        for (int n = perFan + 1; n <= k; ++n)
            notes->append(t(u"%1: pwm%2 is left out (it has no mode file of its own, and the others do)"_s).arg(where).arg(n));
        modeFile = perFan == 1 ? u"pwm1_enable"_s : u"pwm{n}_enable"_s;
    }
    if (fans == 0) {
        notes->append(t(u"%1: no mode file (pwm<N>_enable): a plugin can't switch it between manual and automatic"_s).arg(where));
        return std::nullopt;
    }
    for (int n = 1; n <= fans; ++n) w.fans << n;
    const bool shared = !modeFile.contains(u"{n}"_s);
    // The automatic value: what the mode files say now, if that is an automatic mode (2 and up) and the same for all
    QList<int> modes;
    for (int i = 0; i < (shared ? 1 : fans); ++i)
        modes << int(sysfs::readInt(dir + u"/pwm%1_enable"_s.arg(i + 1)).value_or(-1));
    int autoValue = 2;
    const QString first = dir + u"/pwm1_enable"_s;
    const bool untold = !(QFile::permissions(first) & (QFile::ReadOwner | QFile::ReadGroup | QFile::ReadOther));
    const bool sameAuto = std::all_of(modes.begin(), modes.end(), [&](int m) { return m >= 2 && m <= 9 && m == modes.first(); });
    if (sameAuto) {
        autoValue = modes.first();
        w.verify << t(u"\"auto\": %1 is what the mode file says now; that is taken for the firmware's automatic mode. If something had set it (another fan program), it may not be: check the driver's documentation"_s).arg(autoValue);
    } else if (untold) {
        w.verify << t(u"\"auto\": the driver doesn't say which mode it is on (its mode file can only be written): 2 is written, the kernel's first automatic value. Check the driver's documentation"_s);
    } else {
        QStringList now;
        for (int m : modes) now << (m < 0 ? u"?"_s : QString::number(m));
        w.verify << t(u"\"auto\": the mode file says %1 now, not one automatic mode: 2 is written (the kernel's first automatic value). Check the driver's documentation, or read it with nothing else driving the fans"_s).arg(now.join(u", "_s));
    }
    w.automatic = u"\"mode\": { \"file\": "_s + q(modeFile) + u", \"manual\": 1, \"auto\": "_s + QString::number(autoValue) + u" }"_s;
    w.read << t(u"\"manual\": 1 and \"pwmMax\": 255: the kernel's meaning of these files (sysfs-class-hwmon); a driver may differ, check its documentation"_s);
    w.read << (shared ? t(u"one mode file for all %1 fans: %2"_s).arg(fans).arg(modeFile)
                      : t(u"%1 fan(s), each with its own mode file"_s).arg(fans));
    return w;
}

// asus-wmi's asus_custom_fan_curve (drivers/platform/x86/asus-wmi.c, v7.2)
std::optional<Way> asusCurve(const QString &dir, const QString &where, QStringList *notes, const Tr &t)
{
    Way w;
    // (a per-fan mode file is pwm{n}_enable of fan n)
    for (int n : numbers(dir, u"pwm%1_auto_point1_pwm"_s)) {
        if (n == w.fans.size() + 1 && exists(dir, u"pwm%1_enable"_s.arg(n))) w.fans << n;
        else notes->append(t(u"%1: pwm%2 is left out (the fans must be pwm1, pwm2, ... without a gap)"_s).arg(where).arg(n));
    }
    if (w.fans.isEmpty()) return std::nullopt;
    w.names = { u"CPU Fan"_s, u"GPU Fan"_s, u"Mid Fan"_s };
    w.speedFile = u"pwm%1_auto_point{p}_pwm"_s;
    w.automatic = u"\"mode\": { \"file\": \"pwm{n}_enable\", \"manual\": 1, \"auto\": 2, \"reset\": 3 }"_s;
    w.read << t(u"every point of the firmware's fan curve gets the same speed (their temperatures stay): this driver has no other way to set one"_s)
           << t(u"\"mode\": 1 applies the curve, 2 is automatic, 3 also brings the factory curve back (the kernel's asus-wmi source)"_s);
    w.verify << t(u"This driver tells no RPM here: a fan that doesn't turn isn't noticed"_s)
             << t(u"Switching the power profile puts the fans back on automatic (the driver does); Solwind writes its speed again a few seconds later"_s);
    return w;
}

// lenovo-wmi-other (Documentation/wmi/devices/lenovo-wmi-other.rst, drivers/platform/x86/lenovo/wmi-other.c)
std::optional<Way> lenovoTarget(const QString &dir, const Tr &t)
{
    Way w;
    for (int n : numbers(dir, u"fan%1_target"_s)) if (exists(dir, u"fan%1_min"_s.arg(n)) && exists(dir, u"fan%1_max"_s.arg(n))) w.fans << n;
    if (w.fans.isEmpty()) return std::nullopt;
    w.speedFile = u"fan%1_target"_s;
    w.automatic = u"\"zeroIsAutomatic\": true"_s;
    w.pwmMax = false;
    w.read << t(u"a speed is an RPM from the driver's fan<N>_min to its fan<N>_max, and 0 is automatic (the kernel's lenovo-wmi-other documentation)"_s);
    // (the driver refuses less than fan<N>_min, which the firmware told it: the lowest speed is known here)
    if (std::all_of(w.fans.begin(), w.fans.end(), [&](int n) { return sysfs::readInt(dir + u"/fan%1_min"_s.arg(n)).value_or(0) > 0; })) {
        w.minPercent = 0;
        w.read << t(u"\"minPercent\": 0 is each fan's own fan<N>_min: the driver takes nothing slower"_s);
    }
    return w;
}

// alienware-wmi's thermal control (Documentation/admin-guide/laptops/alienware-wmi.rst)
std::optional<Way> alienwareBoost(const QString &dir, const Tr &t)
{
    Way w;
    w.fans = numbers(dir, u"fan%1_boost"_s);
    if (w.fans.isEmpty()) return std::nullopt;
    w.speedFile = u"fan%1_boost"_s;
    w.automatic = u"\"zeroIsAutomatic\": true"_s;
    w.minPercent = 0;
    w.read << t(u"a boost (0-255) is added to the speed the firmware chose, 0 adds nothing (the kernel's alienware-wmi documentation): \"minPercent\" 0 is never slower than the firmware alone"_s);
    w.verify << t(u"On some of these laptops a boost works reliably only with the platform profile \"custom\" (the kernel's documentation): try it if a fan doesn't follow"_s);
    return w;
}

// How the fans of a driver are set. nullopt: it sets none, or not in a way that is known (noted)
std::optional<Way> wayOf(const QString &dir, const QString &name, const QString &where, QStringList *notes, const Tr &t)
{
    const QStringList files = controlFiles(dir);
    if (files.isEmpty()) {
        if (!numbers(dir, u"fan%1_input"_s).isEmpty()) notes->append(t(u"%1: only tells how fast the fans turn, it takes no speeds"_s).arg(where));
        return std::nullopt;
    }
    static const QRegularExpression pwm(u"\\Apwm[1-9][0-9]?\\z"_s);
    if (!files.filter(pwm).isEmpty()) return pwmWay(dir, where, notes, t);
    static const QRegularExpression notSwitch(u"(?<!_enable)\\z"_s);
    if (files.filter(notSwitch).isEmpty()) {
        notes->append(t(u"%1: has %2, which switches the fans, but no file that takes a speed"_s).arg(where, files.join(u", "_s)));
        return std::nullopt;
    }
    std::optional<Way> w;
    const qsizetype noted = notes->size();
    if (name == u"asus_custom_fan_curve"_s) w = asusCurve(dir, where, notes, t);
    else if (name == u"lenovo_wmi_other"_s) w = lenovoTarget(dir, t);
    else if (name == u"alienware_wmi"_s) w = alienwareBoost(dir, t);
    if (w) {
        w->verify << t(u"This way of setting fans was written from the kernel's sources and hasn't been tried on a real laptop: stay with it, and watch the temperature and the RPM"_s);
        return w;
    }
    if (notes->size() > noted) return std::nullopt;       // (said why already)
    notes->append(t(u"%1: has %2, but how this driver takes a speed isn't known here: no draft. If its documentation says it, the plugin can be written by hand (docs/PLUGINS.md)"_s)
                      .arg(where, (files.size() > 4 ? files.mid(0, 4) << u"..."_s : files).join(u", "_s)));
    return std::nullopt;
}
} // namespace

QStringList plugindraft::fanDrivers(const Paths &paths)
{
    QStringList out;
    for (const QString &dir : sysfs::hwmonDirs(paths)) if (!controlFiles(dir).isEmpty()) out << sysfs::readText(dir + u"/name"_s);
    return out;
}

QList<plugindraft::Draft> plugindraft::fans(const Paths &paths, QStringList *notes, const std::function<QString(const QString &)> &tr)
{
    const auto t = [&](const QString &s) { return tr ? tr(s) : s; };
    QList<Draft> out;
    static const QRegularExpression hwmonRe(u"^[A-Za-z0-9_-]{1,64}$"_s);
    const QString vendor = sysfs::dmi(paths, u"sys_vendor"_s), board = sysfs::dmi(paths, u"board_name"_s);
    QString brand = clean(vendor.section(u' ', 0, 0), 32);
    if (brand.isEmpty()) brand = u"Laptop"_s;
    const bool cpuTemp = !sysfs::cpuTempFile(paths).isEmpty();
    for (const QString &dir : sysfs::hwmonDirs(paths)) {
        const QString name = sysfs::readText(dir + u"/name"_s);
        const QString where = u"%1 (%2)"_s.arg(QFileInfo(dir).fileName(), name);
        const auto way = wayOf(dir, name, where, notes, t);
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
        for (int i : way->fans) {
            const QString file = way->speedFile.arg(i);
            QString label = sysfs::readText(dir + u"/fan%1_label"_s.arg(i)).simplified().left(32);
            if (label.isEmpty()) label = way->names.value(i - 1, u"Fan %1"_s.arg(i));
            const auto rpm = sysfs::readInt(dir + u"/fan%1_input"_s.arg(i));
            // (fan<N>_input next to pwm<N>: the usual pairing, not a rule of the kernel's: said to check)
            fanLines << u"            { \"name\": "_s + q(label) + u", \"pwm\": "_s + q(file)
                            + (rpm ? u", \"rpm\": \"fan"_s + QString::number(i) + u"_input\""_s : QString()) + u" }"_s;
            if (rpm && way->rpmTaken)
                d.verify << t(u"\"rpm\": fan%1_input is taken for the fan pwm%1 drives (a fan that doesn't turn at half its speed or more is handed back). Check it: set one fan faster than the others and watch which RPM follows"_s).arg(i);
            const auto now = sysfs::readInt(dir + u'/' + QString(file).replace(u"{p}"_s, u"1"_s));
            d.read << t(u"%1 = %2 now%3"_s).arg(QString(file).replace(u"{p}"_s, u"1"_s), now ? QString::number(*now) : u"?"_s)
                          .arg(rpm ? u", fan%1_input = %2 RPM"_s.arg(i).arg(*rpm) : t(u" (no fan%1_input: the RPM can't be watched)"_s).arg(i));
        }
        QString temperature = u"cpu"_s;
        if (!cpuTemp && exists(dir, u"temp1_input"_s)) {
            temperature = u"temp1_input"_s;
            d.verify << t(u"\"temperature\": no CPU temperature driver (coretemp / k10temp / zenpower); this driver's temp1_input is used. Check what it measures"_s);
        } else if (!cpuTemp) {
            d.verify << t(u"\"temperature\": no CPU temperature found (coretemp / k10temp / zenpower): the safety limit can't work without one"_s);
        }
        if (way->minPercent == 100)
            d.verify << t(u"\"minPercent\": 100 in the draft (the fans never go slower than full speed while Solwind drives them). Find the lowest speed your fans really run at, and lower it to that: it can't be read from the files (solwind plugin measure <file> finds it if every fan has its \"rpm\")"_s);
        d.verify << t(u"\"match\": only this board (%1). Another laptop with the same driver needs its board added, after it was tried there"_s).arg(board.isEmpty() ? u"?"_s : board);
        // (pieces joined, not .arg(): a label read from the driver could hold a "%1")
        QString json = u"{\n    \"solwind\": 1,\n    \"id\": "_s + q(d.id) + u",\n    \"kind\": \"fan\",\n"_s
            + u"    \"version\": \"0.1.0\",\n    \"module\": "_s + q(name) + u",\n"_s
            + u"    \"description\": "_s + q((u"Fans of "_s + vendor + u' ' + sysfs::dmi(paths, u"product_name"_s) + u" through the "_s
                                             + name + u" driver (made by solwind plugin probe)"_s).simplified()) + u",\n"_s
            + u"    \"fan\": {\n        \"trust\": \"untested\",\n"_s;
        if (!board.isEmpty()) json += u"        \"match\": { \"dmi\": { \"board_name\": ["_s + q(board) + u"] } },\n"_s;
        json += u"        \"hwmon\": { \"name\": "_s + q(name) + u" },\n"_s
            + u"        "_s + way->automatic + u",\n"_s
            + u"        \"fans\": [\n"_s + fanLines.join(u",\n"_s) + u"\n        ],\n"_s
            + (way->pwmMax ? u"        \"pwmMax\": 255,\n"_s : QString())
            + u"        \"minPercent\": "_s + QString::number(way->minPercent) + u",\n"_s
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
            notes->append(t(u"Keyboard: hp-wmi's rgb_zones files are there; the plugin HP/hp-wmi-rgb-zones is for them"_s));
        else if (c.leds.isEmpty()) {
            // (a ready-made body with neither light nor fan: its driver isn't loaded. tuxedo_keyboard loads only where
            // it works, so where it is loaded there is nothing to install)
            QString told;
            const bool missing = fanDrivers(paths).isEmpty() && !QFileInfo::exists(paths.sys(u"/module/tuxedo_keyboard"_s));
            const QString made = missing ? body(paths, &told) : QString();
            if (made == u"Clevo"_s)
                notes->append(t(u"Keyboard: this looks like a Clevo-made laptop (%1). Its keyboard light and fans need the tuxedo-drivers kernel modules; on laptops that aren't TUXEDO's those load only with processors no newer than Intel's 12th generation or AMD's Ryzen 5000 (details: HARDWARE.md of Solwind-plugins). If yours is one of those, install them and probe again"_s).arg(told));
            else if (made == u"Uniwill"_s)
                notes->append(t(u"Keyboard: this looks like a Uniwill (Tongfang) made laptop (%1). Its keyboard light needs the tuxedo-drivers kernel modules; on laptops that aren't TUXEDO's those load only with processors no newer than Intel's 12th generation or AMD's Ryzen 5000 (details: HARDWARE.md of Solwind-plugins). If yours is one of those, install them and probe again"_s).arg(told));
            else
                notes->append(t(u"Keyboard: no keyboard light in /sys/class/leds (*:kbd_backlight). A keyboard with a USB protocol of its own needs OpenRGB and the plugin OpenRGB/openrgb"_s));
        }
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
