#pragma once

#include "plugins/KeyboardPlugin.h"

#include <QColor>
#include <QList>
#include <QStringList>

// The keyboard effects' colours: arithmetic only, no light and no settings
namespace kbdcolor {
// `count` of a theme's colours ("#rrggbb"): the first one, then the ones that differ most from those already picked. Fewer
// if the theme has fewer, none if it has none
QList<QColor> theme(const QStringList &colors, int count);
// f of the way from a to b (0..1), along the hue
QColor mixHsv(const QColor &a, const QColor &b, double f);
// What an effect writes to multi_intensity for the colour at a level (0..1)
QString frame(const QColor &c, double level, const KbdFormat &format);
inline constexpr int lowCut = 8;          // below this the light turns off instead of a wrong hue
}
