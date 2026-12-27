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
//   "atStart": "never" | "whenStaticAndOn" | "always" }
struct JsonKeyboardSpec {
    QString backend, lights, name, driver;
    bool rgb = false, brightness = true;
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
    KbdFormat format(const KbdLight &first) const override { return m_spec.rgb ? kbd::multiFormat(first) : KbdFormat{}; }
    std::optional<QColor> shownColor(const KbdLight &first, const KbdFormat &f) const override;
    AtStart atStart() const override { return m_spec.atStart; }

private:
    JsonKeyboardSpec m_spec;
};

// The light a plugin's "keyboard" part describes; nullptr and why if something in it is wrong
std::unique_ptr<KeyboardPlugin> parseKeyboard(const QJsonObject &part, QString *error);
