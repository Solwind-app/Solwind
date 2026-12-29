// SAFETY: only reads /sys (through Paths, so the tests' fake one works the same) and the files given; writes only with
// --out, new files in the folder given, never over an existing one.
#include "Probe.h"

#include "core/I18n.h"
#include "core/JsonPlugin.h"
#include "core/KeyboardParse.h"
#include "core/KeyboardScan.h"
#include "core/PluginDraft.h"
#include "fan/FanDriver.h"
#include "fan/JsonFanSpec.h"
#include "plugins/Sysfs.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTextStream>

#include <functional>

using namespace Qt::StringLiterals;

namespace {
bool exists(const QString &dir, const QString &f) { return QFileInfo::exists(dir + u'/' + f); }

using Tr = std::function<QString(const QString &)>;

// The driver's files as they are now, and the speeds that would be written
void checkFiles(const FanDriver &d, const Tr &t, QTextStream &out)
{
    const JsonFanSpec &s = d.spec();
    if (s.speed == JsonFanSpec::Speed::Clevo) {
        if (const auto r = d.range(0)) out << t(u"  lowest speed written: %1 % = %2 of %3"_s).arg(d.lowestPercent(0)).arg(r->low).arg(r->high) << Qt::endl;
        out << t(u"  only the fan helper can read this driver, and it tells no RPM: a fan that doesn't turn isn't noticed"_s) << Qt::endl;
        return;
    }
    const auto now = [&](const QString &f) { const auto v = sysfs::readInt(d.dir() + u'/' + f); return v ? QString::number(*v) : u"?"_s; };
    const QStringList switches = d.modeFiles();
    const QList<FanDriver::Mode> modes = d.modes();
    for (int i = 0; i < switches.size(); ++i) {
        if (s.zeroIsAutomatic) out << t(u"  %1 = %2 now (0 is automatic)"_s).arg(switches[i], now(switches[i])) << Qt::endl;
        else if (modes[i] == FanDriver::Mode::Untold)
            out << t(u"  %1 can only be written: the driver never says what it is on (manual %2, automatic %3)"_s)
                       .arg(switches[i]).arg(s.manual).arg(s.autoValue) << Qt::endl;
        else out << t(u"  %1 = %2 now (manual %3, automatic %4)"_s).arg(switches[i], now(switches[i])).arg(s.manual).arg(s.autoValue) << Qt::endl;
    }
    for (int i = 0; i < s.fans.size(); ++i) {
        QStringList speeds;
        for (const QString &f : d.speedFiles(i)) speeds << now(f);
        const auto rpm = d.rpm(i);
        out << u"  %1 (%2): %3%4"_s.arg(s.fans[i].name, s.fans[i].pwm, speeds.join(u' '),
                                        rpm ? u", %1 RPM"_s.arg(*rpm)
                                            : s.fans[i].rpm.isEmpty() ? t(u" (no \"rpm\" file: a fan that doesn't turn isn't noticed)"_s) : u", RPM ?"_s) << Qt::endl;
    }
    if (s.speed != JsonFanSpec::Speed::Target) {
        if (const auto r = d.range(0)) out << t(u"  lowest speed written: %1 % = %2 of %3"_s).arg(d.lowestPercent(0)).arg(r->low).arg(r->high) << Qt::endl;
        return;
    }
    for (int i = 0; i < s.fans.size(); ++i) {
        const auto r = d.range(i);
        out << (r ? t(u"  %1: written from %2 to %3 RPM"_s).arg(s.fans[i].name).arg(r->low).arg(r->high)
                  : t(u"  %1: the driver doesn't say which speeds it takes (fan<N>_min, fan<N>_max)"_s).arg(s.fans[i].name)) << Qt::endl;
    }
}

// What a fan plugin finds on this laptop and would write; false: its driver isn't here
bool checkFan(const Paths &paths, const JsonFanSpec &s, const Tr &t, QTextStream &out)
{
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
        if (!s.platform.isEmpty()) named << paths.sys(u"/devices/platform/"_s + s.platform);
        else for (const QString &h : sysfs::hwmonDirs(paths))
            if (sysfs::readText(h + u"/name"_s) == s.hwmonName) named << h;
        if (s.speed == JsonFanSpec::Speed::Clevo) out << t(u"  No Clevo fans here (/dev/tuxedo_io of the tuxedo-drivers)"_s) << Qt::endl;
        else if (named.isEmpty()) out << t(u"  No hwmon driver called \"%1\" here"_s).arg(s.hwmonName) << Qt::endl;
        for (const QString &h : named) {
            QStringList missing;
            for (const QString &x : FanDriver::needs(s)) if (!exists(h, x)) missing << x;
            if (!missing.isEmpty()) out << t(u"  %1 lacks: %2"_s).arg(h, missing.join(u", "_s)) << Qt::endl;
        }
        if (!fits) out << t(u"  (the match leaves this laptop out)"_s) << Qt::endl;
        out << t(u"Its driver isn't on this laptop: Solwind wouldn't use it here."_s) << Qt::endl;
        return false;
    }
    const FanDriver d(s, paths);
    out << t(u"  driver: %1"_s).arg(dir) << Qt::endl;
    checkFiles(d, t, out);
    out << t(u"  trust here: %1"_s).arg(JsonFanSpec::trustName(s.trustHere(paths))) << Qt::endl;
    if (s.driverKnowsBoards && !s.testedHere(paths))
        out << t(u"  (the driver supports this board; it was tested on: %1)"_s).arg(s.testedBoards.join(u", "_s)) << Qt::endl;
    return true;
}
}

