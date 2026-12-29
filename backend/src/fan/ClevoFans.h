#pragma once

// The fans of a laptop built by Clevo ("interface": "clevo"), through /dev/tuxedo_io of the tuxedo-drivers (out of the
// kernel's tree). The only place that knows its path and its ioctls. No RPM, no mode to read back, and no watchdog: a speed
// stays until automatic is asked for. Root only (devtmpfs makes it 0600): solwindd reads through the fan helper.
// Read in tuxedo-drivers be20bb8 (src/tuxedo_io/tuxedo_io.c) and TUXEDO's own program, tuxedo-control-center a28e9aa
// (src/native-lib/tuxedo_io_lib/nb01_device.hh); tried on no laptop yet.

#include "core/Paths.h"

#include <QString>

#include <array>
#include <optional>

namespace clevo {
inline const QString deviceFile = QStringLiteral("tuxedo_io");
QString folder(const Paths &paths);        // /dev
struct Reading { int duty, celsius; };     // duty: 0-255
// The driver turns less than 12.5 % into 0, a fan that stands still, and less than 63 into 63 (tuxedo_io.c 363-375)
constexpr int lowestDuty = 64, highestDuty = 255;

// The device is there and drives a Clevo, not a Uniwill (which it serves too). To whom it doesn't open: as far as the
// firmware's own device names tell
bool here(const Paths &paths);
std::optional<Reading> read(const Paths &paths, int fan);      // fan: 0-2; nullopt: the laptop has none there
// The driver writes a fourth fan only on the board V7xxTUx, as the first one (tuxedo_io.c 377-381, commit aed0802468), and nothing
// tells of one: another board of that name's kind could have it stand still. True as well if the board's name can't be read
bool fourthFanUnknown(const Paths &paths);
// The driver is loaded, but its device isn't in this process's /dev (or is an old one): the fan helper has a /dev of its own
bool hidden(const Paths &paths);
// All of them in one write; never below lowestDuty, whatever is asked
bool set(const Paths &paths, std::array<int, 3> duty, QString *error);
bool automatic(const Paths &paths, QString *error);
}
