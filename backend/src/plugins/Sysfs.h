#pragma once

#include "core/Paths.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <optional>

// Small /sys helpers every plugin needs (SDK): short reads and writes of driver files, finding a hwmon driver by its
// name, the CPU temperature. Paths go through Paths::sys() so the tests' fake /sys works the same. Nothing here is
// slow: a driver file is read or written in place.
namespace sysfs {
// The file's text, trimmed; "" if it can't be read (at most maxBytes)
QString readText(const QString &path, int maxBytes = 256);
// A whole number in the file; nullopt if it can't be read or isn't one
std::optional<qint64> readInt(const QString &path);
// Writes value to an existing driver file (never creates one). false and *error (the system's message) if it failed.
bool write(const QString &path, const QByteArray &value, QString *error = nullptr);
// The /sys/class/hwmon/hwmon<n> folders, by n (hwmon2 before hwmon10)
QStringList hwmonDirs(const Paths &paths);
// The first /sys/class/hwmon/hwmon<n> (lowest n) whose name file is `name` and that has every file in `files`; ""
QString findHwmon(const Paths &paths, const QString &name, const QStringList &files = {});
// The CPU package temperature file (coretemp, k10temp or zenpower temp1_input), "" if there is none
QString cpuTempFile(const Paths &paths);
// A temperature file in millidegrees as °C; NaN if it can't be read
double readMilliCelsius(const QString &path);
// Every file dir/<f> exists and this user may write it
bool allWritable(const QString &dir, const QStringList &files);
// The NBFC service runs (its pid file names a live process): a fan plugin that drives the fans itself must not then
bool nbfcRuns(const Paths &paths);
// A DMI field of this laptop (/sys/class/dmi/id/<field>: sys_vendor, product_name, board_name ...), "" if none
QString dmi(const Paths &paths, const QString &field);
}
