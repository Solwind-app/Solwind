#pragma once

#include "Paths.h"

#include <QString>

// The keyboard light detection: reads /sys only and answers one line per fact ("led|<name>|<driver>|<path>",
// "v|<light>|<file>|<value>", "w|..." writable, "x|..." exists, "rule|...", "dmi|...", "usb|..."), which KeyboardParse
// reads. It does what the shell script it replaced did, in its order: globs sorted by the locale's collation, a file's
// first line without leading/trailing spaces and tabs, and a failed read keeps the earlier value (the light loop never
// resets it). Runs on the keyboard's I/O thread: reading a light's file can go into its driver.
namespace KeyboardScan {
QString scan(const Paths &paths);
}
