#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <memory>
#include <vector>

class FanPlugin;
class JsonPlugin;
class KeyboardPlugin;
class PluginHost;
class QObject;
class QPluginLoader;
class SolwindPlugin;

// Loads the plugin files (SolwindPlugin.h) at start. Folders, in order: $SOLWIND_PLUGIN_PATH (colon separated; tests,
// development) when set; else <solwindd's own folder>/plugins and $XDG_DATA_HOME/solwind/plugins
// (~/.local/share/solwind/plugins). Every *.so and *.plugin.json (a JSON plugin, JsonPlugin.h) below them (any depth:
// by brand) is tried; a plugin id seen before is skipped (the first folder wins). Not loaded, and reported: another interface version, no plugin metadata, built for
// another SDK (its "sdk": the Solwind version and a hash of the SDK headers, SOLWIND_SDK_ID), a link, a file another
// user could change, or one in a folder (up to the plugin folder) another user could change (writable by group /
// others, or owned by someone else than you or root). A plugin turned off by `solwind plugin disable` (a file
// <plugin>.disabled next to it) isn't opened at all. <plugin>.testing (solwind plugin test) marks one the user tries.
class PluginLoader
{
public:
    struct Plugin {
        QString id, brand, module, kind, version, description, file;
        QString format = QStringLiteral("so");   // "so" (a C++ plugin) | "json"
        int priority = 100;
        bool used = false;                 // its fan plugin drives the fans (only one does) / it has keyboard plugins
        // `solwind plugin test` made a marker <plugin>.testing next to it: an Untested fan plugin may write (the user
        // tries it on this laptop and watches the fans)
        bool testing = false;
        bool viaHelper = false;            // in the fan helper's folder: written through it, which hands the fans back
        SolwindPlugin *instance = nullptr;
    };
    struct Failure { QString file, why; };

    static QStringList defaultFolders();
    // solwind-helper's plugins (docs/HELPER.md): $SOLWIND_HELPER_PLUGINS, else /etc/solwind/plugins. JSON fan plugins
    // only; they write through the helper, and their test mode is the helper's mark in helperTestingFolder()
    static QString helperFolder();
    static QString helperTestingFolder();  // $SOLWIND_HELPER_TESTING, else /run/solwind/testing
    // Why a plugin file under the plugin folder `root` isn't loaded for its file system rights ("" = it may be): a
    // link, or the file or a folder up to `root` that another user could change. solwind-plugin's list asks the same.
    static QString refusal(const QString &file, const QString &root);
    PluginLoader();
    ~PluginLoader();
    void load(const QStringList &folders);

    const QList<Plugin> &plugins() const { return m_plugins; }   // by priority, then id
    const QList<Failure> &failures() const { return m_failures; }
    const QStringList &turnedOff() const { return m_turnedOff; }  // their files
    // The keyboard plugins of every file, in the order they are asked (priority)
    QList<const KeyboardPlugin *> keyboardPlugins();
    // The fan plugin of the first fan plugin file that makes one: the fan helper's first, then by priority; nullptr if
    // none. `id` gets its plugin id.
    // Owned by the caller (parent, or none).
    FanPlugin *createFan(const PluginHost &host, QObject *parent, QString *id);
    QStringList fanPluginIds() const;      // of the loaded ones, whether they found their driver or not

private:
    // Checks and loads one file: into plugins(), or into failures() with the reason
    void loadSo(const QString &file, QStringList &seen, bool testing);
    void loadJson(const QString &file, const QString &id, QStringList &seen, bool testing, bool viaHelper);
    QList<Plugin> m_plugins;
    QList<Failure> m_failures;
    QStringList m_turnedOff;
    QList<QPluginLoader *> m_loaders;      // kept: a plugin is never unloaded while solwindd runs
    std::vector<std::unique_ptr<JsonPlugin>> m_json;
};
