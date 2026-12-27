#include "KeyboardColors.h"

#include "JsCompat.h"

#include <cmath>
#include <limits>

using namespace Qt::StringLiterals;

namespace {
QColor vivid(const QColor &in)
{
    const QColor c = Qml::lighter(in, 1);
    return c.hsvSaturationF() < 0.05 ? Qml::rgba(1, 1, 1, 1)
                                     : Qml::hsva(c.hsvHueF(), js::max(c.hsvSaturationF(), 0.85), 1, 1);
}

// (QColor's parts are floats; JS takes them as doubles before any arithmetic, so the sums here are in double too)
QColor mix(const QColor &a, const QColor &b, double f)
{
    const double ar = a.redF(), ag = a.greenF(), ab = a.blueF(), br = b.redF(), bg = b.greenF(), bb = b.blueF();
    return Qml::rgba(ar + (br - ar) * f, ag + (bg - ag) * f, ab + (bb - ab) * f, 1);
}
}

namespace kbdcolor {

// Theme colours: the theme's primary colour first, then from secondary/tertiary and the theme's accent colours the
// hues furthest from the ones already picked (count in total), so look-alikes come last. Grey/white (no hue, vivid()
// makes it white) counts as far from every hue and the same as another white.
QList<QColor> theme(const QColor &primary, const QColor &secondary, const QColor &tertiary,
                    const QStringList &accents, int count)
{
    QList<QColor> out{ vivid(primary) };
    QList<QColor> pool{ vivid(secondary), vivid(tertiary) };
    for (const QString &a : accents) pool << vivid(QColor::fromString(a));
    auto grey = [](const QColor &c) { return c.hsvHueF() < 0 || c.hsvSaturationF() < 0.05; };
    auto dist = [&](const QColor &a, const QColor &b) -> double {
        if (grey(a) || grey(b)) return grey(a) && grey(b) ? 0 : 0.5;
        const double x = std::fabs(double(a.hsvHueF()) - double(b.hsvHueF()));
        return js::min(x, 1 - x);
    };
    while (out.size() < count && !pool.isEmpty()) {
        qsizetype best = 0;
        double bestD = -1;
        for (qsizetype i = 0; i < pool.size(); ++i) {
            double d = std::numeric_limits<double>::infinity();   // Math.min.apply(null, ...)
            for (const QColor &o : out) d = js::min(d, dist(o, pool[i]));
            if (d > bestD) { bestD = d; best = i; }
        }
        out << pool.takeAt(best);
    }
    return out;
}

// Mix along the hue: no dark/muddy midpoint between vivid colours (red -> yellow -> green)
QColor mixHsv(const QColor &a, const QColor &b, double f)
{
    const double ah = a.hsvHueF(), as = a.hsvSaturationF(), av = a.valueF();
    const double bh = b.hsvHueF(), bs = b.hsvSaturationF(), bv = b.valueF();
    if (as < 0.05 || bs < 0.05) return mix(a, b, f);     // white/grey: plain RGB mix
    double d = bh - ah;
    if (d > 0.5) d -= 1;
    if (d < -0.5) d += 1;
    const double h = std::fmod(std::fmod(ah + d * f, 1) + 1, 1);   // ((h % 1) + 1) % 1
    return Qml::hsva(h, as + (bs - as) * f, av + (bv - av) * f, 1);
}

// At very low levels the channels round to tiny integers and the hue shifts (pink -> [1 0 0] red, for example): when
// the strongest channel drops below lowCut the light turns off instead of showing a wrong colour
QString frame(const QColor &c, double level, const KbdFormat &format)
{
    const double p[3] = { c.redF(), c.greenF(), c.blueF() };
    QList<double> v;
    for (qsizetype k = 0; k < format.channels.size(); ++k)
        v << js::max(0, js::min(1, p[format.channels[k]] * level)) * (k < format.maxIntensity.size() ? format.maxIntensity[k] : 255);
    double top = -std::numeric_limits<double>::infinity();
    for (double x : v) top = js::max(top, x);
    if (top < lowCut) return u"0 0 0"_s;
    QStringList out;
    for (double x : v) out << Qml::number(js::round(x));
    return out.join(u' ');
}

}
