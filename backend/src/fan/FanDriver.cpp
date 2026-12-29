// SAFETY: only plain file names from the spec, inside the folder of the hwmon driver it names (or msi-ec's platform
// folder, where only cooler_boost is ever written, "on" or "off"); else only whole numbers:
// the spec's manual/auto/reset values and speeds clamped to range(), which has no value that means automatic.
#include "FanDriver.h"

#include "ClevoFans.h"
#include "plugins/Sysfs.h"

#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cmath>
#include <utility>

using namespace Qt::StringLiterals;

using Speed = JsonFanSpec::Speed;

namespace {
QString point(const QString &speedFile, int n) { return QString(speedFile).replace(u"{p}"_s, QString::number(n)); }
// fan<N>_min / fan<N>_max of a fan<N>_target or fan<N>_input
QString limitFile(const QString &fanFile, const QString &which) { return fanFile.section(u'_', 0, 0) + which; }
int channel(const JsonFanSpec::Fan &fan) { return fan.pwm.back().digitValue() - 1; }     // (Speed::Clevo: "fan1" is 0)
int stepUp(int value, int step) { return (value + step - 1) / step * step; }
}

FanDriver::FanDriver(JsonFanSpec spec, Paths paths) : m_spec(std::move(spec)), m_paths(std::move(paths))
{
    m_dir = find(m_spec, m_paths);
    if (m_dir.isEmpty()) return;
    const auto missing = std::find_if(m_spec.fans.begin(), m_spec.fans.end(), [this](const JsonFanSpec::Fan &f) {
        return f.optional && !QFileInfo::exists(m_dir + u'/' + point(f.pwm, 1));
    });
    m_spec.fans.erase(missing, m_spec.fans.end());
}

QString FanDriver::find(const JsonFanSpec &spec, const Paths &paths)
{
    for (auto it = spec.dmi.begin(); it != spec.dmi.end(); ++it)
        if (!it.value().contains(sysfs::dmi(paths, it.key()))) return QString();
    if (spec.speed == Speed::Clevo) return clevo::here(paths) ? clevo::folder(paths) : QString();
    const QStringList files = needs(spec);
    if (spec.platform.isEmpty()) return sysfs::findHwmon(paths, spec.hwmonName, files);
    const QString dir = paths.sys(u"/devices/platform/"_s + spec.platform);
    return std::all_of(files.begin(), files.end(), [&](const QString &f) { return QFileInfo::exists(dir + u'/' + f); }) ? dir : QString();
}

QStringList FanDriver::needs(const JsonFanSpec &spec)
{
    QStringList files = spec.hwmonFiles;
    for (int i = 0; i < spec.fans.size(); ++i) {
        if (spec.fans[i].optional) break;
        const QString &f = spec.fans[i].pwm;
        files << point(f, 1) << spec.modeOf(i);
        // (the driver's own board list is trusted only while a fan that stands still would show)
        if (spec.driverKnowsBoards) files << spec.fans[i].rpm;
        if (spec.speed == Speed::Target) files << limitFile(f, u"_min"_s) << limitFile(f, u"_max"_s);
    }
    files.removeDuplicates();
    return files;
}

bool FanDriver::relocate()
{
    if (sameDriver()) return false;
    const QString d = find(m_spec, m_paths);
    const bool moved = d != m_dir;
    m_dir = d;
    return moved;
}

bool FanDriver::sameDriver() const
{
    if (m_spec.speed == Speed::Clevo) return !m_dir.isEmpty() && clevo::here(m_paths);
    return !m_dir.isEmpty() && (!m_spec.platform.isEmpty() || sysfs::readText(m_dir + u"/name"_s) == m_spec.hwmonName)
        && QFileInfo::exists(m_dir + u'/' + modeFiles().first());
}

// ---------- what the files say ----------

