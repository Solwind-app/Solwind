#pragma once

#include "fan/JsonFanSpec.h"
#include "plugins/FanPlugin.h"
#include "plugins/KeyboardPlugin.h"
#include "plugins/PluginHost.h"

#include <memory>

// Solwind's plugins (docs/PLUGINS.md): one JSON file each, <Brand>/<name>.plugin.json in a plugin folder. There is no code
// in them: a file says which driver files to use, or which service or program Solwind knows (NBFC, OpenRGB), and the code
// for each is here. The core's rules hold for all of them: file safety checks when it is loaded, the safety limit, a lowest
// speed, handing the fans back after a crash, trust levels. A plugin can only name
// files inside the one hwmon driver folder it matched (fans) or the keyboard lights detection found (keyboard): a file
// name is a plain name, never a path.
//
// Schema 1, common fields: "solwind": 1, "id": "<Brand>/<name>" (its path in the plugin folder), "kind": "fan" |
// "keyboard", "version", "description", "module" (the driver it is for), "priority" (lower = asked first, default
// 100). Kind fan: "fan" {...}; kind keyboard: "keyboard" {...} (see JsonFanSpec / JsonKeyboardSpec).
//
// One .plugin.json file. parse() checks everything; an error says what.
class JsonPlugin
{
public:
    // path: the file; id: what its place in the plugin folder says it must be (<Brand>/<name>)
    static std::unique_ptr<JsonPlugin> parse(const QByteArray &json, const QString &id, QString *error);
    const JsonPluginFile &meta() const { return m_meta; }
    // A fan plugin is for a driver's files (fanSpec) or for a fan service Solwind knows: "fan": { "service": "nbfc" }
    const QString &service() const { return m_service; }
    const JsonFanSpec &fanSpec() const { return m_fan; }
    void setTesting() { m_fan.testing = true; }
    // Installed for solwind-helper (/etc/solwind/plugins): it writes through the helper, which checks the same file
    // (sha256: of the file read)
    void setViaHelper(const QByteArray &sha256) { m_viaHelper = true; m_sha256 = sha256; }
    bool viaHelper() const { return m_viaHelper; }
    // Its fan plugin, owned by the caller (parent, or none); nullptr if it has none or its driver isn't here
    FanPlugin *createFan(const PluginHost &host, QObject *parent);
    // Its keyboard light (owned by this object), empty if it has none
    QList<const KeyboardPlugin *> keyboardPlugins() const;

private:
    JsonPluginFile m_meta;
    QString m_service;
    JsonFanSpec m_fan;
    std::unique_ptr<KeyboardPlugin> m_keyboard;
    bool m_viaHelper = false;
    QByteArray m_sha256;
};
