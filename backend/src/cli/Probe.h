#pragma once

// solwind plugin probe / check (docs/PLUGINS.md "Starting from this laptop"): they only read /sys, never write.
//  - probe: for every hwmon driver with fan speed files (pwm<N>), a JSON fan plugin draft for this laptop. What it read
//    is said apart from what has to be checked: the lowest safe speed can't be read (the draft says 100 %, the safe
//    side), the automatic mode's value is what the mode file says now.
//  - check: a .plugin.json file read the way solwindd reads it, and what it finds on this laptop.
// The meanings of the hwmon files are the kernel's (Documentation/ABI/testing/sysfs-class-hwmon): pwm<N> 0-255,
// pwm<N>_enable 0 full speed / 1 manual / 2+ automatic, fan<N>_input RPM, temp<N>_input millidegrees.

#include "core/Paths.h"

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

class I18n;
class QTextStream;

namespace probe {
struct Draft {
    QString dir;               // the hwmon folder
    QString id;                // <Brand>/<name>, from the laptop's vendor and the driver
    QByteArray json;           // the draft, a valid .plugin.json (it parses)
    QStringList read;          // what it is sure of: read from the files, or the kernel's meaning
    QStringList verify;        // what the user has to find out before trusting it
};
// Every hwmon driver with at least one fan it could describe; "notes": the ones it couldn't, and why
QList<Draft> drafts(const Paths &paths, QStringList *notes, const std::function<QString(const QString &)> &t = {});
// The keyboard light Solwind's detection finds, as a JSON keyboard plugin draft (at most one: the light it would use)
QList<Draft> keyboardDrafts(const Paths &paths, QStringList *notes, const std::function<QString(const QString &)> &t = {});
// solwind plugin probe [--out <folder>]: the drafts on stdout (or written into <folder>/<Brand>/<name>.plugin.json,
// never over an existing file), what was read and what to check on stderr. 0 drafts made, 1 none.
int runProbe(const Paths &paths, const QString &outDir, const QString &lang, const I18n &i18n, QTextStream &out, QTextStream &err);
// solwind plugin check <file>: 0 valid and its driver is here, 1 not valid, 3 valid but its driver isn't on this laptop.
// helperDir: the fan helper's plugin folder (is it installed there, the same file?)
int runCheck(const Paths &paths, const QString &file, const QString &helperDir, const QString &lang, const I18n &i18n,
             QTextStream &out, QTextStream &err);
}
