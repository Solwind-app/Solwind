#pragma once

#include "plugins/KeyboardPlugin.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <memory>
#include <optional>
#include <utility>

// "keyboard": { "backend": "<Keyboard.Backend id>", "lights": "single" | "zoned" | "named", "name": "<LED name>" (named),
//   "driver": "<driver>" (optional: only its lights), "rgb": true (multi_intensity) | false (brightness only),
//   "brightness": true, "tested": ["<driver>"], "effectsTested": ["<driver>"],
//   "atStart": "never" | "whenStaticAndOn" | "always", "colorFormat": "asus-mode" (with rgb: not multi_intensity but
//   ASUS TUF's mode line in kbd_rgb_mode, which can't be read back) }
// Lights that aren't the kernel's LED class:
//   { "backend", "lights": "rgbZones", "driver" }: hp-wmi's rgb_zones files of older modules, "RRGGBB" each
//   { "backend", "lights": "openrgb" }: a keyboard of the OpenRGB server on this computer (openrgb/OpenRgbKeyboard.h)
struct JsonKeyboardSpec {
    QString backend, lights, name, driver;
    bool rgb = false, brightness = true, asusMode = false;
    QStringList tested, effectsTested;
    KeyboardPlugin::AtStart atStart = KeyboardPlugin::AtStart::Never;
};

class JsonKeyboard : public KeyboardPlugin
{
public:
    explicit JsonKeyboard(JsonKeyboardSpec spec) : m_spec(std::move(spec)) {}
    QString id() const override { return m_spec.backend; }
    bool rgb() const override { return m_spec.rgb; }
    bool hasBrightness() const override { return m_spec.brightness; }
    bool effectsTested(const QString &driver) const override { return m_spec.effectsTested.contains(driver); }
    bool tested(const QString &driver) const override { return m_spec.tested.contains(driver); }
    QList<KbdLight> match(const KbdCandidates &c) const override;
    bool writable(const QList<KbdLight> &lights) const override;
    KbdFormat format(const KbdLight &first) const override { return multi() ? kbd::multiFormat(first) : KbdFormat{}; }
    std::optional<QColor> shownColor(const KbdLight &first, const KbdFormat &f) const override;
    AtStart atStart() const override { return m_spec.atStart; }
    QString colorPath(const QString &zone) const override { return zone + u'/' + colorFile(); }
    QString colorValue(const QColor &c, double level, const KbdFormat &f) const override;

private:
    bool multi() const { return m_spec.rgb && !m_spec.asusMode; }
    QString colorFile() const { return m_spec.asusMode ? QStringLiteral("kbd_rgb_mode") : QStringLiteral("multi_intensity"); }
    JsonKeyboardSpec m_spec;
};

// rgb_zones files (one per zone: one color, or one per zone): no brightness, and no software effects (each write reads and
// writes the firmware's whole color table)
class RgbZonesKeyboard : public KeyboardPlugin
{
public:
    RgbZonesKeyboard(QString backend, QString driver) : m_backend(std::move(backend)), m_driver(std::move(driver)) {}
    QString id() const override { return m_backend; }
    bool rgb() const override { return true; }
    bool hasBrightness() const override { return false; }
    QList<KbdLight> match(const KbdCandidates &c) const override;
    bool writable(const QList<KbdLight> &lights) const override;
    std::optional<QColor> shownColor(const KbdLight &first, const KbdFormat &) const override;
    QString colorPath(const QString &zone) const override { return zone; }
    QString colorValue(const QColor &c, double level, const KbdFormat &) const override;

private:
    const QString m_backend, m_driver;
};

// The light a plugin's "keyboard" part describes; nullptr and why if something in it is wrong
std::unique_ptr<KeyboardPlugin> parseKeyboard(const QJsonObject &part, QString *error);
