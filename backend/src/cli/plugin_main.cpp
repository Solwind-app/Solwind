// solwind-plugin: Solwind's plugin catalog, downloading plugins (PluginTool.h). Run through the solwind
// command (solwind plugins, solwind plugin ...), which gives it the catalog and the message language.
//   solwind-plugin [--catalog <plugin-catalog.json>] <command> ...
#include "PluginTool.h"
#include "core/I18n.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTextStream>

#include <cstdio>

using namespace Qt::StringLiterals;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QStringList args = QCoreApplication::arguments().mid(1);
    const QString here = QCoreApplication::applicationDirPath();
    PluginTool::Options o;
    // Installed next to solwindd (<prefix>/lib/solwind): the catalog with the app in <prefix>/share/solwind. In a build
    // folder: the source tree's catalog.
    o.catalog = QFileInfo::exists(here + u"/../../share/solwind/plugin-catalog.json"_s)
                    ? here + u"/../../share/solwind/plugin-catalog.json"_s
                    : QStringLiteral(SOLWIND_SOURCE_APP_DIR) + u"/plugin-catalog.json"_s;
    if (args.size() >= 2 && args[0] == u"--catalog"_s) {
        o.catalog = args[1];
        args = args.mid(2);
    }
    // (the keys lie next to the catalog they came with: another catalog has none)
    o.signers = QFileInfo(o.catalog).path() + u"/catalog-signers"_s;
    // Where solwindd looks (its own folder in your home: PluginLoader) and where plugins are downloaded
    const QString data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + u"/solwind"_s;
    o.pluginDir = data + u"/plugins"_s;
    o.keptCatalog = data + u"/catalog.signed"_s;
    o.cacheDir = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + u"/solwind/plugin-build"_s;
    o.sysRoot = qEnvironmentVariable("SOLWIND_SYS");
    const QString lang = qEnvironmentVariable("SOLWIND_LANG");
    o.lang = lang == u"tr"_s ? lang : u"en"_s;

    I18n i18n;
    QTextStream out(stdout), err(stderr);
    return PluginTool::run(args, o, i18n, out, err);
}
