// SAFETY: only reads /sys (through Paths, so the tests' fake one works the same) and the files given; writes only with
// --out, new files in the folder given, never over an existing one.
#include "Probe.h"

#include "core/I18n.h"
#include "core/JsonPlugin.h"
#include "core/KeyboardParse.h"
#include "core/KeyboardScan.h"
#include "fan/FanDriver.h"
#include "fan/JsonFanSpec.h"
#include "plugins/Sysfs.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTextStream>

#include <algorithm>
#include <functional>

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

// The hwmon folders, by number
QStringList hwmonDirs(const Paths &paths)
{
    const QString base = paths.sys(u"/class/hwmon"_s);
    QStringList names = QDir(base).entryList({ u"hwmon*"_s }, QDir::Dirs | QDir::NoDotAndDotDot | QDir::System);
    std::sort(names.begin(), names.end(), [](const QString &a, const QString &b) { return a.mid(5).toInt() < b.mid(5).toInt(); });
    QStringList out;
    for (const QString &n : names) out << base + u'/' + n;
    return out;
}

bool exists(const QString &dir, const QString &f) { return QFileInfo::exists(dir + u'/' + f); }
}

QList<probe::Draft> probe::drafts(const Paths &paths, QStringList *notes, const std::function<QString(const QString &)> &tr)
{
    const auto t = [&](const QString &s) { return tr ? tr(s) : s; };
    QList<Draft> out;
    static const QRegularExpression hwmonRe(u"^[A-Za-z0-9_-]{1,64}$"_s), pwmRe(u"^pwm([1-9][0-9]?)$"_s);
    const QString vendor = sysfs::dmi(paths, u"sys_vendor"_s), board = sysfs::dmi(paths, u"board_name"_s);
    QString brand = clean(vendor.section(u' ', 0, 0), 32);
    if (brand.isEmpty()) brand = u"Laptop"_s;
    const bool cpuTemp = !sysfs::cpuTempFile(paths).isEmpty();
    for (const QString &dir : hwmonDirs(paths)) {
        const QString name = sysfs::readText(dir + u"/name"_s);
        QList<int> pwm;
        for (const QString &f : QDir(dir).entryList(QDir::Files | QDir::System)) {
            const auto m = pwmRe.match(f);
            if (m.hasMatch()) pwm << m.captured(1).toInt();
        }
        if (pwm.isEmpty()) continue;                      // (no fan speed files: not a fan driver)
        std::sort(pwm.begin(), pwm.end());
        const QString where = u"%1 (%2)"_s.arg(QFileInfo(dir).fileName(), name);
        if (!hwmonRe.match(name).hasMatch()) {
            notes->append(t(u"%1: its name isn't one a plugin can match (letters, digits, _ and -)"_s).arg(where));
            continue;
        }
        // The fans a plugin can name: pwm1, pwm2, ... without a gap (a per-fan mode file is pwm{n}_enable of fan n)
        int k = 0;
        while (k < pwm.size() && pwm[k] == k + 1) ++k;
        for (int i = k; i < pwm.size(); ++i)
            notes->append(t(u"%1: pwm%2 is left out (the fans must be pwm1, pwm2, ... without a gap)"_s).arg(where).arg(pwm[i]));
        int perFan = 0;
        while (perFan < k && exists(dir, u"pwm%1_enable"_s.arg(perFan + 1))) ++perFan;
        int fans = 0;
        QString modeFile;
        if (perFan == k && k > 0 && (k == 1 || exists(dir, u"pwm2_enable"_s))) { fans = k; modeFile = k == 1 ? u"pwm1_enable"_s : u"pwm{n}_enable"_s; }
        else if (perFan >= 1 && std::none_of(pwm.begin() + 1, pwm.begin() + k, [&](int n) { return exists(dir, u"pwm%1_enable"_s.arg(n)); })) {
            fans = k;                                     // one mode file, pwm1_enable, for all of them
            modeFile = u"pwm1_enable"_s;
        } else if (perFan >= 1) {
            fans = perFan;
            for (int n = perFan + 1; n <= k; ++n)
                notes->append(t(u"%1: pwm%2 is left out (it has no mode file of its own, and the others do)"_s).arg(where).arg(n));
            modeFile = perFan == 1 ? u"pwm1_enable"_s : u"pwm{n}_enable"_s;
        }
        if (fans == 0) {
            notes->append(t(u"%1: no mode file (pwm<N>_enable): a plugin can't switch it between manual and automatic"_s).arg(where));
            continue;
        }
        Draft d;
        d.dir = dir;
        d.id = brand + u'/' + clean(name, 48) + u"-fan"_s;
        // (two drivers of the same name: the second one's draft gets another id)
        for (int n = 2; std::any_of(out.begin(), out.end(), [&](const Draft &o) { return o.id == d.id; }); ++n)
            d.id = brand + u'/' + clean(name, 48) + u"-fan-"_s + QString::number(n);
        const bool shared = !modeFile.contains(u"{n}"_s);
        // The automatic value: what the mode files say now, if that is an automatic mode (2 and up) and the same for all
        QList<int> modes;
        for (int i = 0; i < (shared ? 1 : fans); ++i)
            modes << int(sysfs::readInt(dir + u"/pwm%1_enable"_s.arg(i + 1)).value_or(-1));
        int autoValue = 2;
        const bool sameAuto = std::all_of(modes.begin(), modes.end(), [&](int m) { return m >= 2 && m <= 9 && m == modes.first(); });
        if (sameAuto) {
            autoValue = modes.first();
            d.verify << t(u"\"auto\": %1 is what the mode file says now; that is taken for the firmware's automatic mode. If something had set it (another fan program), it may not be: check the driver's documentation"_s).arg(autoValue);
        } else {
            QStringList now;
            for (int m : modes) now << QString::number(m);
            d.verify << t(u"\"auto\": the mode file says %1 now, not one automatic mode: 2 is written (the kernel's first automatic value). Check the driver's documentation, or read it with nothing else driving the fans"_s).arg(now.join(u", "_s));
        }
        d.read << t(u"\"manual\": 1 and \"pwmMax\": 255: the kernel's meaning of these files (sysfs-class-hwmon); a driver may differ, check its documentation"_s);
        d.read << (shared ? t(u"one mode file for all %1 fans: %2"_s).arg(fans).arg(modeFile)
                          : t(u"%1 fan(s), each with its own mode file"_s).arg(fans));
        // Names and readings
        QStringList fanLines;
        for (int i = 1; i <= fans; ++i) {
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
            + u"        \"mode\": { \"file\": "_s + q(modeFile) + u", \"manual\": 1, \"auto\": "_s + QString::number(autoValue) + u" },\n"_s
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

QList<probe::Draft> probe::keyboardDrafts(const Paths &paths, QStringList *notes, const std::function<QString(const QString &)> &tr)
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
            notes->append(t(u"Keyboard: no keyboard light in /sys/class/leds (*::kbd_backlight). A keyboard with a USB protocol of its own needs OpenRGB or a C++ plugin"_s));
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
    d.verify << t(u"Writing needs the keyboard permission: \"Grant permission\" on the Keyboard page, or sudo make udev"_s);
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

int probe::runProbe(const Paths &paths, const QString &outDir, const QString &lang, const I18n &i18n, QTextStream &out, QTextStream &err)
{
    const auto t = [&](const QString &s) { return i18n.tIn(lang, s); };
    QStringList notes;
    QList<Draft> ds = drafts(paths, &notes, t);
    ds += keyboardDrafts(paths, &notes, t);
    for (const QString &n : notes) err << n << Qt::endl;
    if (ds.isEmpty()) {
        err << t(u"No fan driver with speed files (pwm<N> and pwm<N>_enable in /sys/class/hwmon) and no keyboard light a JSON plugin can describe on this laptop. Fans in the embedded controller only: NBFC is the way (docs/PLUGINS.md)."_s) << Qt::endl;
        return 1;
    }
    for (const Draft &d : ds) {
        err << Qt::endl << t(u"== %1: %2"_s).arg(d.dir, d.id) << Qt::endl;
        err << t(u"Read from this laptop:"_s) << Qt::endl;
        for (const QString &r : d.read) err << u"  - "_s << r << Qt::endl;
        err << t(u"Check before you trust it:"_s) << Qt::endl;
        for (const QString &v : d.verify) err << u"  - "_s << v << Qt::endl;
        if (outDir.isEmpty()) {
            out << d.json;
            continue;
        }
        const QString path = outDir + u'/' + d.id + u".plugin.json"_s;
        if (QFileInfo::exists(path) || QFileInfo(path).isSymLink()) {
            err << t(u"%1 is there already: not written"_s).arg(path) << Qt::endl;
            return 1;
        }
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        if (!f.open(QIODevice::NewOnly | QIODevice::WriteOnly) || f.write(d.json) != d.json.size()) {
            err << t(u"Can't write %1"_s).arg(path) << Qt::endl;
            return 1;
        }
        err << t(u"Written: %1"_s).arg(path) << Qt::endl;
    }
    err << Qt::endl << t(u"Next: go through the items to check, then solwind plugin check <file>. A fan plugin: set minPercent, then solwind helper install <file> and solwind helper test <Brand>/<name>. A keyboard plugin: put it in ~/.local/share/solwind/plugins/<Brand>/ and solwind restart (docs/PLUGINS.md)."_s) << Qt::endl;
    return 0;
}

int probe::runCheck(const Paths &paths, const QString &file, const QString &helperDir, const QString &lang, const I18n &i18n,
                    QTextStream &out, QTextStream &err)
{
    const auto t = [&](const QString &s) { return i18n.tIn(lang, s); };
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) { err << t(u"Can't read %1"_s).arg(file) << Qt::endl; return 1; }
    const QByteArray text = f.read(256 * 1024 + 1);
    if (text.size() > 256 * 1024) { err << t(u"%1 is bigger than 256 KiB"_s).arg(file) << Qt::endl; return 1; }
    const QString id = QJsonDocument::fromJson(text).object().value(u"id"_s).toString();
    static const QRegularExpression idRe(u"\\A[A-Za-z0-9][A-Za-z0-9_.+-]*/[A-Za-z0-9][A-Za-z0-9_.+-]*\\z"_s);
    if (!idRe.match(id).hasMatch() || id.contains(u".."_s)) {
        err << t(u"Not valid: its \"id\" must be <Brand>/<name>"_s) << Qt::endl;
        return 1;
    }
    QString why;
    const auto j = JsonPlugin::parse(text, id, &why);
    if (!j) { err << t(u"Not valid: %1"_s).arg(why) << Qt::endl; return 1; }
    out << t(u"Valid: %1 (%2 plugin)"_s).arg(id, j->meta().kind) << Qt::endl;
    if (j->meta().kind != u"fan"_s) {
        // The lights it takes here, as Solwind's detection sorts them out
        const KbdCandidates c = KeyboardParse::candidates(KeyboardScan::scan(paths));
        QList<KbdLight> takes;
        for (const KeyboardPlugin *k : j->keyboardPlugins()) takes += k->match(c);
        if (takes.isEmpty()) {
            out << t(u"It takes no keyboard light on this laptop: Solwind wouldn't use it here."_s) << Qt::endl;
            return 3;
        }
        for (const KbdLight &l : takes) out << t(u"  takes %1 (driver %2)"_s).arg(l.name, l.driver) << Qt::endl;
        return 0;
    }
    const JsonFanSpec &s = j->fanSpec();
    // Why it would or wouldn't find its driver here
    bool fits = true;
    for (auto it = s.dmi.begin(); it != s.dmi.end(); ++it) {
        const QString here = sysfs::dmi(paths, it.key());
        const bool ok = it.value().contains(here);
        fits = fits && ok;
        out << t(u"  match %1: this laptop has \"%2\" (%3)"_s).arg(it.key(), here, ok ? t(u"fits"_s) : t(u"doesn't fit"_s)) << Qt::endl;
    }
    const QString dir = FanDriver::find(s, paths);
    if (dir.isEmpty()) {
        QStringList named;
        for (const QString &h : hwmonDirs(paths))
            if (sysfs::readText(h + u"/name"_s) == s.hwmonName) named << h;
        if (named.isEmpty()) out << t(u"  No hwmon driver called \"%1\" here"_s).arg(s.hwmonName) << Qt::endl;
        for (const QString &h : named) {
            QStringList missing;
            QStringList files = s.hwmonFiles;
            for (int i = 0; i < s.fans.size(); ++i) files << s.fans[i].pwm << s.modeOf(i);
            files.removeDuplicates();
            for (const QString &x : files) if (!exists(h, x)) missing << x;
            if (!missing.isEmpty()) out << t(u"  %1 lacks: %2"_s).arg(h, missing.join(u", "_s)) << Qt::endl;
        }
        if (!fits) out << t(u"  (the match leaves this laptop out)"_s) << Qt::endl;
        out << t(u"Its driver isn't on this laptop: Solwind wouldn't use it here."_s) << Qt::endl;
        return 3;
    }
    const FanDriver d(s, paths);
    out << t(u"  driver: %1"_s).arg(dir) << Qt::endl;
    for (const QString &m : d.modeFiles())
        out << t(u"  %1 = %2 now (manual %3, automatic %4)"_s).arg(m, QString::number(sysfs::readInt(dir + u'/' + m).value_or(-1)))
                   .arg(s.manual).arg(s.autoValue) << Qt::endl;
    for (int i = 0; i < s.fans.size(); ++i) {
        const auto pwm = sysfs::readInt(dir + u'/' + s.fans[i].pwm);
        const auto rpm = s.fans[i].rpm.isEmpty() ? std::nullopt : sysfs::readInt(dir + u'/' + s.fans[i].rpm);
        out << u"  %1 (%2): %3%4"_s.arg(s.fans[i].name, s.fans[i].pwm, pwm ? QString::number(*pwm) : u"?"_s,
                                        rpm ? u", %1 RPM"_s.arg(*rpm)
                                            : s.fans[i].rpm.isEmpty() ? t(u" (no \"rpm\" file: a fan that doesn't turn isn't noticed)"_s) : u", RPM ?"_s) << Qt::endl;
    }
    out << t(u"  lowest speed written: %1 % = %2 of %3"_s).arg(s.minPercent).arg(d.pwmOf(0)).arg(s.pwmMax) << Qt::endl;
    const auto trust = s.trustHere(paths);
    out << t(u"  trust here: %1"_s).arg(trust == JsonFanSpec::Trust::WriteTested ? u"writeTested"_s
                                        : trust == JsonFanSpec::Trust::Untested ? u"untested"_s : u"readOnly"_s) << Qt::endl;
    QFile h(helperDir + u'/' + id + u".plugin.json"_s);
    if (!h.open(QIODevice::ReadOnly)) out << t(u"  not installed for the fan helper (solwind helper install %1)"_s).arg(file) << Qt::endl;
    else if (h.read(256 * 1024 + 1) == text) out << t(u"  installed for the fan helper, the same file"_s) << Qt::endl;
    else out << t(u"  installed for the fan helper, but another version of it (solwind helper install %1)"_s).arg(file) << Qt::endl;
    return 0;
}
