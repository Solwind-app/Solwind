#include "PluginFiles.h"

#include <QDir>
#include <QDirIterator>
#include <QStringList>

QList<PluginPath> pluginFiles(const QString &folder)
{
    const QString so(soSuffix), json(jsonSuffix);
    QStringList files;
    QDirIterator it(folder, { u'*' + so, u'*' + json }, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) files << it.next();
    files.sort();
    QList<PluginPath> out;
    for (const QString &f : files) {
        const bool isJson = f.endsWith(json);
        out.append({ f, QDir(folder).relativeFilePath(f).chopped((isJson ? json : so).size()), isJson });
    }
    return out;
}
