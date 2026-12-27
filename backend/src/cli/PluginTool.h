#pragma once

#include "Catalog.h"

#include <QList>
#include <QString>
#include <QStringList>

class I18n;
class QTextStream;

// solwind-plugin: the plugins of the catalog (CatalogStore: the one that came with Solwind or a newer signed one; each
// plugin with a pinned commit of the Solwind-plugins repository). Lists them, and installs one as the user: git fetches exactly
// that commit, only the plugin's folder (partial + sparse; the commit id is checked), it is checked as solwindd will check it, and
// goes into ~/.local/share/solwind/plugins. solwindd never downloads anything.
namespace PluginTool {

// A plugin file in the plugin folder, with what solwind-plugin recorded when it installed it (<id>.json next to it)
struct Installed {
    QString id, commit, repository, source;   // source: catalog | local | "" (no record: installed by hand)
    bool enabled = true;                           // false: <id>.disabled next to it, solwindd doesn't load it
    bool old = false;                              // a C++ plugin (<id>.so) of Solwind 1.2 or older: not loaded any more
};
QList<Installed> installed(const QString &pluginDir);

struct Options {
    QString catalog;                      // plugin-catalog.json, the one that came with Solwind
    QString signers;                      // the keys a newer one may be signed with (CatalogStore)
    QString keptCatalog;                  // where a newer one is kept
    QString pluginDir;                    // where plugins go (solwindd's folder in your home)
    QString cacheDir;                     // where they are downloaded
    QString sysRoot;                      // SOLWIND_SYS (tests)
    QString lang;                         // tr | en
};
// The command line: list [--offline] (never asks the server) | install [--source <dir>] <id> | update [<id>...] |
// remove <id> | enable <id> | disable <id>.
// Exit: 0 done, 1 failed,
// 2 wrong usage.
int run(const QStringList &args, const Options &options, const I18n &i18n, QTextStream &out, QTextStream &err);
}