int probe::runProbe(const Paths &paths, const QString &outDir, const QString &lang, const I18n &i18n, QTextStream &out, QTextStream &err)
{
    const auto t = [&](const QString &s) { return i18n.tIn(lang, s); };
    QStringList notes;
    QList<plugindraft::Draft> ds = plugindraft::fans(paths, &notes, t);
    ds += plugindraft::keyboard(paths, &notes, t);
    for (const QString &n : notes) err << n << Qt::endl;
    if (ds.isEmpty()) {
        // (NBFC only where the kernel has nothing for these fans: two programs on them would fight)
        const QStringList drivers = plugindraft::fanDrivers(paths);
        if (drivers.isEmpty())
            err << t(u"No fan driver that takes speeds in /sys/class/hwmon, and no keyboard light a JSON plugin can describe on this laptop. NBFC can drive fans that only the embedded controller knows, if it has a config for this laptop (docs/PLUGINS.md)."_s) << Qt::endl;
        else
            err << t(u"The kernel has a fan driver for this laptop (%1), but no draft can be made for it: the reason is above. Please report it with what solwind report prints, so that Solwind can learn it."_s).arg(drivers.join(u", "_s)) << Qt::endl;
        return 1;
    }
    for (const plugindraft::Draft &d : ds) {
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
    err << Qt::endl << t(u"Next: go through the items to check, then solwind plugin check <file>. A fan plugin: solwind helper install <file> and solwind helper test <Brand>/<name>, then solwind plugin measure <file> for its minPercent. A keyboard plugin: put it in ~/.local/share/solwind/plugins/<Brand>/ and solwind restart (docs/PLUGINS.md)."_s) << Qt::endl;
    return 0;
}

int probe::runCheck(const Paths &paths, const QString &file, const QString &helperDir, const QString &lang, const I18n &i18n,
                    QTextStream &out, QTextStream &err)
{
    const auto t = [&](const QString &s) { return i18n.tIn(lang, s); };
    QString why;
    const auto text = JsonPluginFile::read(file, &why);
    if (!text) { err << t(u"Can't read %1"_s).arg(file) << u": "_s << why << Qt::endl; return 1; }
    const QString id = QJsonDocument::fromJson(*text).object().value(u"id"_s).toString();
    if (!validPluginId(id)) {
        err << t(u"Not valid: its \"id\" must be <Brand>/<name>"_s) << Qt::endl;
        return 1;
    }
    const auto j = JsonPlugin::parse(*text, id, &why);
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
    if (!j->service().isEmpty()) {
        const bool here = !QStandardPaths::findExecutable(j->service()).isEmpty();
        out << (here ? t(u"  drives the fans through the program %1"_s) : t(u"  its program %1 isn't installed here"_s)).arg(j->service()) << Qt::endl;
        return here ? 0 : 3;
    }
    if (!checkFan(paths, j->fanSpec(), t, out)) return 3;
    const auto theirs = JsonPluginFile::read(helperDir + u'/' + id + u".plugin.json"_s, &why);
    if (!theirs) out << t(u"  not installed for the fan helper (solwind helper install %1)"_s).arg(file) << Qt::endl;
    else if (*theirs == *text) out << t(u"  installed for the fan helper, the same file"_s) << Qt::endl;
    else out << t(u"  installed for the fan helper, but another version of it (solwind helper install %1)"_s).arg(file) << Qt::endl;
    return 0;
}
