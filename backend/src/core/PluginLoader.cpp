#include "PluginLoader.h"

#include "JsonPlugin.h"
#include "fan/PluginFiles.h"
#include "fan/RootFiles.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QStandardPaths>

#include <algorithm>
#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
// A plugin runs inside solwindd: nobody but you (or root, for an installed one) may be able to change it or a folder
// it is in. `what`: "it" for the file, the folder's path for a folder.
QString unsafe(const QString &path, const QString &what)
{
    struct stat st{};
    if (::stat(QFile::encodeName(path).constData(), &st) != 0) return u"%1 can't be read"_s.arg(what);
    if (st.st_uid != ::getuid() && st.st_uid != 0) return u"%1 belongs to another user"_s.arg(what);
    if (st.st_mode & (S_IWGRP | S_IWOTH)) return u"others can change %1"_s.arg(what);
    return QString();
}
// The file itself, never a link: the folders a link points into aren't checked
bool isLink(const QString &path)
{
    struct stat st{};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0 && S_ISLNK(st.st_mode);
}
}

QStringList PluginLoader::defaultFolders()
{
    // (the helper's first: installed by the administrator for this laptop, it wins over a copy in the user's folder.
    // A test that sets its own folders gets the helper's only if it sets that too.)
    const QString env = qEnvironmentVariable("SOLWIND_PLUGIN_PATH");
    if (!env.isEmpty()) {
        QStringList out = env.split(u':', Qt::SkipEmptyParts);
        if (qEnvironmentVariableIsSet("SOLWIND_HELPER_PLUGINS")) out.prepend(helperFolder());
        return out;
    }
    return { helperFolder(), QCoreApplication::applicationDirPath() + u"/plugins"_s,
             QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + u"/solwind/plugins"_s };
}

QString PluginLoader::helperFolder()
{
    return qEnvironmentVariable("SOLWIND_HELPER_PLUGINS", u"/etc/solwind/plugins"_s);
}

QString PluginLoader::helperTestingFolder()
{
    return qEnvironmentVariable("SOLWIND_HELPER_TESTING", u"/run/solwind/testing"_s);
}

QString PluginLoader::refusal(const QString &file, const QString &root)
{
    // the file, its folder and every folder above it up to the plugin folder
    QString why = isLink(file) ? u"a link (install the file itself)"_s : unsafe(file, u"it"_s);
    for (QString dir = QFileInfo(file).absolutePath(); why.isEmpty() && (dir == root || dir.startsWith(root + u'/')); dir = QFileInfo(dir).path()) {
        why = unsafe(dir, u"its folder "_s + dir);
        if (dir == root) break;
    }
    return why;
}

PluginLoader::PluginLoader() = default;
PluginLoader::~PluginLoader() = default;

void PluginLoader::load(const QStringList &folders)
{
    QStringList seen;
    for (const QString &folder : folders) {
        if (!QFileInfo(folder).isDir()) continue;
        const QString root = QDir(folder).absolutePath();
        const bool viaHelper = root == QDir(helperFolder()).absolutePath();
        struct stat rootSt{};
        ::stat(QFile::encodeName(root).constData(), &rootSt);
        for (const PluginPath &path : pluginFiles(root)) {
            const QString &file = path.file, &id = path.id;
            const QString base = root + u'/' + id;
            if (QFileInfo::exists(base + u".disabled"_s)) {
                m_turnedOff << file;
                seen << id;                                      // (not from another folder either)
                continue;
            }
            const QString why = refusal(file, root);
            if (!why.isEmpty()) { m_failures.append({ file, why }); continue; }
            if (!path.json) {
                m_failures.append({ file, u"a C++ plugin: Solwind 1.3.0 and newer only take JSON ones (solwind plugin update)"_s });
                continue;
            }
            // The helper's: its own mark (in /run, 2 h, this boot), made by the folder's owner (root); else the user's
            const bool testing = viaHelper ? rootfiles::markValid(helperTestingFolder() + u'/' + id, rootSt.st_uid,
                                                                  helperTestingFolder(), rootfiles::boottimeNs())
                                           : QFileInfo::exists(base + u".testing"_s);
            loadJson(file, id, seen, testing, viaHelper);
        }
    }
    std::stable_sort(m_plugins.begin(), m_plugins.end(), [](const Plugin &a, const Plugin &b) {
        return a.priority != b.priority ? a.priority < b.priority : a.id < b.id;
    });
}

// A JSON plugin: read and checked whole (JsonPlugin::parse) before anything of it is used
void PluginLoader::loadJson(const QString &file, const QString &id, QStringList &seen, bool testing, bool viaHelper)
{
    QString why;
    const auto text = JsonPluginFile::read(file, &why);
    std::unique_ptr<JsonPlugin> j = text ? JsonPlugin::parse(*text, id, &why) : nullptr;
    if (!j) { m_failures.append({ file, why }); return; }
    const JsonPluginFile &m = j->meta();
    if (viaHelper) {
        if (m.kind != u"fan"_s || !j->service().isEmpty()) {
            m_failures.append({ file, u"the fan helper only uses fan plugins for a driver's files"_s });
            return;
        }
        // (the helper compares it with the file it reads: both must see the same fans and limits)
        j->setViaHelper(QCryptographicHash::hash(*text, QCryptographicHash::Sha256).toHex());
    }
    if (seen.contains(m.id)) { m_failures.append({ file, u"%1 is loaded already from another folder"_s.arg(m.id) }); return; }
    Plugin p;
    p.id = m.id;
    p.brand = m.brand;
    p.module = m.module;
    p.kind = m.kind;
    p.version = m.version;
    p.description = m.description;
    p.priority = m.priority;
    p.file = file;
    p.testing = testing;
    p.viaHelper = viaHelper;
    if (testing) j->setTesting();
    p.instance = j.get();
    seen << p.id;
    m_json.push_back(std::move(j));
    m_plugins << p;
}

QList<const KeyboardPlugin *> PluginLoader::keyboardPlugins()
{
    QList<const KeyboardPlugin *> out;
    for (Plugin &p : m_plugins) {
        if (p.kind != u"keyboard"_s) continue;
        const QList<const KeyboardPlugin *> mine = p.instance->keyboardPlugins();
        p.used = !mine.isEmpty();
        out << mine;
    }
    return out;
}

QStringList PluginLoader::fanPluginIds() const
{
    QStringList out;
    for (const Plugin &p : m_plugins) if (p.kind == u"fan"_s) out << p.id;
    return out;
}

// The fan helper's plugins are asked first, whatever their priority: the administrator installed one for this laptop,
// and it is the one that can write. A fan plugin in the user's folder with a lower number (NBFC's 50 under the HP
// plugin's 60) turned on again must not take the fans from it. Only when none of the helper's finds its hardware are
// the others asked, by priority.
FanPlugin *PluginLoader::createFan(const PluginHost &host, QObject *parent, QString *id)
{
    for (const bool helperPass : { true, false }) {
        for (Plugin &p : m_plugins) {
            if (p.kind != u"fan"_s || p.viaHelper != helperPass) continue;
            if (FanPlugin *f = p.instance->createFan(host, parent)) {
                p.used = true;
                if (id) *id = p.id;
                return f;
            }
        }
    }
    return nullptr;
}
