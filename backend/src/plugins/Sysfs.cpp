#include "Sysfs.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <limits>

using namespace Qt::StringLiterals;

namespace sysfs {

QString readText(const QString &path, int maxBytes)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(maxBytes)).trimmed() : QString();
}

std::optional<qint64> readInt(const QString &path)
{
    bool ok = false;
    const qint64 v = readText(path).toLongLong(&ok);
    return ok ? std::optional<qint64>(v) : std::nullopt;
}

bool write(const QString &path, const QByteArray &value, QString *error)
{
    QFile f(path);
    if (!f.exists()) {
        if (error) *error = u"%1 doesn't exist"_s.arg(path);
        return false;
    }
    if (f.open(QIODevice::WriteOnly | QIODevice::ExistingOnly) && f.write(value) == value.size()) {
        f.close();
        if (f.error() == QFile::NoError) return true;
    }
    if (error) *error = f.errorString();
    return false;
}

namespace {
// hwmon<n> folders, by n (hwmon2 before hwmon10)
QStringList hwmons(const Paths &paths)
{
    const QDir d(paths.sys(u"/class/hwmon"_s));
    QStringList l = d.entryList({ u"hwmon*"_s }, QDir::Dirs | QDir::NoDotAndDotDot);
    std::sort(l.begin(), l.end(), [](const QString &a, const QString &b) { return a.mid(5).toInt() < b.mid(5).toInt(); });
    for (QString &e : l) e = d.filePath(e);
    return l;
}
}

QString findHwmon(const Paths &paths, const QString &name, const QStringList &files)
{
    for (const QString &h : hwmons(paths)) {
        if (readText(h + u"/name"_s) != name) continue;
        if (std::all_of(files.begin(), files.end(), [&](const QString &f) { return QFileInfo::exists(h + u'/' + f); }))
            return h;
    }
    return QString();
}

QString cpuTempFile(const Paths &paths)
{
    for (const QString &h : hwmons(paths)) {
        const QString n = readText(h + u"/name"_s);
        // (zenpower: an out-of-tree k10temp for Zen, temp1 is Tdie. Sensors.cpp shows the same drivers as the CPU)
        if ((n == u"coretemp"_s || n == u"k10temp"_s || n == u"zenpower"_s) && QFileInfo::exists(h + u"/temp1_input"_s))
            return h + u"/temp1_input"_s;
    }
    return QString();
}

double readMilliCelsius(const QString &path)
{
    const auto v = path.isEmpty() ? std::nullopt : readInt(path);
    return v ? double(*v) / 1000.0 : std::numeric_limits<double>::quiet_NaN();
}

bool allWritable(const QString &dir, const QStringList &files)
{
    if (dir.isEmpty()) return false;
    return std::all_of(files.begin(), files.end(), [&](const QString &f) {
        const QFileInfo i(dir + u'/' + f);
        return i.exists() && i.isWritable();
    });
}

bool nbfcRuns(const Paths &paths)
{
    const QString pid = readText(paths.nbfc(u"/run/nbfc_service.pid"_s));
    static const QRegularExpression number(u"^[0-9]+$"_s);
    return number.match(pid).hasMatch() && QFileInfo::exists(u"/proc/"_s + pid);
}

QString dmi(const Paths &paths, const QString &field)
{
    return readText(paths.sys(u"/class/dmi/id/"_s + field));
}

}
