#include "PluginLoader.h"

#include "JsonPlugin.h"
#include "fan/RootFiles.h"

#include "plugins/SolwindPlugin.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QPluginLoader>
#include <QStandardPaths>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <sys/stat.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
// A plugin that throws while it is set up counts as not loaded, instead of taking solwindd down with it. (Exceptions
// must not leave a plugin's other calls: those run from the event loop, where Qt can't carry them.)
template<typename F>
auto guarded(QString *threw, F &&f) -> decltype(f())
{
    try {
        return f();
    } catch (const std::exception &e) {
        *threw = u"threw an exception: %1"_s.arg(QString::fromLocal8Bit(e.what()));
    } catch (...) {
        *threw = u"threw an exception"_s;
    }
    std::fprintf(stderr, "solwindd: a plugin %s; not used\n", qPrintable(*threw));
    return {};
}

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
PluginLoader::~PluginLoader() = default;   // (the loaders are never unloaded: the plugins' objects live until exit)

void PluginLoader::load(const QStringList &folders)
{
    QStringList seen;
    for (const QString &folder : folders) {
        if (!QFileInfo(folder).isDir()) continue;
        const QString root = QDir(folder).absolutePath();
        const bool viaHelper = root == QDir(helperFolder()).absolutePath();
        struct stat rootSt{};
        ::stat(QFile::encodeName(root).constData(), &rootSt);
        QStringList files;
        QDirIterator it(root, { u"*.so"_s, u"*.plugin.json"_s }, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) files << it.next();
        files.sort();
        for (const QString &file : files) {
            const bool json = file.endsWith(u".plugin.json"_s);
            const QString base = file.chopped(json ? 12 : 3);   // <folder>/<Brand>/<name>
            if (QFileInfo::exists(base + u".disabled"_s)) {
                m_turnedOff << file;
                seen << QDir(root).relativeFilePath(base);       // (its id: not from another folder either)
                continue;
            }
            const QString why = refusal(file, root);
            if (!why.isEmpty()) { m_failures.append({ file, why }); continue; }
            const QString id = QDir(root).relativeFilePath(base);
            if (viaHelper && !json) { m_failures.append({ file, u"the fan helper uses JSON plugins only"_s }); continue; }
            // The helper's: its own mark (in /run, 2 h, this boot), made by the folder's owner (root); else the user's
            const bool testing = viaHelper ? rootfiles::markValid(helperTestingFolder() + u'/' + id, rootSt.st_uid,
                                                                  helperTestingFolder(), rootfiles::boottimeNs())
                                           : QFileInfo::exists(base + u".testing"_s);
            if (json) { loadJson(file, id, seen, testing, viaHelper); continue; }
            auto *loader = new QPluginLoader(file);
            const QJsonObject meta = loader->metaData();
            if (meta.value(u"IID"_s).toString() != QLatin1String(SolwindPlugin_iid)) {
                m_failures.append({ file, meta.isEmpty() ? u"not a Solwind plugin"_s
                                                         : u"made for another plugin interface (%1)"_s.arg(meta.value(u"IID"_s).toString()) });
                delete loader;
                continue;
            }
            const QJsonObject md = meta.value(u"MetaData"_s).toObject();
            Plugin p;
            p.id = md.value(u"id"_s).toString();
            p.brand = md.value(u"brand"_s).toString();
            p.module = md.value(u"module"_s).toString();
            p.kind = md.value(u"kind"_s).toString();
            p.version = md.value(u"version"_s).toString();
            p.description = md.value(u"description"_s).toString();
            p.priority = md.value(u"priority"_s).toInt(100);
            p.file = file;
            p.testing = testing;
            if (p.id.isEmpty() || (p.kind != u"fan"_s && p.kind != u"keyboard"_s)) {
                m_failures.append({ file, u"no id or kind in its metadata"_s });
                delete loader;
                continue;
            }
            // Built against another SDK (another version, or changed headers: its classes may differ): never loaded,
            // it must be built again
            const QString sdk = md.value(u"sdk"_s).toString();
            if (sdk != QLatin1String(SOLWIND_SDK_ID)) {
                m_failures.append({ file, u"built for Solwind %1, this is %2: build it again"_s
                                              .arg(sdk.isEmpty() ? u"?"_s : sdk, QLatin1String(SOLWIND_SDK_ID)) });
                delete loader;
                continue;
            }
            if (seen.contains(p.id)) { m_failures.append({ file, u"%1 is loaded already from another folder"_s.arg(p.id) }); delete loader; continue; }
            QString threw;
            p.instance = qobject_cast<SolwindPlugin *>(guarded(&threw, [&] { return loader->instance(); }));
            if (!p.instance) {
                m_failures.append({ file, threw.isEmpty() ? loader->errorString() : threw });
                delete loader;
                continue;
            }
            seen << p.id;
            m_loaders << loader;
            m_plugins << p;
        }
    }
    std::stable_sort(m_plugins.begin(), m_plugins.end(), [](const Plugin &a, const Plugin &b) {
        return a.priority != b.priority ? a.priority < b.priority : a.id < b.id;
    });
}

// A JSON plugin: read and checked whole (JsonPlugin::parse) before anything of it is used
void PluginLoader::loadJson(const QString &file, const QString &id, QStringList &seen, bool testing, bool viaHelper)
{
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) { m_failures.append({ file, f.errorString() }); return; }
    const QByteArray text = f.read(256 * 1024 + 1);
    if (text.size() > 256 * 1024) { m_failures.append({ file, u"bigger than 256 KiB"_s }); return; }
    QString why;
    std::unique_ptr<JsonPlugin> j = JsonPlugin::parse(text, id, &why);
    if (!j) { m_failures.append({ file, why }); return; }
    const JsonPlugin::Meta &m = j->meta();
    if (viaHelper) {
        if (m.kind != u"fan"_s) { m_failures.append({ file, u"the fan helper uses fan plugins only"_s }); return; }
        // (the helper compares it with the file it reads: both must see the same fans and limits)
        j->setViaHelper(QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex());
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
    p.format = u"json"_s;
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
        QString threw;
        const QList<const KeyboardPlugin *> mine = guarded(&threw, [&] { return p.instance->keyboardPlugins(); });
        if (!threw.isEmpty()) { m_failures.append({ p.file, threw }); continue; }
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
            QString threw;
            FanPlugin *f = guarded(&threw, [&] { return p.instance->createFan(host, parent); });
            if (!threw.isEmpty()) { m_failures.append({ p.file, threw }); continue; }
            if (f) {
                p.used = true;
                if (id) *id = p.id;
                return f;
            }
        }
    }
    return nullptr;
}
