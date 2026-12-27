#pragma once

#include "core/JsonPlugin.h"

#include <QTest>

// A plugin of the Solwind-plugins checkout these tests are built with, read as solwindd reads it: the file people install
class RealPlugin
{
public:
    explicit RealPlugin(const QString &id)
    {
        QString why;
        const auto text = JsonPluginFile::read(QStringLiteral(PLUGINS_DIR) + u'/' + id + QStringLiteral(".plugin.json"), &why);
        if (text) m_plugin = JsonPlugin::parse(*text, id, &why);
        if (!m_plugin) qFatal("%s: %s", qPrintable(id), qPrintable(why));
    }
    JsonPlugin *operator->() const { return m_plugin.get(); }
    const KeyboardPlugin *light() const { return m_plugin->keyboardPlugins().value(0); }

private:
    std::unique_ptr<JsonPlugin> m_plugin;
};