// A mode file's or a speed file's number (msi-ec's switch: "on" is 1, "off" 0)
std::optional<qint64> FanDriver::value(const QString &file) const
{
    if (m_spec.speed == Speed::Clevo) return std::nullopt;
    if (m_spec.speed != Speed::Full) return sysfs::readInt(m_dir + u'/' + file);
    const QString text = sysfs::readText(m_dir + u'/' + file);
    return text == u"on"_s ? std::optional<qint64>(1) : text == u"off"_s ? std::optional<qint64>(0) : std::nullopt;
}

QByteArray FanDriver::text(int value) const
{
    return m_spec.speed == Speed::Full ? QByteArray(value ? "on" : "off") : QByteArray::number(value);
}

QList<FanDriver::Mode> FanDriver::modes() const
{
    if (m_spec.speed == Speed::Clevo) return QList<Mode>(m_spec.fans.size(), Mode::Untold);
    const auto read = [&](const QString &file) {
        const auto v = value(file);
        // (no read permission for anyone is how sysfs shows a write-only file: root can't read it either)
        if (!v) return QFile::permissions(m_dir + u'/' + file) & (QFile::ReadOwner | QFile::ReadGroup | QFile::ReadOther)
                       ? Mode::Unknown : Mode::Untold;
        if (*v == m_spec.autoValue) return m_distrusted.contains(file) ? Mode::Manual : Mode::Automatic;
        return m_spec.zeroIsAutomatic || *v == m_spec.manual ? Mode::Manual : Mode::Other;
    };
    if (m_spec.sharedMode()) return QList<Mode>(m_spec.fans.size(), read(m_spec.modeFile));
    QList<Mode> out;
    for (int i = 0; i < m_spec.fans.size(); ++i) out << read(m_spec.modeOf(i));
    return out;
}

std::optional<double> FanDriver::written(int fan) const
{
    const auto v = sysfs::readInt(m_dir + u'/' + point(m_spec.fans[fan].pwm, 1));
    const auto r = range(fan);
    return v && r ? std::optional(std::clamp(double(*v) * 100.0 / r->high, 0.0, 100.0)) : std::nullopt;
}

std::optional<double> FanDriver::speed(int fan) const
{
    if (m_spec.speed == Speed::Pwm) return written(fan);
    if (m_spec.speed == Speed::Full) return std::nullopt;
    if (m_spec.speed == Speed::Clevo) {
        const auto said = told(fan);
        return said ? std::optional(said->percent) : std::nullopt;
    }
    const auto now = rpm(fan);
    const auto top = now ? sysfs::readInt(m_dir + u'/' + limitFile(m_spec.fans[fan].rpm, u"_max"_s)) : std::nullopt;
    return top && *top > 0 ? std::optional(std::clamp(double(*now) * 100.0 / double(*top), 0.0, 100.0)) : std::nullopt;
}

std::optional<FanDriver::Told> FanDriver::told(int fan) const
{
    if (m_spec.speed != Speed::Clevo) return std::nullopt;
    const auto r = clevo::read(m_paths, channel(m_spec.fans[fan]));
    return r ? std::optional(Told{ r->duty * 100.0 / clevo::highestDuty, double(r->celsius) }) : std::nullopt;
}

std::optional<qint64> FanDriver::rpm(int fan) const
{
    const QString &file = m_spec.fans[fan].rpm;
    if (file.isEmpty()) return std::nullopt;
    if (m_spec.rpmHwmon.isEmpty()) return sysfs::readInt(m_dir + u'/' + file);
    // (looked up again when it isn't there any more: a reload can give it another number)
    if (m_rpmDir.isEmpty() || !QFileInfo::exists(m_rpmDir + u'/' + file)) m_rpmDir = sysfs::findHwmon(m_paths, m_spec.rpmHwmon, { file });
    return m_rpmDir.isEmpty() ? std::nullopt : sysfs::readInt(m_rpmDir + u'/' + file);
}

