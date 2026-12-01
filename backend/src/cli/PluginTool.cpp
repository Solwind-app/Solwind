#include "PluginTool.h"

#include "core/I18n.h"
#include "Probe.h"
#include "core/JsonPlugin.h"
#include "core/PluginLoader.h"
#include "plugins/SolwindPlugin.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QPluginLoader>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextStream>
#include <QUrl>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <csignal>
#include <optional>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace PluginTool {

// ---------- the catalog ----------

const Entry *Catalog::find(const QString &id) const
{
    for (const Entry &e : plugins) if (e.id == id) return &e;
    return nullptr;
}

bool validId(const QString &id)
{
    static const QRegularExpression re(u"\\A[A-Za-z0-9][A-Za-z0-9_.+-]*/[A-Za-z0-9][A-Za-z0-9_.+-]*\\z"_s);
    return re.match(id).hasMatch() && !id.contains(u".."_s);
}

bool validCommit(const QString &commit)
{
    // (SHA-1 ids only: a SHA-256 repository would need its own git init, and Solwind-plugins is SHA-1)
    static const QRegularExpression re(u"\\A[0-9a-f]{40}\\z"_s);
    return re.match(commit).hasMatch();
}

bool validRepository(const QString &url)
{
    static const QRegularExpression plain(u"\\A[A-Za-z0-9._~:/%+@-]+\\z"_s);
    if (!plain.match(url).hasMatch()) return false;            // (no spaces, quotes, options, ext::...)
    const QUrl u(url, QUrl::StrictMode);
    if (!u.isValid() || !u.userInfo().isEmpty() || u.hasQuery() || u.hasFragment()) return false;
    if (u.scheme() == u"https"_s) return !u.host().isEmpty() && u.path().size() > 1;
    if (u.scheme() == u"file"_s) return u.host().isEmpty() && u.path().startsWith(u'/') && u.path().size() > 1;
    return false;
}

namespace {
bool stringList(const QJsonValue &v, QStringList *out, const std::function<bool(const QString &)> &ok)
{
    if (!v.isArray()) return false;
    for (const QJsonValue &x : v.toArray()) {
        if (!x.isString() || !ok(x.toString())) return false;
        *out << x.toString();
    }
    return !out->isEmpty();
}

bool parseFits(const QJsonObject &o, Fits *f, QString *why)
{
    for (auto it = o.begin(); it != o.end(); ++it) {
        const QString k = it.key();
        bool ok = false;
        if (k == u"programs"_s)
            ok = stringList(*it, &f->programs, [](const QString &s) { return !s.isEmpty() && !s.contains(u'/'); });
        else if (k == u"paths"_s)
            ok = stringList(*it, &f->paths, [](const QString &s) { return s.startsWith(u"/sys/"_s) && !s.contains(u".."_s); });
        else if (k == u"vendors"_s)
            ok = stringList(*it, &f->vendors, [](const QString &s) { return !s.trimmed().isEmpty(); });
        else if (k == u"leds"_s && it->isArray()) {
            ok = !it->toArray().isEmpty();
            for (const QJsonValue &x : it->toArray()) {
                const QJsonObject l = x.toObject();
                const QString name = l.value(u"name"_s).toString(), driver = l.value(u"driver"_s).toString();
                if (!x.isObject() || name.isEmpty() || name.contains(u'/') || (l.contains(u"driver"_s) && !l.value(u"driver"_s).isString())
                    || l.size() > (l.contains(u"driver"_s) ? 2 : 1)) { ok = false; break; }
                f->leds.append({ name, driver });
            }
        }
        if (!ok) { *why = u"fits.%1 isn't valid"_s.arg(k); return false; }
    }
    return true;
}
} // namespace

bool parseCatalog(const QByteArray &json, Catalog *out, QString *why)
{
    QJsonParseError e;
    const QJsonDocument d = QJsonDocument::fromJson(json, &e);
    if (e.error != QJsonParseError::NoError) { *why = e.errorString(); return false; }
    const QJsonObject root = d.object();
    if (root.value(u"version"_s) != QJsonValue(1)) { *why = u"not a version 1 catalog"_s; return false; }
    Catalog c;
    c.repository = root.value(u"repository"_s).toString();
    if (!validRepository(c.repository)) { *why = u"the repository isn't an https:// address"_s; return false; }
    if (!root.value(u"plugins"_s).isArray()) { *why = u"no plugin list"_s; return false; }
    for (const QJsonValue &v : root.value(u"plugins"_s).toArray()) {
        const QJsonObject o = v.toObject();
        Entry en;
        en.id = o.value(u"id"_s).toString();
        en.kind = o.value(u"kind"_s).toString();
        en.description = o.value(u"description"_s).toString();
        en.tested = o.value(u"tested"_s).toString();
        en.commit = o.value(u"commit"_s).toString();
        auto bad = [&](const QString &what) { *why = u"%1: %2"_s.arg(en.id.isEmpty() ? u"a plugin"_s : en.id, what); return false; };
        if (!v.isObject() || !validId(en.id)) return bad(u"not a plugin id"_s);
        if (c.find(en.id)) return bad(u"listed twice"_s);
        if (en.kind != u"fan"_s && en.kind != u"keyboard"_s) return bad(u"kind is fan or keyboard"_s);
        if (!validCommit(en.commit)) return bad(u"the commit isn't a full commit id"_s);
        if (en.description.trimmed().isEmpty()) return bad(u"no description"_s);
        if (o.contains(u"fits"_s) && (!o.value(u"fits"_s).isObject() || !parseFits(o.value(u"fits"_s).toObject(), &en.fits, why)))
            return bad(why->isEmpty() ? u"fits isn't an object"_s : *why);
        c.plugins << en;
    }
    *out = c;
    return true;
}

