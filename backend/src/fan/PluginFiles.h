#pragma once

// The plugin files of a plugin folder, Qt Core only: <folder>/<Brand>/<name>.plugin.json (.so: a C++ one of Solwind 1.2 or older), asked the
// same way by solwindd, solwind-helper and solwind plugin.

#include <QList>
#include <QString>

inline constexpr char16_t soSuffix[] = u".so";
inline constexpr char16_t jsonSuffix[] = u".plugin.json";

struct PluginPath {
    QString file;                          // its whole path
    QString id;                            // what its place says it is, <Brand>/<name> (not checked: validPluginId)
    bool json = false;
};
// Every plugin file below the folder (an absolute path), sorted by path; whether it may be used is not looked at
QList<PluginPath> pluginFiles(const QString &folder);