bool FanDriver::standsStill() const
{
    bool known = false;
    for (int i = 0; i < m_spec.fans.size(); ++i) {
        const auto now = rpm(i);
        if (now.value_or(0) != 0) return false;
        known = known || now;
    }
    return known;
}

QList<int> FanDriver::runsAt(const QList<int> &pct) const
{
    if (!m_spec.sharedMode()) return pct;
    const int top = *std::max_element(pct.begin(), pct.end());
    QList<int> out = pct;
    for (int &p : out) if (p < 0) p = top;
    return out;
}

// ---------- writing ----------

std::optional<FanDriver::Range> FanDriver::range(int fan) const
{
    Range r{ 0, m_spec.pwmMax };
    if (m_spec.speed == Speed::Target) {
        const QString &f = m_spec.fans[fan].pwm;
        const auto low = sysfs::readInt(m_dir + u'/' + limitFile(f, u"_min"_s)), high = sysfs::readInt(m_dir + u'/' + limitFile(f, u"_max"_s));
        if (!low || !high || *low < 0 || *high < 1 || *low > *high || *high > 65535) return std::nullopt;
        const auto step = sysfs::readInt(m_dir + u'/' + limitFile(f, u"_div"_s));
        if (step && *step > 1 && *step <= *high) r.step = int(*step);
        r.low = int(*low);
        r.high = int(*high) / r.step * r.step;
    }
    r.low = std::max(r.low, int(std::ceil(m_spec.minPercent * r.high / 100.0)));
    if (m_spec.zeroIsAutomatic) r.low = std::max(r.low, 1);
    if (m_spec.speed == Speed::Clevo) r.low = std::max(r.low, clevo::lowestDuty);
    r.low = std::min(stepUp(r.low, r.step), r.high);
    return r;
}

std::optional<int> FanDriver::valueOf(int fan, int percent) const
{
    const auto r = range(fan);
    if (!r) return std::nullopt;
    return std::clamp(stepUp(int(std::lround(std::clamp(percent, 0, 100) * r->high / 100.0)), r->step), r->low, r->high);
}

int FanDriver::lowestPercent(int fan) const
{
    const auto r = range(fan);
    return r ? std::max(m_spec.minPercent, int(qint64(r->low) * 100 / r->high)) : m_spec.minPercent;
}

QStringList FanDriver::speedFiles(int fan) const
{
    const QString &f = m_spec.fans[fan].pwm;
    if (m_spec.speed == Speed::Clevo) return { clevo::deviceFile };
    if (m_spec.speed != Speed::Curve) return { f };
    QStringList out;
    for (int n = 1; n <= 32 && QFileInfo::exists(m_dir + u'/' + point(f, n)); ++n) out << point(f, n);
    return out;
}

QStringList FanDriver::modeFiles() const
{
    if (m_spec.sharedMode()) return { m_spec.modeFile };
    QStringList out;
    for (int i = 0; i < m_spec.fans.size(); ++i) out << m_spec.modeOf(i);
    return out;
}

QStringList FanDriver::writeFiles() const
{
    QStringList out = modeFiles();
    for (int i = 0; i < m_spec.fans.size(); ++i) out << speedFiles(i);
    out.removeDuplicates();
    return out;
}

bool FanDriver::put(const QString &file, int value, QString *error) const
{
    return sysfs::write(m_dir + u'/' + file, text(value), error);
}

// A channel no fan of the plugin names gets the highest speed of the others, as TUXEDO's program writes it to all three
// (tuxedo-control-center a28e9aa, FanControlWorker.ts 294-314): should there be a fan, it doesn't stand still
bool FanDriver::putClevo(const QList<int> &run, QString *error) const
{
    std::array<int, 3> duty{};
    for (int i = 0; i < run.size(); ++i) duty[channel(m_spec.fans[i])] = *valueOf(i, run[i]);
    const int top = *std::max_element(duty.begin(), duty.end());
    for (int &d : duty) if (!d) d = top;
    return clevo::set(m_paths, duty, error);
}

