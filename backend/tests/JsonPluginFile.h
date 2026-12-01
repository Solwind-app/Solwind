#pragma once

// A JSON plugin of Solwind-plugins as this build has it (<build>/plugins/<id>.plugin.json, copied there by
// -DSOLWIND_PLUGINS_DIR), read and checked as solwindd does (JsonPlugin::parse). A file that is missing or fails the
// check stops the test.

#include "core/JsonPlugin.h"

#include <QFile>
#include <QString>

#include <memory>

inline std::unique_ptr<JsonPlugin> jsonPluginFile(const QString &id)
{
    QFile f(QStringLiteral(PLUGINS_DIR) + u'/' + id + QStringLiteral(".plugin.json"));
    if (!f.open(QIODevice::ReadOnly)) qFatal("%s: %s", qPrintable(f.fileName()), qPrintable(f.errorString()));
    QString why;
    std::unique_ptr<JsonPlugin> p = JsonPlugin::parse(f.readAll(), id, &why);
    if (!p) qFatal("%s: %s", qPrintable(f.fileName()), qPrintable(why));
    if (p->keyboardPlugins().size() != 1) qFatal("%s: not one keyboard plugin", qPrintable(f.fileName()));
    return p;
}
