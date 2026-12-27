#pragma once

#include "OrgbClient.h"
#include "plugins/KeyboardPlugin.h"

#include <QColor>
#include <QString>

#include <atomic>
#include <utility>

// The keyboard plugin "lights": "openrgb" (OpenRGB/openrgb): an RGB keyboard OpenRGB can drive and the kernel doesn't expose (MSI's SteelSeries keyboards, among
// others), through OpenRGB's SDK server on this computer. Lights the kernel exposes go first: this plugin is asked last.
// The server is the user's to start, never started here: it looks for hardware everywhere, also on the mainboard's I2C
// buses, and OpenRGB's README warns that hardware has been damaged that way. While nothing answers the core looks again now
// and then (externalPending) and says why there is no light (externalNote). On a laptop with a keyboard light in /sys this plugin isn't asked at all.
// One color on all the keys, and software brightness (OpenRGB has none for every device): the color is written
// darker; it isn't kept when solwindd restarts. Software effects stay off: they write many times a second and that
// wasn't tested. Not tested on hardware.
class OpenRgbKeyboard : public KeyboardPlugin
{
public:
    explicit OpenRgbKeyboard(QString backend, quint16 port = portHere()) : m_backend(std::move(backend)), m_client(port) {}

    QString id() const override { return m_backend; }
    bool rgb() const override { return true; }
    QList<KbdLight> match(const KbdCandidates &c) const override;
    bool writable(const QList<KbdLight> &l) const override { return !l.isEmpty(); }
    AtStart atStart() const override { return AtStart::Always; }
    QString colorPath(const QString &zone) const override { return zone + QStringLiteral("/color"); }
    QString colorValue(const QColor &c, double level, const KbdFormat &f) const override;

    QList<KbdLight> externalLights() const override;
    bool externalPending() const override { return m_pending; }
    QString externalNote() const override { return m_down ? QStringLiteral("openrgb-down") : QString(); }
    bool ownsPath(const QString &path) const override { return path.startsWith(QLatin1String(prefix)); }
    QString writeExternal(const QString &path, const QString &value) const override;

    static constexpr const char *prefix = "openrgb:";

private:
    // (0 in a fake world, SOLWIND_SYS: the tests never reach a real server and the lights behind it)
    static quint16 portHere() { return qEnvironmentVariableIsSet("SOLWIND_SYS") ? 0 : Orgb::defaultPort; }
    bool reach() const;                   // connected, or connects
    bool select() const;                  // finds the keyboard among OpenRGB's devices
    QString send() const;

    const QString m_backend;
    mutable Orgb::Client m_client;
    mutable bool m_modeSet = false;
    mutable std::atomic<bool> m_pending{ false }, m_down{ false };
    mutable int m_index = -1, m_leds = 0;
    mutable QColor m_color{ Qt::white };
    mutable QString m_name;
    mutable int m_brightness = 255;
};
