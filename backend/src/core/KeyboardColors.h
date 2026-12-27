#pragma once

#include "plugins/KeyboardPlugin.h"

#include <QColor>
#include <QList>
#include <QStringList>

// The keyboard effects' colours: arithmetic only, no light and no settings
namespace kbdcolor {
// `count` colours of a theme, the primary one first, then the ones that differ most from those already picked
QList<QColor> theme(const QColor &primary, const QColor &secondary, const QColor &tertiary, const QStringList &accents, int count);
// f of the way from a to b (0..1), along the hue
QColor mixHsv(const QColor &a, const QColor &b, double f);
// What an effect writes to multi_intensity for the colour at a level (0..1)
QString frame(const QColor &c, double level, const KbdFormat &format);
inline constexpr int lowCut = 8;          // below this the light turns off instead of a wrong hue
}
