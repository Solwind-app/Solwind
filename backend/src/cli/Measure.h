#pragma once

// solwind plugin measure <file> (docs/PLUGINS.md "The lowest speed"): finds the lowest speed an untested fan plugin's
// fans really run at, on this laptop, and offers to write it into the user's file as "minPercent". From 100 % down in
// steps to 30 %, through solwind-helper, whose rules hold whatever happens here (docs/HELPER.md "Measuring"): what this
// checks itself is there to say early and in words what is wrong.

#include "core/Paths.h"

#include <QByteArray>
#include <QString>

#include <functional>
#include <optional>

class I18n;
class QTextStream;

namespace measure {
struct Options {
    Paths paths;
    QString file;                                         // the user's .plugin.json
    QString helperDir;                                    // the fan helper's plugin folder: it must have the same file
    QString lang;
    std::function<bool(const QString &question)> yes;     // asks; true: the user said yes
    std::function<void(int ms)> wait;                     // that long, with the event loop running (tests: by their clock)
    std::function<bool()> sleeps;                         // the computer is about to sleep (it waits until this has ended)
};
// 0: measured (and written, if the user wanted it); 1: no result, the file is as it was
int run(const Options &options, const I18n &i18n, QTextStream &out, QTextStream &err);
// The file's text with another fan.minPercent and every other byte as it was; nullopt: its place isn't clear
std::optional<QByteArray> withMinPercent(const QByteArray &json, int percent);
}
