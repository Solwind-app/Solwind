#include "JsonPlugin.h"

#include "JsonFan.h"
#include "JsonKeyboard.h"

using namespace Qt::StringLiterals;

std::unique_ptr<JsonPlugin> JsonPlugin::parse(const QByteArray &json, const QString &id, QString *error)
{
    const std::optional<JsonPluginFile> file = JsonPluginFile::parse(json, id, error);
    if (!file) return nullptr;
    auto p = std::make_unique<JsonPlugin>();
    p->m_meta = *file;
    if (file->kind == u"keyboard"_s) {
        p->m_keyboard = parseKeyboard(file->part, error);
        if (!p->m_keyboard) return nullptr;
        return p;
    }
    std::optional<JsonFanSpec> fan = JsonFanSpec::parse(file->part, file->id, error);
    if (!fan) return nullptr;
    p->m_fan = std::move(*fan);
    return p;
}

FanPlugin *JsonPlugin::createFan(const PluginHost &host, QObject *parent)
{
    if (m_meta.kind != u"fan"_s || JsonFan::find(m_fan, host.paths()).isEmpty()) return nullptr;
    return new JsonFan(m_meta.id, m_fan, host, parent, m_viaHelper ? m_sha256 : QByteArray());
}

QList<const KeyboardPlugin *> JsonPlugin::keyboardPlugins() const
{
    if (!m_keyboard) return {};
    return { m_keyboard.get() };
}
