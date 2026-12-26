#pragma once

// JSON plugin drafts for this laptop (solwind plugin probe, Daemon.ProbePlugins; docs/PLUGINS.md "Starting from this
// laptop"): for every hwmon driver with fan speed files, and the keyboard light. They only read /sys. What was
// read is said apart from what has to be checked: the lowest safe speed can't be read (the draft says 100 %, the safe
// side), the automatic mode's value is what the mode file says now. Files other than pwm<N> mean something else in each
// driver: a draft only for the drivers whose sources were read, the others are named without one.
// The meanings of the hwmon files are the kernel's (Documentation/ABI/testing/sysfs-class-hwmon): pwm<N> 0-255,
// pwm<N>_enable 0 full speed / 1 manual / 2+ automatic, fan<N>_input RPM, temp<N>_input millidegrees.

#include "Paths.h"

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

namespace plugindraft {
struct Draft {
    QString dir;               // the hwmon folder
    QString id;                // <Brand>/<name>, from the laptop's vendor and the driver
    QByteArray json;           // the draft, a valid .plugin.json (it parses)
    QStringList read;          // what it is sure of: read from the files, or the kernel's meaning
    QStringList verify;        // what the user has to find out before trusting it
};
// Every hwmon driver with at least one fan it could describe; "notes": the ones it couldn't, and why
QList<Draft> fans(const Paths &paths, QStringList *notes, const std::function<QString(const QString &)> &t = {});
// The hwmon drivers here that take something for a fan (a speed, a mode, a curve), draft or not: their names
QStringList fanDrivers(const Paths &paths);
// The keyboard light Solwind's detection finds, as a JSON keyboard plugin draft (at most one: the light it would use)
QList<Draft> keyboard(const Paths &paths, QStringList *notes, const std::function<QString(const QString &)> &t = {});
// The hwmon folders, by number
QStringList hwmonDirs(const Paths &paths);
}
