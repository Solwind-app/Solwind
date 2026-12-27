#pragma once

#include "fan/RootFiles.h"

#include <QtTypes>

#include <chrono>

// The clocks for "how long". Never the wall clock (QDateTime) for that: it jumps both ways (NTP, set by hand). That one
// is for a time that is shown or saved.
namespace Clock {
// ms the computer was awake (CLOCK_MONOTONIC, stands still while it sleeps): how long something went on while it ran,
// e.g. a fan without a temperature. A sleep in between doesn't use the time up.
inline qint64 awakeMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
// ms with the time asleep (CLOCK_BOOTTIME): what the user counts in real time, e.g. 15 minutes of max fan. It starts at 0
// with the computer, so 0 can't stand for "never" or "long ago".
inline qint64 withSleepMs() { return rootfiles::boottimeNs() / 1000000; }
}