Fit fits(const Fits &f, const QString &sysRoot)
{
    if (f.empty()) return Fit::Unknown;
    const QString sys = sysRoot + u"/sys"_s;
    if (!f.programs.isEmpty()
        && std::none_of(f.programs.begin(), f.programs.end(), [](const QString &p) { return !QStandardPaths::findExecutable(p).isEmpty(); }))
        return Fit::No;
    if (!f.paths.isEmpty()
        && std::none_of(f.paths.begin(), f.paths.end(), [&](const QString &p) { return QFileInfo::exists(sysRoot + p); }))
        return Fit::No;
    if (!f.vendors.isEmpty()) {
        QFile v(sys + u"/class/dmi/id/sys_vendor"_s);
        const QString vendor = v.open(QIODevice::ReadOnly) ? QString::fromUtf8(v.readAll()).trimmed() : QString();
        if (std::none_of(f.vendors.begin(), f.vendors.end(), [&](const QString &x) { return vendor.contains(x, Qt::CaseInsensitive); }))
            return Fit::No;
    }
    if (!f.leds.isEmpty()) {
        const QStringList lights = QDir(sys + u"/class/leds"_s).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System);
        bool any = false;
        for (const Fits::Led &l : f.leds) {
            const QRegularExpression glob(QRegularExpression::wildcardToRegularExpression(l.name, QRegularExpression::NonPathWildcardConversion));
            for (const QString &name : lights) {
                if (!glob.match(name).hasMatch()) continue;
                const QString driver = QFileInfo(QFileInfo(sys + u"/class/leds/"_s + name + u"/device/driver"_s).symLinkTarget()).fileName();
                if (l.driver.isEmpty() || driver == l.driver) { any = true; break; }
            }
            if (any) break;
        }
        if (!any) return Fit::No;
    }
    return Fit::Yes;
}

QList<Installed> installed(const QString &pluginDir)
{
    QList<Installed> out;
    QDirIterator it(pluginDir, { u"*.so"_s, u"*.plugin.json"_s }, QDir::Files, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) files << it.next();
    files.sort();
    for (const QString &f : files) {
        Installed i;
        i.id = QDir(pluginDir).relativeFilePath(f).chopped(f.endsWith(u".so"_s) ? 3 : 12);
        if (!validId(i.id)) continue;
        i.enabled = !QFileInfo::exists(pluginDir + u'/' + i.id + u".disabled"_s);
        const bool json = f.endsWith(u".plugin.json"_s);
        QFile r(pluginDir + u'/' + i.id + u".json"_s);
        if (r.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(r.readAll()).object();
            i.commit = o.value(u"commit"_s).toString();
            i.repository = o.value(u"repository"_s).toString();
            // (a JSON plugin isn't built: it fits every Solwind that reads its schema)
            i.sdk = json ? QStringLiteral(SOLWIND_SDK_ID) : o.value(u"sdk"_s).toString();
            i.source = o.value(u"source"_s).toString();
        }
        out << i;
    }
    return out;
}

// ---------- the commands ----------

namespace {
class Runner
{
public:
    Runner(const Options &o, const I18n &i18n, QTextStream &out, QTextStream &err) : o(o), i18n(i18n), out(out), err(err) {}

    int list(bool json);
    int install(const QString &id, const QString &sourceDir);
    int update(const QStringList &ids);
    int remove(const QString &id);
    int setEnabled(const QString &id, bool on);
    int setTesting(const QString &id, bool on, bool yes);
    // A JSON fan plugin of the catalog, downloaded at its commit and checked, its text written to `to` (for the fan
    // helper: solwind helper install <Brand>/<name>); everything else said on err
    int fetchJson(const QString &id, QTextStream &to);

private:
    const Options &o;
    const I18n &i18n;
    QTextStream &out, &err;
    Catalog catalog;
    QString log;                          // the build log of the plugin being installed

    QString t(const QString &s) const { return i18n.tIn(o.lang, s); }
    int fail(const QString &msg) { err << msg << Qt::endl; return 1; }
    bool loadCatalog();
    bool notRoot();
    int exec(const QString &program, const QStringList &args, const QString &dir, int timeoutMs);
    QString tailOfLog() const;
    QString buildAndInstall(const QString &srcDir, const QString &id, const QString &kind, const QString &work,
                            QJsonObject record);
    QString installFile(const QString &built, const QString &id, const QString &suffix, QJsonObject record);
    // The installed plugin file of id (<id>.so or <id>.plugin.json), "" if neither is there
    QString fileOf(const QString &id) const
    {
        for (const QString &suffix : { QStringLiteral(".so"), QStringLiteral(".plugin.json") })
            if (QFileInfo::exists(o.pluginDir + u'/' + id + suffix)) return o.pluginDir + u'/' + id + suffix;
        return QString();
    }
    QString fetch(const Entry &e, const QString &work);
    void restartHint();
    bool lock(QLockFile &l);
    int install(const QString &id, const QString &sourceDir, bool hint);
};

bool Runner::loadCatalog()
{
    QFile f(o.catalog);
    QString why;
    if (!f.open(QIODevice::ReadOnly)) why = f.errorString();
    else if (!parseCatalog(f.readAll(), &catalog, &why)) {}
    else return true;
    err << t(u"The plugin catalog can't be read (%1): %2"_s).arg(o.catalog, why) << Qt::endl;
    return false;
}

bool Runner::notRoot()
{
    if (::getuid() != 0) return true;
    err << t(u"Without sudo: plugins are installed into your own home folder"_s) << Qt::endl;
    return false;
}

// For git and cmake: nothing of your shell or your git configuration steers git (GIT_DIR and the like, url.*.insteadOf,
// filter drivers, fsmonitor); never ask for a password (the repository is public); only https or a local path,
// nothing that runs a command (ext::). (A proxy still works through http_proxy / https_proxy.)
QProcessEnvironment toolEnvironment()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (const QString &k : env.keys()) if (k.startsWith(u"GIT_"_s)) env.remove(k);
    env.insert(u"GIT_CONFIG_NOSYSTEM"_s, u"1"_s);
    env.insert(u"GIT_CONFIG_GLOBAL"_s, u"/dev/null"_s);
    env.insert(u"GIT_TERMINAL_PROMPT"_s, u"0"_s);
    env.insert(u"GIT_ALLOW_PROTOCOL"_s, u"https:file"_s);
    env.insert(u"LC_ALL"_s, u"C"_s);
    return env;
}