FanDriver::Problem FanDriver::apply(const QList<int> &pct, QList<Mode> &mode, bool writable, bool nbfc, QString *error)
{
    // Never into a folder that isn't this driver's any more (a reload gave its hwmon number to another one)
    if (!sameDriver()) return Problem::NotThere;
    const bool anySpeed = std::any_of(pct.begin(), pct.end(), [](int p) { return p >= 0; });
    // Back to the firmware only needs the permission, NBFC or not: it never leaves a fan slower than the firmware would
    if (anySpeed && nbfc) return Problem::Nbfc;
    if (!writable) return Problem::NotWritable;
    const QList<int> run = runsAt(pct);
    // (a fan that fails doesn't keep the others from their speed: it may be the safety limit's)
    bool ok = true;
    QString why;
    const auto failed = [&] { if (std::exchange(ok, false)) *error = why; };
    // The fans that go back first: asus-wmi's automatic takes the other fans back too, they are written after it then
    for (const QList<int> &fans : groups()) {
        if (run[fans.first()] >= 0) continue;
        // (not written again where it is: hp-wmi's firmware may count its two minutes from the start each time. As it reads
        // now, too: mode can be some seconds old, and another program may have switched it)
        const bool there = mode[fans.first()] == Mode::Automatic && modes()[fans.first()] == Mode::Automatic;
        if (!there && !release(fans, mode, &why)) failed();
    }
    QList<QList<int>> driven;
    for (const QList<int> &fans : groups()) {
        if (run[fans.first()] < 0) continue;
        if (drive(fans, run, mode, &why)) { driven << fans; continue; }
        failed();
        // (it went to automatic, and on asus-wmi took the ones before it along: written again)
        for (const QList<int> &before : driven) if (!drive(before, run, mode, &why)) failed();
    }
    return ok ? Problem::None : Problem::WriteFailed;
}

QList<QList<int>> FanDriver::groups() const
{
    QList<QList<int>> out;
    for (int i = 0; i < m_spec.fans.size(); ++i) {
        if (i == 0 || !m_spec.sharedMode()) out << QList<int>();
        out.last() << i;
    }
    return out;
}

bool FanDriver::release(const QList<int> &fans, QList<Mode> &mode, QString *error)
{
    const bool took = putAutomatic(m_spec.modeOf(fans.first()), error);
    for (int i : fans) mode[i] = took ? Mode::Automatic : Mode::Manual;
    return took;
}

void FanDriver::distrust(const QStringList &files)
{
    for (const QString &f : modeFiles()) if (files.contains(f) && !m_distrusted.contains(f)) m_distrusted << f;
}

// A curve written over: the factory one is read back (reset), given to the firmware (manual), and left to it (reset).
// Not reset alone: on a laptop without a thermal policy asus-wmi's "automatic" writes nothing to the firmware (v7.2,
// fan_curve_enable_store: fan_curve_write returns for a curve that isn't enabled), and the last curve would stay. So
// when one of the three fails, "automatic" is written all the same, and still not taken for done
bool FanDriver::putAutomatic(const QString &modeFile, QString *error)
{
    const bool took = m_spec.speed == Speed::Clevo ? clevo::automatic(m_paths, error)
        : !m_spec.reset ? put(modeFile, m_spec.autoValue, error)
        : put(modeFile, *m_spec.reset, error) && put(modeFile, m_spec.manual, error) && put(modeFile, *m_spec.reset, error);
    if (took) { m_distrusted.removeAll(modeFile); return true; }
    distrust({ modeFile });
    QString ignored;
    if (m_spec.reset) put(modeFile, m_spec.autoValue, &ignored);
    return false;
}

