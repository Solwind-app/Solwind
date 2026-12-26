#pragma once

// solwind plugin probe / check (docs/PLUGINS.md "Starting from this laptop"): they only read /sys, never write to it.
//  - probe: JSON plugin drafts for this laptop's fans and keyboard light (core/PluginDraft), and what to check in them.
//  - check: a .plugin.json file read the way solwindd reads it, and what it finds on this laptop.

#include "core/Paths.h"

#include <QString>

class I18n;
class QTextStream;

namespace probe {
// solwind plugin probe [--out <folder>]: the drafts on stdout (or written into <folder>/<Brand>/<name>.plugin.json,
// never over an existing file), what was read and what to check on stderr. 0 drafts made, 1 none.
int runProbe(const Paths &paths, const QString &outDir, const QString &lang, const I18n &i18n, QTextStream &out, QTextStream &err);
// solwind plugin check <file>: 0 valid and its driver is here, 1 not valid, 3 valid but its driver isn't on this laptop.
// helperDir: the fan helper's plugin folder (is it installed there, the same file?)
int runCheck(const Paths &paths, const QString &file, const QString &helperDir, const QString &lang, const I18n &i18n,
             QTextStream &out, QTextStream &err);
}