// Runs a program, its output into the log; the exit code, -1 if it didn't start or took too long
int Runner::exec(const QString &program, const QStringList &args, const QString &dir, int timeoutMs)
{
    QFile l(log);
    if (l.open(QIODevice::Append)) l.write((u"$ "_s + program + u' ' + args.join(u' ') + u'\n').toUtf8());
    l.close();
    QProcess p;
    p.setProcessEnvironment(toolEnvironment());
    // A group of its own: on a time-out the whole build goes (make / ninja and the compilers), not only cmake
    p.setChildProcessModifier([] { ::setpgid(0, 0); });
    p.setWorkingDirectory(dir);
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.setStandardOutputFile(log, QIODevice::Append);
    p.setStandardInputFile(QProcess::nullDevice());
    p.start(program, args);
    if (!p.waitForStarted(10000)) return -1;
    if (!p.waitForFinished(timeoutMs)) {
        if (p.processId() > 0) ::kill(-pid_t(p.processId()), SIGKILL);
        p.waitForFinished(5000);
        return -1;
    }
    return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
}

QString Runner::tailOfLog() const
{
    QFile l(log);
    if (!l.open(QIODevice::ReadOnly)) return QString();
    QStringList lines = QString::fromUtf8(l.readAll()).split(u'\n');
    while (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    return u"    "_s + lines.mid(qMax(0, int(lines.size()) - 12)).join(u"\n    "_s);
}

// The pinned commit of the catalog's repository, only the plugin's folder: <work>/src/<id>. "" if it failed (said why)
QString Runner::fetch(const Entry &e, const QString &work)
{
    const QString git = QStandardPaths::findExecutable(u"git"_s);
    if (git.isEmpty()) { fail(t(u"git is needed to download plugins"_s)); return QString(); }
    const QString src = work + u"/src"_s;
    out << t(u"Downloading %1 (commit %2) from %3"_s).arg(e.id, e.commit.left(12), catalog.repository) << Qt::endl;
    const QStringList g{ u"-c"_s, u"core.hooksPath=/dev/null"_s, u"-C"_s, src };
    if (exec(git, { u"init"_s, u"-q"_s, src }, work, 30000) != 0
        || exec(git, g + QStringList{ u"remote"_s, u"add"_s, u"origin"_s, catalog.repository }, work, 30000) != 0
        // only that commit, without the file contents (they come with the checkout: only this folder's)
        || exec(git, g + QStringList{ u"-c"_s, u"fetch.fsckObjects=true"_s, u"fetch"_s, u"-q"_s, u"--depth=1"_s,
                                      u"--filter=blob:none"_s, u"origin"_s, e.commit }, work, 300000) != 0
        || exec(git, g + QStringList{ u"sparse-checkout"_s, u"set"_s, u"--no-cone"_s, u'/' + e.id + u'/' }, work, 30000) != 0
        || exec(git, g + QStringList{ u"checkout"_s, u"-q"_s, u"--detach"_s, e.commit }, work, 300000) != 0) {
        fail(t(u"Downloading failed (log: %1):"_s).arg(log) + u'\n' + tailOfLog());
        return QString();
    }
    // The commit id is a checksum of everything in it: what is checked out is exactly what the catalog names
    QProcess rp;
    rp.setProcessEnvironment(toolEnvironment());
    rp.start(git, g + QStringList{ u"rev-parse"_s, u"--verify"_s, u"HEAD^{commit}"_s });
    rp.waitForFinished(30000);
    const QString head = QString::fromUtf8(rp.readAllStandardOutput()).trimmed();
    if (head != e.commit) {
        fail(t(u"The download isn't the commit the catalog names (%1, not %2): not installed"_s).arg(head, e.commit));
        return QString();
    }
    return src + u'/' + e.id;
}

// Builds <srcDir> against the SDK and installs the file; "" when done, else why (already said)
QString Runner::buildAndInstall(const QString &srcDir, const QString &id, const QString &kind, const QString &work,
                                QJsonObject record)
{
    auto bad = [&](const QString &msg) { fail(msg); return msg; };
    // A JSON plugin (<name>.plugin.json in its folder, no CMakeLists.txt): checked as solwindd will, then copied
    const QString jsonSrc = srcDir + u'/' + id.section(u'/', 1) + u".plugin.json"_s;
    if (!QFileInfo::exists(srcDir + u"/CMakeLists.txt"_s) && QFileInfo::exists(jsonSrc)) {
        QFile jf(jsonSrc);
        if (!jf.open(QIODevice::ReadOnly)) return bad(t(u"Can't read %1"_s).arg(jsonSrc));
        QString why;
        const auto j = JsonPlugin::parse(jf.read(256 * 1024), id, &why);
        if (!j) return bad(t(u"%1 isn't a valid JSON plugin: %2"_s).arg(jsonSrc, why));
        if (!kind.isEmpty() && j->meta().kind != kind)
            return bad(t(u"The built file isn't the plugin %1 for this Solwind (%2): not installed"_s).arg(id, jsonSrc));
        return installFile(jsonSrc, id, u".plugin.json"_s, record);
    }
    QFile pj(srcDir + u"/plugin.json.in"_s);
    const QJsonObject meta = pj.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(pj.readAll()).object() : QJsonObject();
    if (!QFileInfo::exists(srcDir + u"/CMakeLists.txt"_s) || meta.value(u"id"_s).toString() != id)
        return bad(t(u"%1 has no plugin %2 (CMakeLists.txt, plugin.json.in with that id)"_s).arg(QDir(srcDir).absolutePath(), id));
    const QString wantKind = kind.isEmpty() ? meta.value(u"kind"_s).toString() : kind;
    const QString cmake = QStandardPaths::findExecutable(u"cmake"_s);
    if (cmake.isEmpty()) return bad(t(u"CMake is needed to build plugins"_s));
    if (!QFileInfo::exists(o.sdk + u"/SolwindSdkConfig.cmake"_s))
        return bad(t(u"Solwind's plugin SDK isn't there (%1): install Solwind with make install first"_s).arg(o.sdk));

    out << t(u"Building %1"_s).arg(id) << Qt::endl;
    const QString build = work + u"/build"_s;
    QStringList conf{ u"-S"_s, srcDir, u"-B"_s, build, u"-DCMAKE_BUILD_TYPE=Release"_s, u"-DSolwindSdk_DIR="_s + o.sdk };
    if (!QStandardPaths::findExecutable(u"ninja"_s).isEmpty()) conf << u"-G"_s << u"Ninja"_s;
    if (exec(cmake, conf, work, 300000) != 0 || exec(cmake, { u"--build"_s, build }, work, 1800000) != 0)
        return bad(t(u"Building failed (log: %1):"_s).arg(log) + u'\n' + tailOfLog());
    const QString built = build + u"/plugins/"_s + id + u".so"_s;

    // What solwindd will check, checked now (read from the file, it isn't loaded here)
    const QJsonObject m = QPluginLoader(built).metaData();
    const QJsonObject md = m.value(u"MetaData"_s).toObject();
    if (m.value(u"IID"_s).toString() != QLatin1String(SolwindPlugin_iid) || md.value(u"id"_s).toString() != id
        || md.value(u"kind"_s).toString() != wantKind || md.value(u"sdk"_s).toString() != QLatin1String(SOLWIND_SDK_ID))
        return bad(t(u"The built file isn't the plugin %1 for this Solwind (%2): not installed"_s).arg(id, built));
    return installFile(built, id, u".so"_s, record);
}

// Puts a checked plugin file into the plugin folder (as <id><suffix>) with its record; "" when done, else why
QString Runner::installFile(const QString &built, const QString &id, const QString &suffix, QJsonObject record)
{
    auto bad = [&](const QString &msg) { fail(msg); return msg; };
    // Into the plugin folder: only you can change it and its folders (solwindd refuses it otherwise); swapped in whole
    const QString brandDir = o.pluginDir + u'/' + id.section(u'/', 0, 0);
    const QFile::Permissions dirMode = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup
                                     | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther;
    if (!QDir().mkpath(brandDir)) return bad(t(u"Can't make %1"_s).arg(brandDir));
    for (const QString &d : { o.pluginDir, brandDir }) QFile::setPermissions(d, dirMode);
    const QString dest = o.pluginDir + u'/' + id + suffix;
    const QString other = o.pluginDir + u'/' + id + (suffix == u".so"_s ? u".plugin.json"_s : u".so"_s);
    const QString recordFile = o.pluginDir + u'/' + id + u".json"_s;
    // The old record goes first: a file without a record counts as installed by hand, never as the old one
    if (QFileInfo::exists(recordFile) && !QFile::remove(recordFile)) return bad(t(u"Can't remove %1"_s).arg(recordFile));
    QFile::remove(dest + u".new"_s);
    if (!QFile::copy(built, dest + u".new"_s)
        || !QFile::setPermissions(dest + u".new"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther)
        || ::rename(QFile::encodeName(dest + u".new"_s).constData(), QFile::encodeName(dest).constData()) != 0) {
        QFile::remove(dest + u".new"_s);
        return bad(t(u"Can't write %1"_s).arg(dest));
    }
    // (a plugin of the other kind of file with this id goes, once the new one is in: only one of them can be loaded)
    if (QFileInfo::exists(other) && !QFile::remove(other)) return bad(t(u"Can't remove %1"_s).arg(other));
    record.insert(u"id"_s, id);
    record.insert(u"sdk"_s, QLatin1String(SOLWIND_SDK_ID));
    record.insert(u"installed"_s, QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    // (what solwind plugin update compares with the catalog later)
    QSaveFile r(recordFile);
    if (!r.open(QIODevice::WriteOnly) || r.write(QJsonDocument(record).toJson()) < 0 || !r.commit())
        return bad(t(u"Can't write %1"_s).arg(recordFile));
    out << t(u"Installed %1 into %2"_s).arg(id, o.pluginDir) << Qt::endl;
    return QString();
}

void Runner::restartHint()
{
    // solwindd as a service has the systemd user manager's environment: another XDG_DATA_HOME means another folder
    QProcess p;
    p.start(u"systemctl"_s, { u"--user"_s, u"show-environment"_s });
    if (p.waitForFinished(5000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
        QString data;
        for (const QString &line : QString::fromUtf8(p.readAllStandardOutput()).split(u'\n'))
            if (line.startsWith(u"XDG_DATA_HOME="_s)) data = line.mid(14);
        if (!data.startsWith(u'/')) data = QDir::homePath() + u"/.local/share"_s;
        if (QDir::cleanPath(data + u"/solwind/plugins"_s) != QDir::cleanPath(o.pluginDir))
            out << t(u"Note: Solwind's background service looks for plugins in %1 (its XDG_DATA_HOME differs from this shell's)"_s)
                       .arg(data + u"/solwind/plugins"_s) << Qt::endl;
    }
    out << t(u"solwindd loads plugins when it starts: solwind restart"_s) << Qt::endl;
}

// The fan helper's plugins (PluginLoader::helperFolder(), /etc/solwind/plugins): JSON fan plugins the administrator
// installed (solwind helper install). solwindd asks them first for the fans (PluginLoader::createFan), so a fan plugin
// in the user's folder only drives the fans when none of these finds its hardware. Only read here; what solwindd
// doesn't load (not JSON, not a fan plugin, not valid, turned off, file rights) is left out as it leaves it out.
struct HelperPlugin { QString id, description; int priority = 100; };
static QList<HelperPlugin> helperPlugins()
{
    QList<HelperPlugin> out;
    const QString dir = QDir(PluginLoader::helperFolder()).absolutePath();
    QDirIterator it(dir, { u"*.plugin.json"_s }, QDir::Files, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) files << it.next();
    files.sort();
    for (const QString &f : files) {
        const QString id = QDir(dir).relativeFilePath(f).chopped(12);
        if (QFileInfo::exists(dir + u'/' + id + u".disabled"_s) || !PluginLoader::refusal(f, dir).isEmpty()) continue;
        QFile r(f);
        if (!r.open(QIODevice::ReadOnly)) continue;
        const QByteArray text = r.read(256 * 1024 + 1);
        if (text.size() > 256 * 1024) continue;
        QString why;
        const std::unique_ptr<JsonPlugin> j = JsonPlugin::parse(text, id, &why);
        if (!j || j->meta().kind != u"fan"_s) continue;
        out.append({ j->meta().id, j->meta().description, j->meta().priority });
    }
    // in the order solwindd asks them (PluginLoader: by priority, then id)
    std::stable_sort(out.begin(), out.end(), [](const HelperPlugin &a, const HelperPlugin &b) {
        return a.priority != b.priority ? a.priority < b.priority : a.id < b.id;
    });
    return out;
}

// The state of a catalog plugin here: none | current | update (another commit in the catalog) | sdk (built for another
// Solwind) | hand (no record) | local (from a local folder)
static QString stateOf(const std::optional<Installed> &i, const Entry &e)
{
    return !i ? u"none"_s : i->source.isEmpty() ? u"hand"_s : i->sdk != QLatin1String(SOLWIND_SDK_ID) ? u"sdk"_s
         : i->source == u"local"_s ? u"local"_s : i->commit != e.commit ? u"update"_s : u"current"_s;
}

int Runner::list(bool json)
{
    if (!loadCatalog()) return 1;
    const QList<Installed> have = installed(o.pluginDir);
    auto mine = [&](const QString &id) -> std::optional<Installed> {
        for (const Installed &i : have) if (i.id == id) return i;
        return std::nullopt;
    };
    const QList<HelperPlugin> helper = helperPlugins();
    // An installed fan plugin of the user's folder while the fan helper has one: that one comes first for the fans
    const QString helperFirst = helper.isEmpty() ? QString() : helper.first().id;
    auto behindHelper = [&](const Entry &e) { return !helperFirst.isEmpty() && e.kind == u"fan"_s && mine(e.id); };
    if (json) {
        // For the window's Plugins page: { plugins: [{ id, kind, description, tested, state, enabled, fits: yes|no|"",
        // helperFirst: the fan helper's plugin that comes first for the fans, "" if none }], others: [ids installed but
        // not in the catalog], helper: [{ id, description }: the fan helper's plugins] }
        QJsonArray list, others, helperList;
        for (const Entry &e : catalog.plugins) {
            const Fit f = fits(e.fits, o.sysRoot);
            list.append(QJsonObject{ { u"id"_s, e.id }, { u"kind"_s, e.kind }, { u"description"_s, e.description },
                                     { u"tested"_s, e.tested }, { u"state"_s, stateOf(mine(e.id), e) },
                                     { u"enabled"_s, !mine(e.id) || mine(e.id)->enabled },
                                     { u"fits"_s, f == Fit::Yes ? u"yes"_s : f == Fit::No ? u"no"_s : QString() },
                                     { u"helperFirst"_s, behindHelper(e) ? helperFirst : QString() } });
        }
        for (const Installed &i : have) if (!catalog.find(i.id)) others.append(i.id);
        for (const HelperPlugin &h : helper) helperList.append(QJsonObject{ { u"id"_s, h.id }, { u"description"_s, h.description } });
        out << QJsonDocument(QJsonObject{ { u"plugins"_s, list }, { u"others"_s, others }, { u"helper"_s, helperList } })
                   .toJson(QJsonDocument::Compact) << Qt::endl;
        return 0;
    }
    for (const Entry &e : catalog.plugins) {
        const auto i = mine(e.id);
        QString state = !i ? t(u"not installed"_s)
                      : i->source.isEmpty() ? t(u"installed by hand (solwind plugin install %1 puts the catalog's in)"_s).arg(e.id)
                      : i->sdk != QLatin1String(SOLWIND_SDK_ID) ? t(u"installed, built for another Solwind: solwind plugin update"_s)
                      : i->source == u"local"_s ? t(u"installed from a local folder"_s)
                      : i->commit != e.commit ? t(u"installed, an update is in the catalog: solwind plugin update"_s)
                      : t(u"installed, up to date"_s);
        const Fit f = fits(e.fits, o.sysRoot);
        const QString fit = f == Fit::Yes ? t(u"fits this computer"_s) : f == Fit::No ? t(u"doesn't fit this computer"_s) : QString();
        out << e.id << u"  ("_s << t(e.kind == u"fan"_s ? u"fans"_s : u"keyboard light"_s) << u")\n"_s
            << u"    "_s << e.description << u'\n'
            << u"    "_s << state << (i && !i->enabled ? u" · "_s + t(u"turned off"_s) : QString()) << (fit.isEmpty() ? QString() : u" · "_s + fit)
            << (e.tested.isEmpty() ? QString() : u" · "_s + t(u"tested on: %1"_s).arg(e.tested)) << Qt::endl;
        if (behindHelper(e))
            out << u"    "_s << t(u"Not used for the fans while the fan helper's %1 finds its fans (it comes first)"_s).arg(helperFirst) << Qt::endl;
    }
    for (const Installed &i : have)
        if (!catalog.find(i.id))
            out << i.id << u"\n    "_s << t(u"installed, not in the catalog (solwind plugin remove %1)"_s).arg(i.id) << Qt::endl;
    if (!helper.isEmpty()) {
        out << Qt::endl << t(u"The fan helper's plugins (%1), asked first for the fans:"_s).arg(PluginLoader::helperFolder()) << Qt::endl;
        for (const HelperPlugin &h : helper)
            out << h.id << u"  ("_s << t(u"fans"_s) << u")\n    "_s << h.description << u"\n    "_s
                << t(u"Installed for the fan helper; solwind helper remove %1 takes it out"_s).arg(h.id) << Qt::endl;
    }
    out << Qt::endl << t(u"Install one: solwind plugin install <name>"_s) << Qt::endl;
    return 0;
}

// One solwind plugin command that changes something at a time
bool Runner::lock(QLockFile &l)
{
    if (!QDir().mkpath(o.cacheDir)) { fail(t(u"Can't make %1"_s).arg(o.cacheDir)); return false; }
    QFile::setPermissions(o.cacheDir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    if (l.tryLock(0)) return true;
    fail(t(u"Another solwind plugin command is running"_s));
    return false;
}

int Runner::install(const QString &id, const QString &sourceDir) { return install(id, sourceDir, true); }

int Runner::install(const QString &id, const QString &sourceDir, bool hint)
{
    if (!notRoot()) return 1;
    if (!validId(id)) { err << t(u"Not a plugin name: %1 (solwind plugins lists them)"_s).arg(id) << Qt::endl; return 2; }
    const Entry *e = nullptr;
    if (sourceDir.isEmpty()) {
        if (!loadCatalog()) return 1;
        e = catalog.find(id);
        if (!e) { err << t(u"%1 isn't in the catalog (solwind plugins lists them)"_s).arg(id) << Qt::endl; return 2; }
    }
    // One at a time; everything of it under the cache folder, only yours
    QLockFile lk(o.cacheDir + u"/lock"_s);
    if (!lock(lk)) return 1;
    // A plugin that isn't there has no state: a marker its file left behind (deleted by hand) would turn the new one off
    if (fileOf(id).isEmpty()) QFile::remove(o.pluginDir + u'/' + id + u".disabled"_s);
    // A test was of the files tested: a new version (update, another source) is untested again until asked
    QFile::remove(o.pluginDir + u'/' + id + u".testing"_s);
    const QString work = o.cacheDir + u'/' + QString(id).replace(u'/', u'-');
    QDir(work).removeRecursively();
    if (!QDir().mkpath(work)) return fail(t(u"Can't make %1"_s).arg(work));
    log = work + u"/log.txt"_s;

    QJsonObject record;
    QString src;
    if (e) {
        src = fetch(*e, work);
        if (src.isEmpty()) return 1;
        record = { { u"source"_s, u"catalog"_s }, { u"commit"_s, e->commit }, { u"repository"_s, catalog.repository } };
    } else {
        src = QDir(sourceDir).absoluteFilePath(id);
        out << t(u"From a local folder, not checked against the catalog: %1"_s).arg(src) << Qt::endl;
        record = { { u"source"_s, u"local"_s }, { u"path"_s, src } };
    }
    if (!buildAndInstall(src, id, e ? e->kind : QString(), work, record).isEmpty()) return 1;
    QDir(work).removeRecursively();
    if (hint) restartHint();
    return 0;
}

int Runner::fetchJson(const QString &id, QTextStream &to)
{
    if (!notRoot()) return 1;
    if (!validId(id)) { err << t(u"Not a plugin name: %1 (solwind plugins lists them)"_s).arg(id) << Qt::endl; return 2; }
    if (!loadCatalog()) return 1;
    const Entry *e = catalog.find(id);
    if (!e) { err << t(u"%1 isn't in the catalog (solwind plugins lists them)"_s).arg(id) << Qt::endl; return 2; }
    if (e->kind != u"fan"_s) return fail(t(u"%1 isn't a fan plugin: only fan plugins go to the fan helper (solwind plugin install %1)"_s).arg(id));
    QLockFile lk(o.cacheDir + u"/lock"_s);
    if (!lock(lk)) return 1;
    const QString work = o.cacheDir + u'/' + QString(id).replace(u'/', u'-') + u"-fetch"_s;
    QDir(work).removeRecursively();
    if (!QDir().mkpath(work)) return fail(t(u"Can't make %1"_s).arg(work));
    log = work + u"/log.txt"_s;
    const QString src = fetch(*e, work);
    if (src.isEmpty()) return 1;
    // Only a JSON plugin: nothing of it is built, nothing runs (the helper loads no code)
    const QString file = src + u'/' + id.section(u'/', 1) + u".plugin.json"_s;
    if (QFileInfo::exists(src + u"/CMakeLists.txt"_s) || !QFileInfo::exists(file) || QFileInfo(file).isSymLink())
        return fail(t(u"%1 isn't a JSON plugin (the fan helper takes only those): its folder has no %2"_s).arg(id, QFileInfo(file).fileName()));
    // (and really in its own folder of the download: no link in the way leads elsewhere)
    const QString real = QFileInfo(file).canonicalFilePath(), base = QFileInfo(src).canonicalFilePath();
    if (real.isEmpty() || base.isEmpty() || !real.startsWith(base + u'/') || QFileInfo(src).isSymLink())
        return fail(t(u"%1 isn't a JSON plugin (the fan helper takes only those): its folder has no %2"_s).arg(id, QFileInfo(file).fileName()));
    QFile f(real);
    if (!f.open(QIODevice::ReadOnly)) return fail(t(u"Can't read %1"_s).arg(file));
    const QByteArray text = f.read(256 * 1024 + 1);
    QString why;
    const auto j = text.size() <= 256 * 1024 ? JsonPlugin::parse(text, id, &why) : nullptr;
    if (!j) return fail(t(u"%1 isn't a valid JSON plugin: %2"_s).arg(file, why.isEmpty() ? u"bigger than 256 KiB"_s : why));
    if (j->meta().kind != u"fan"_s) return fail(t(u"%1 isn't a fan plugin: only fan plugins go to the fan helper (solwind plugin install %1)"_s).arg(id));
    to << QString::fromUtf8(text);
    to.flush();
    QDir(work).removeRecursively();
    return 0;
}

int Runner::update(const QStringList &ids)
{
    if (!notRoot() || !loadCatalog()) return 1;
    for (const QString &id : ids)
        if (!validId(id)) { err << t(u"Not a plugin name: %1 (solwind plugins lists them)"_s).arg(id) << Qt::endl; return 2; }
    int done = 0, failed = 0;
    for (const Installed &i : installed(o.pluginDir)) {
        if (!ids.isEmpty() && !ids.contains(i.id)) continue;
        const Entry *e = catalog.find(i.id);
        if (!e) { out << t(u"%1: not in the catalog, left as it is"_s).arg(i.id) << Qt::endl; continue; }
        if (i.source == u"local"_s && !ids.contains(i.id)) {
            out << t(i.sdk == QLatin1String(SOLWIND_SDK_ID)
                         ? u"%1: installed from a local folder, left as it is (solwind plugin update %1 puts the catalog's in)"_s
                         : u"%1: installed from a local folder for another Solwind, so it isn't loaded. Install it from its folder again, or: solwind plugin update %1"_s).arg(i.id) << Qt::endl;
            continue;
        }
        if (i.source == u"catalog"_s && i.commit == e->commit && i.sdk == QLatin1String(SOLWIND_SDK_ID)) continue;
        // a new commit, another Solwind, or not installed by this tool: the catalog's, built for this Solwind
        if (i.source.isEmpty()) out << t(u"%1: installed by hand, replaced by the catalog's"_s).arg(i.id) << Qt::endl;
        Runner one(o, i18n, out, err);
        if (one.install(i.id, QString(), false) == 0) ++done; else ++failed;
    }
    for (const QString &id : ids)
        if (fileOf(id).isEmpty()) {
            err << t(u"%1 isn't installed"_s).arg(id) << Qt::endl;
            ++failed;
        }
    if (!done && !failed) out << t(u"Everything is up to date"_s) << Qt::endl;
    if (done) restartHint();
    return failed ? 1 : 0;
}

int Runner::remove(const QString &id)
{
    if (!notRoot()) return 1;
    if (!validId(id)) { err << t(u"Not a plugin name: %1 (solwind plugins lists them)"_s).arg(id) << Qt::endl; return 2; }
    QLockFile lk(o.cacheDir + u"/lock"_s);
    if (!lock(lk)) return 1;
    if (fileOf(id).isEmpty()) return fail(t(u"%1 isn't installed"_s).arg(id));
    for (QString f = fileOf(id); !f.isEmpty(); f = fileOf(id))   // (both kinds, if both are there)
        if (!QFile::remove(f)) return fail(t(u"Can't remove %1"_s).arg(f));
    QFile::remove(o.pluginDir + u'/' + id + u".json"_s);
    QFile::remove(o.pluginDir + u'/' + id + u".disabled"_s);
    QFile::remove(o.pluginDir + u'/' + id + u".testing"_s);
    QDir(o.pluginDir).rmdir(id.section(u'/', 0, 0));     // (only if empty)
    out << t(u"Removed %1. It stays loaded until solwindd starts again: solwind restart"_s).arg(id) << Qt::endl;
    return 0;
}

// Off: a file next to the plugin, which solwindd doesn't open then. Nothing of the plugin changes.
int Runner::setEnabled(const QString &id, bool on)
{
    if (!notRoot()) return 1;
    if (!validId(id)) { err << t(u"Not a plugin name: %1 (solwind plugins lists them)"_s).arg(id) << Qt::endl; return 2; }
    QLockFile lk(o.cacheDir + u"/lock"_s);
    if (!lock(lk)) return 1;
    if (fileOf(id).isEmpty()) return fail(t(u"%1 isn't installed"_s).arg(id));
    const QString marker = o.pluginDir + u'/' + id + u".disabled"_s;
    if (on ? QFileInfo::exists(marker) && !QFile::remove(marker) : !QFile(marker).open(QIODevice::WriteOnly))
        return fail(t(u"Can't change %1"_s).arg(marker));
    out << t(on ? u"Turned %1 on."_s : u"Turned %1 off."_s).arg(id) << Qt::endl;
    restartHint();
    return 0;
}
// Testing an untested fan plugin on this laptop: a marker next to it lets solwindd write through it (FanController).
// Asked first: nobody ran it on this hardware.
int Runner::setTesting(const QString &id, bool on, bool yes)
{
    if (!notRoot()) return 1;
    if (!validId(id)) { err << t(u"Not a plugin name: %1 (solwind plugins lists them)"_s).arg(id) << Qt::endl; return 2; }
    QLockFile lk(o.cacheDir + u"/lock"_s);
    if (!lock(lk)) return 1;
    const QString file = fileOf(id);
    if (file.isEmpty()) return fail(t(u"%1 isn't installed"_s).arg(id));
    const QString marker = o.pluginDir + u'/' + id + u".testing"_s;
    if (!on) {
        if (QFileInfo::exists(marker) && !QFile::remove(marker)) return fail(t(u"Can't change %1"_s).arg(marker));
        out << t(u"%1 isn't tested here any more: it only reads the fans again."_s).arg(id) << Qt::endl;
        restartHint();
        return 0;
    }
    // Only an untested fan plugin: a keyboard one has no such level, a tested one writes anyway, a read-only one never
    QString kind, trust;
    if (file.endsWith(u".plugin.json"_s)) {
        QFile f(file);
        QString why;
        const auto j = f.open(QIODevice::ReadOnly) ? JsonPlugin::parse(f.read(256 * 1024), id, &why) : nullptr;
        if (!j) return fail(t(u"%1 isn't a valid JSON plugin: %2"_s).arg(file, why));
        kind = j->meta().kind;
        if (kind == u"fan"_s) {
            // (on this laptop: writeTested only on the boards it was tested on)
            const auto tr = j->fanSpec().trustHere(Paths::fromEnvironment());
            trust = tr == JsonFanSpec::Trust::WriteTested ? u"writeTested"_s : tr == JsonFanSpec::Trust::Untested ? u"untested"_s : u"readOnly"_s;
        }
    } else {
        kind = QPluginLoader(file).metaData().value(u"MetaData"_s).toObject().value(u"kind"_s).toString();
        // (a C++ plugin's trust is in its code: only an untested one writes because of this; solwindd says so)
        if (kind == u"fan"_s) out << t(u"Only if %1 says it is untested does this change anything: solwindd's log says whether it is being tested."_s).arg(id) << Qt::endl;
    }
    if (kind != u"fan"_s) return fail(t(u"%1 isn't a fan plugin: only fan plugins are tested this way"_s).arg(id));
    if (trust == u"writeTested"_s) return fail(t(u"%1 is tested already: it writes without this"_s).arg(id));
    if (trust == u"readOnly"_s) return fail(t(u"%1 only reads the fans: there is nothing to test"_s).arg(id));
    out << t(u"Nobody has tested %1 on hardware yet. While you test it, Solwind writes fan speeds through it. The safety limit and handing the fans back still work, but a wrong plugin can leave a fan too slow."_s).arg(id) << Qt::endl
        << t(u"Test it plugged in, watching the temperatures and the fan speeds (RPM). Stop it with: solwind plugin test %1 off"_s).arg(id) << Qt::endl;
    if (!yes) {
        if (!::isatty(0)) return fail(t(u"Not asked in a terminal: add --yes to confirm"_s));
        out << t(u"Test it? Type yes:"_s) << ' ' << Qt::flush;
        QTextStream in(stdin);
        const QString a = in.readLine().trimmed().toLower();
        if (a != u"yes"_s && a != u"evet"_s) { out << t(u"Nothing changed."_s) << Qt::endl; return 1; }
    }
    QFile m(marker);
    if (!m.open(QIODevice::WriteOnly)) return fail(t(u"Can't change %1"_s).arg(marker));
    out << t(u"%1 is being tested on this laptop."_s).arg(id) << Qt::endl;
    restartHint();
    return 0;
}

} // namespace

int run(const QStringList &args, const Options &options, const I18n &i18n, QTextStream &out, QTextStream &err)
{
    Runner r(options, i18n, out, err);
    const QString cmd = args.value(0);
    const QStringList rest = args.mid(1);
    auto usage = [&] {
        err << i18n.tIn(options.lang, u"Usage: solwind plugin list | install <name> | install --source <folder> <name> | update [<name>...] | remove <name> | enable <name> | disable <name> | test <name> [off] | probe [--out <folder>] | check <file>"_s)
            << Qt::endl;
        return 2;
    };
    // (only reading /sys and the file: no catalog, nothing installed)
    Paths paths;
    paths.sysRoot = options.sysRoot;
    if (cmd == u"probe"_s && rest.isEmpty()) return probe::runProbe(paths, QString(), options.lang, i18n, out, err);
    if (cmd == u"probe"_s && rest.size() == 2 && rest[0] == u"--out"_s && !rest[1].isEmpty())
        return probe::runProbe(paths, rest[1], options.lang, i18n, out, err);
    if (cmd == u"check"_s && rest.size() == 1)
        return probe::runCheck(paths, rest[0], PluginLoader::helperFolder(), options.lang, i18n, out, err);
    if (cmd == u"fetch"_s && rest.size() == 1) {
        // (what it says goes to err: out is the plugin's text only)
        Runner quiet(options, i18n, err, err);
        return quiet.fetchJson(rest[0], out);
    }
    if (cmd == u"list"_s && rest.isEmpty()) return r.list(false);
    if (cmd == u"list"_s && rest == QStringList{ u"--json"_s }) return r.list(true);
    if (cmd == u"install"_s && rest.size() == 1) return r.install(rest[0], QString());
    if (cmd == u"install"_s && rest.size() == 3 && rest[0] == u"--source"_s && !rest[1].isEmpty()) return r.install(rest[2], rest[1]);
    if (cmd == u"update"_s) return r.update(rest);
    if (cmd == u"remove"_s && rest.size() == 1) return r.remove(rest[0]);
    if (cmd == u"enable"_s && rest.size() == 1) return r.setEnabled(rest[0], true);
    if (cmd == u"disable"_s && rest.size() == 1) return r.setEnabled(rest[0], false);
    if (cmd == u"test"_s && rest.size() == 1) return r.setTesting(rest[0], true, false);
    if (cmd == u"test"_s && rest.size() == 2 && rest[1] == u"--yes"_s) return r.setTesting(rest[0], true, true);
    if (cmd == u"test"_s && rest.size() == 2 && rest[1] == u"off"_s) return r.setTesting(rest[0], false, false);
    return usage();
}
}
