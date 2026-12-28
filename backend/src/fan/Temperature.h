#pragma once

#include <limits>

// A CPU temperature (°C) as given, or NaN for one no running CPU has (0 and below, above 125): a sensor that answers
// without measuring counts as unreadable, so the rules for "no temperature" apply. The only place that says which
// temperatures those are: for solwindd's control loop, its sensor readings and the fan helper.
inline double plausibleCelsius(double celsius)
{
    return celsius > 0 && celsius <= 125 ? celsius : std::numeric_limits<double>::quiet_NaN();
}
