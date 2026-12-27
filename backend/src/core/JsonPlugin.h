#pragma once

#include "fan/JsonFanSpec.h"
#include "plugins/FanPlugin.h"
#include "plugins/KeyboardPlugin.h"
#include "plugins/PluginHost.h"
#include "plugins/SolwindPlugin.h"

#include <memory>

// Plugins written as a JSON file instead of C++ (docs/PLUGINS.md "JSON plugins"): <Brand>/<name>.plugin.json in a
// plugin folder. The file only describes which driver files to use; the code that reads and writes them is this one,
// inside solwindd, and every rule of a C++ plugin applies: the same file safety checks when it is loaded, the core's
// safety limit, a lower speed limit, handing the fans back after a crash, trust levels. A JSON plugin can only name
// files inside the one hwmon driver folder it matched (fans) or the keyboard lights detection found (keyboard): a file
// name is a plain name, never a path.
//
// Schema 1, common fields: "solwind": 1, "id": "<Brand>/<name>" (its path in the plugin folder), "kind": "fan" |
// "keyboard", "version", "description", "module" (the driver it is for), "priority" (lower = asked first, default
// 100). Kind fan: "fan" {...}; kind keyboard: "keyboard" {...} (see JsonFanSpec / JsonKeyboardSpec).
//
// One .plugin.json file: what PluginLoader keeps like a loaded .so. parse() checks everything; an error says what.
class JsonPlugin : public SolwindPlugin
{
public:
    // path: the file; id: what its place in the plugin folder says it must be (<Brand>/<name>)
    static std::unique_ptr<JsonPlugin> parse(const QByteArray &json, const QString &id, QString *error);
    const JsonPluginFile &meta() const { return m_meta; }
    const JsonFanSpec &fanSpec() const { return m_fan; }
    void setTesting() { m_fan.testing = true; }
    // Installed for solwind-helper (/etc/solwind/plugins): it writes through the helper, which checks the same file
    // (sha256: of the file read)
    void setViaHelper(const QByteArray &sha256) { m_viaHelper = true; m_sha256 = sha256; }
    bool viaHelper() const { return m_viaHelper; }
    FanPlugin *createFan(const PluginHost &host, QObject *parent) override;
    QList<const KeyboardPlugin *> keyboardPlugins() const override;

private:
    JsonPluginFile m_meta;
    JsonFanSpec m_fan;
    std::unique_ptr<KeyboardPlugin> m_keyboard;
    bool m_viaHelper = false;
    QByteArray m_sha256;
};
