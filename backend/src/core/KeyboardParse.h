#pragma once

#include "plugins/KeyboardPlugin.h"

#include <QString>
#include <QStringList>

#include <optional>

// Detection's answer (KeyboardScan's lines) read into its parts
// that depend on nothing else: the plugin and its lights, the light's values, the notes,
// the permission rule. Which colour counts as chosen is the controller's, it needs the settings.
struct KbdFound {
    const KeyboardPlugin *plugin = nullptr;   // none found
    QStringList zoneNames;            // where each zone is, "" unknown: in the order their colours are given
    QList<qsizetype> zonePlace;       // zones[i]'s place in zoneNames
    QStringList zones;                        // light folders written together (hp-rgbzones: the zone files)
    QString name, driver;
    bool writable = false;
    int maxBrightness = 255;
    int brightness = 0;
    KbdFormat format;
    std::optional<QColor> shownColor;         // what the light shows, if it can be read back
    QStringList notes;                        // legion-usb | rog-usb | openrgb-down | hp-none | no-plugin
    // A keyboard light that no loaded plugin takes (the note no-plugin): its name and driver
    QString unsupportedName, unsupportedDriver;
    QString ruleAt;                           // "etc" | "lib" | ""
    bool ruleLegacy = false;
    // dmi / kernel lines (kept from before if a read had none)
    std::optional<QStringList> dmi;           // vendor, product, family, board
    std::optional<QString> kernel;
};

namespace KeyboardParse {
// `prevVendor`: the vendor known before this read (the notes use the property, which keeps it without a dmi line).
// `plugins`: the loaded keyboard plugins, asked in this order; the first that takes a light is used.
KbdFound parse(const QString &text, const QString &prevVendor, const QList<const KeyboardPlugin *> &plugins);
// The keyboard lights in it, sorted out as every plugin sees them (also solwind plugin probe's)
KbdCandidates candidates(const QString &text);
}
