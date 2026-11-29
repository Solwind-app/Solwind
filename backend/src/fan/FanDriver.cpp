// SAFETY: only plain file names from the spec, inside the folder of the hwmon driver it names; only whole numbers:
// the spec's manual/auto values and speeds clamped to [minPercent, 100] % of pwmMax.
#include "FanDriver.h"

#include "plugins/Sysfs.h"

#include <QFileInfo>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

FanDriver::FanDriver(JsonFanSpec spec, Paths paths) : m_spec(std::move(spec)), m_paths(std::move(paths))
{
    m_dir = find(m_spec, m_paths);
}

QString FanDriver::find(const JsonFanSpec &spec, const Paths &paths)
{
    for (auto it = spec.dmi.begin(); it != spec.dmi.end(); ++it)
        if (!it.value().contains(sysfs::dmi(paths, it.key()))) return QString();
    QStringList files = spec.hwmonFiles;
    for (int i = 0; i < spec.fans.size(); ++i) files << spec.fans[i].pwm << spec.modeOf(i);
    files.removeDuplicates();
    return sysfs::findHwmon(paths, spec.hwmonName, files);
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
    return !m_dir.isEmpty() && sysfs::readText(m_dir + u"/name"_s) == m_spec.hwmonName
        && QFileInfo::exists(m_dir + u'/' + modeFiles().first());
}

int FanDriver::pwmOf(int percent) const
{
    const int floor = int(std::ceil(m_spec.minPercent * m_spec.pwmMax / 100.0));
    return std::clamp(int(std::lround(std::clamp(percent, 0, 100) * m_spec.pwmMax / 100.0)), floor, m_spec.pwmMax);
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
    for (const JsonFanSpec::Fan &f : m_spec.fans) out << f.pwm;
    out.removeDuplicates();
    return out;
}

bool FanDriver::put(const QString &file, int value, QString *error) const
{
    return sysfs::write(m_dir + u'/' + file, QByteArray::number(value), error);
}

FanDriver::Problem FanDriver::apply(const QList<int> &pct, QList<int> &mode, bool writable, bool nbfc, QString *error) const
{
    // Never into a folder that isn't this driver's any more (a reload gave its hwmon number to another one)
    if (!sameDriver()) return Problem::NotThere;
    const bool anySpeed = std::any_of(pct.begin(), pct.end(), [](int p) { return p >= 0; });
    // Back to the firmware only needs the permission, NBFC or not: it never leaves a fan slower than the firmware would
    if (anySpeed && nbfc) return Problem::Nbfc;
    if (!writable) return Problem::NotWritable;
    const QStringList modes = modeFiles();
    if (m_spec.sharedMode()) {
        if (!anySpeed) {
            if (!put(modes[0], m_spec.autoValue, error)) return Problem::WriteFailed;
            mode[0] = m_spec.autoValue;
            return Problem::None;
        }
        if (mode[0] != m_spec.manual) {
            if (!put(modes[0], m_spec.manual, error)) return Problem::WriteFailed;
            mode[0] = m_spec.manual;
        }
        const int top = *std::max_element(pct.begin(), pct.end());
        for (int i = 0; i < pct.size(); ++i) {
            if (put(m_spec.fans[i].pwm, pwmOf(pct[i] < 0 ? top : pct[i]), error)) continue;
            // Not left in manual mode at a speed nobody chose
            QString ignored;
            if (put(modes[0], m_spec.autoValue, &ignored)) mode[0] = m_spec.autoValue;
            return Problem::WriteFailed;
        }
        return Problem::None;
    }
    for (int i = 0; i < pct.size(); ++i) {
        if (pct[i] < 0) {
            if (mode[i] == m_spec.autoValue) continue;
            if (!put(modes[i], m_spec.autoValue, error)) return Problem::WriteFailed;
            mode[i] = m_spec.autoValue;
            continue;
        }
        if (mode[i] != m_spec.manual) {
            if (!put(modes[i], m_spec.manual, error)) return Problem::WriteFailed;
            mode[i] = m_spec.manual;
        }
        if (put(m_spec.fans[i].pwm, pwmOf(pct[i]), error)) continue;
        QString ignored;
        if (put(modes[i], m_spec.autoValue, &ignored)) mode[i] = m_spec.autoValue;
        return Problem::WriteFailed;
    }
    return Problem::None;
}

QStringList FanDriver::handBackLeftManual() const
{
    QStringList done;
    if (!sameDriver()) return done;
    for (const QString &f : modeFiles())
        if (sysfs::readInt(m_dir + u'/' + f) == m_spec.manual) {
            QString e;
            if (put(f, m_spec.autoValue, &e)) done << f;
        }
    return done;
}

QStringList FanDriver::handBackCommand() const
{
    if (m_dir.isEmpty()) return {};
    // (the value is a whole number 0-9 checked when the file was read; the files are plain names in the folder)
    QStringList out{ u"sh"_s, u"-c"_s, u"for f; do echo %1 > \"$f\"; done"_s.arg(m_spec.autoValue), u"sh"_s };
    for (const QString &f : modeFiles()) out << m_dir + u'/' + f;
    return out;
}