bool FanDriver::drive(const QList<int> &fans, const QList<int> &run, QList<Mode> &mode, QString *error)
{
    const QString modeFile = m_spec.modeOf(fans.first());
    const auto switchOn = [&] {
        if (!m_spec.zeroIsAutomatic && m_spec.speed != Speed::Clevo && !put(modeFile, m_spec.manual, error)) return false;
        for (int i : fans) mode[i] = Mode::Manual;
        m_distrusted.removeAll(modeFile);
        return true;
    };
    // (a curve's points count only once "manual" is written after them, each time)
    const bool switchLast = m_spec.speed == Speed::Curve || m_spec.speed == Speed::Clevo || m_spec.zeroIsAutomatic;
    const auto speeds = [&] {
        if (m_spec.speed == Speed::Clevo) return putClevo(run, error);
        for (int i : fans) {
            const auto value = valueOf(i, run[i]);
            if (!value) {
                const QString &f = m_spec.fans[i].pwm;
                *error = u"%1 / %2 don't say which speeds this fan takes"_s.arg(limitFile(f, u"_min"_s), limitFile(f, u"_max"_s));
                return false;
            }
            for (const QString &f : speedFiles(i)) if (!put(f, *value, error)) return false;
        }
        return true;
    };
    // (refused automatic is no "manual" for the driver: hp-wmi takes no speed then)
    const bool switchFirst = !switchLast && (mode[fans.first()] != Mode::Manual || m_distrusted.contains(modeFile));
    if ((!switchFirst || switchOn()) && speeds() && (!switchLast || switchOn())) return true;
    // Not left in manual mode at a speed nobody chose (also when the switch failed: a mode file that doesn't tell may be on
    // manual already)
    QString ignored;
    release(fans, mode, &ignored);
    return false;
}

// (a curve: its points wait for the switch under "automatic", and the curve before them may still run)
bool FanDriver::provesAutomatic(const QString &modeFile, std::optional<qint64> value) const
{
    return value == m_spec.autoValue && m_spec.speed != Speed::Curve && !m_distrusted.contains(modeFile);
}

QStringList FanDriver::handBack()
{
    QStringList failed;
    for (const QString &f : modeFiles()) {
        QString why;
        if (!provesAutomatic(f, value(f)) && !putAutomatic(f, &why)) failed << f + u": "_s + why;
    }
    return failed;
}

FanDriver::LeftManual FanDriver::handBackLeftManual()
{
    LeftManual out;
    if (!sameDriver()) return out;
    for (const QString &f : modeFiles()) {
        const auto v = value(f);
        // (a mode of neither kind isn't Solwind's: another program's, or the driver's full speed)
        const bool other = v && !m_spec.zeroIsAutomatic && m_spec.speed != Speed::Curve && *v != m_spec.manual && *v != m_spec.autoValue;
        if (provesAutomatic(f, v) || other) continue;
        QString why;
        if (putAutomatic(f, &why)) out.done << f;
        else out.failed << f + u": "_s + why;
    }
    return out;
}

QStringList FanDriver::handBackCommand() const
{
    if (m_dir.isEmpty() || m_spec.speed == Speed::Clevo) return {};    // (a command, no file: only the fan helper drives it)
    // (the values are whole numbers 0-9 checked when the file was read, or "off"; the files are plain names in the folder)
    const QString one = !m_spec.reset ? u"echo %1 > \"$f\" || r=1"_s.arg(QString::fromLatin1(text(m_spec.autoValue)))
        // (putAutomatic(), step by step)
        : u"{ echo %1 > \"$f\" && echo %2 > \"$f\" && echo %1 > \"$f\"; } || { echo %3 > \"$f\"; r=1; }"_s
              .arg(*m_spec.reset).arg(m_spec.manual).arg(m_spec.autoValue);
    QStringList out{ u"sh"_s, u"-c"_s, u"r=0; for f; do %1; done; exit $r"_s.arg(one), u"sh"_s };
    for (const QString &f : modeFiles()) out << m_dir + u'/' + f;
    return out;
}
