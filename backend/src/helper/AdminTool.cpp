// SAFETY: run as root. Writes only helper.conf, files under the plugin folder named by a checked <Brand>/<name>, and
// marks under the testing folder; every file atomically (a new file renamed over), owner's, 0644, in folders only the
// owner can change. A plugin is the text given on stdin, checked by the same parser the helper uses.
#include "AdminTool.h"

#include "fan/JsonFanSpec.h"
#include "fan/RootFiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>

#include <sys/stat.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
bool validId(const QString &id)
{
    static const QRegularExpression re(u"^[A-Za-z0-9_-]{1,64}/[A-Za-z0-9_-][A-Za-z0-9_.-]{0,63}$"_s);
    return re.match(id).hasMatch() && !id.contains(u".."_s);
}

// A folder of the helper's: made if missing (0755), and then it must be safe like the files in it
bool folder(const QString &dir, const HelperOptions &o, const QString &top, QTextStream &err)
{
    if (!QFileInfo(dir).isDir()) {
        // (one level at a time, each 0755 whatever the umask)
        QString path;
        for (const QString &part : dir.split(u'/', Qt::SkipEmptyParts)) {
            path += u'/' + part;
            if (QFileInfo(path).isDir()) continue;
            if (::mkdir(QFile::encodeName(path).constData(), 0755) != 0 || ::chmod(QFile::encodeName(path).constData(), 0755) != 0) {
                err << u"can't make %1"_s.arg(path) << Qt::endl;
                return false;
            }
        }
    }
    if (const QString why = rootfiles::unsafeFile(dir, o.owner, top); !why.isEmpty()) { err << why << Qt::endl; return false; }
    return true;
}

bool writeFile(const QString &path, const QByteArray &text, QTextStream &err)
{
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) { err << u"%1: %2"_s.arg(path, f.errorString()) << Qt::endl; return false; }
    f.write(text);
    f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther);
    if (!f.commit()) { err << u"%1: %2"_s.arg(path, f.errorString()) << Qt::endl; return false; }
    return true;
}

int allow(const HelperOptions &o, uint uid, bool on, QTextStream &out, QTextStream &err)
{
    if (uid == 0) { err << "root never writes fans through the helper" << Qt::endl; return 2; }
    QList<uint> list;
    double limit = -1;
    if (QFileInfo::exists(o.configFile)) {
        QString error, note;
        const auto c = HelperConfig::load(o.configFile, o.owner, &error, &note);
        if (!c) { err << error << Qt::endl << "fix or remove it first" << Qt::endl; return 1; }
        list = c->allow;
        // (kept as it was written: only a limit given in the file is written back)
        QFile f(o.configFile);
        if (f.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(f.readAll()).object().contains(u"limit"_s)) limit = c->limit;
    }
    if (!folder(QFileInfo(o.configFile).absolutePath(), o, QFileInfo(o.configFile).absolutePath(), err)) return 1;
    list.removeAll(uid);
    if (on) list << uid;
    QJsonArray a;
    for (uint u : list) a << qint64(u);
    QJsonObject c{ { u"allow"_s, a } };
    if (limit >= 0) c.insert(u"limit"_s, limit);
    if (!writeFile(o.configFile, QJsonDocument(c).toJson(QJsonDocument::Indented), err)) return 1;
    out << (on ? u"uid %1 may write fan speeds through the helper"_s : u"uid %1 may not write fan speeds any more"_s).arg(uid) << Qt::endl;
    return 0;
}

int install(const HelperOptions &o, const QByteArray &text, QTextStream &out, QTextStream &err)
{
    if (text.size() > 256 * 1024) { err << "bigger than 256 KiB" << Qt::endl; return 1; }
    const QString id = QJsonDocument::fromJson(text).object().value(u"id"_s).toString();
    if (!validId(id)) { err << "the file's \"id\" isn't <Brand>/<name>" << Qt::endl; return 1; }
    QString why;
    const auto file = JsonPluginFile::parse(text, id, &why);
    if (!file) { err << why << Qt::endl; return 1; }
    if (file->kind != u"fan"_s) { err << "the helper uses fan plugins only" << Qt::endl; return 1; }
    if (!JsonFanSpec::parse(file->part, id, &why)) { err << why << Qt::endl; return 1; }
    if (!folder(o.pluginDir + u'/' + file->brand, o, o.pluginDir, err)) return 1;
    const QString path = o.pluginDir + u'/' + id + u".plugin.json"_s;
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) == 0 && S_ISLNK(st.st_mode)) { err << path << " is a link" << Qt::endl; return 1; }
    if (!writeFile(path, text, err)) return 1;
    out << u"installed for the helper: %1 (restart Solwind: solwind restart)"_s.arg(path) << Qt::endl;
    return 0;
}

int remove(const HelperOptions &o, const QString &id, QTextStream &out, QTextStream &err)
{
    if (!validId(id)) { err << "not <Brand>/<name>" << Qt::endl; return 2; }
    const QString path = o.pluginDir + u'/' + id + u".plugin.json"_s;
    if (!QFileInfo::exists(path) && !QFileInfo(path).isSymLink()) { err << id << " isn't installed for the helper" << Qt::endl; return 1; }
    if (!QFile::remove(path)) { err << "can't remove " << path << Qt::endl; return 1; }
    QFile::remove(o.testingDir + u'/' + id);
    out << u"removed: %1"_s.arg(path) << Qt::endl;
    return 0;
}

int test(const HelperOptions &o, const QString &id, bool on, QTextStream &out, QTextStream &err)
{
    if (!validId(id)) { err << "not <Brand>/<name>" << Qt::endl; return 2; }
    const QString mark = o.testingDir + u'/' + id;
    if (!on) {
        QFile::remove(mark);
        out << u"%1 isn't tested here any more: it only reads the fans again"_s.arg(id) << Qt::endl;
        return 0;
    }
    if (!QFileInfo::exists(o.pluginDir + u'/' + id + u".plugin.json"_s)) { err << id << " isn't installed for the helper" << Qt::endl; return 1; }
    if (!folder(o.testingDir + u'/' + id.section(u'/', 0, 0), o, QFileInfo(o.testingDir).absolutePath(), err)) return 1;
    if (!writeFile(mark, rootfiles::markNow(), err)) return 1;
    out << u"%1 may write the fans for 2 hours (until a reboot at most); watch them. solwind helper test %1 off ends it"_s.arg(id) << Qt::endl;
    return 0;
}

bool uidArg(const QString &s, uint *uid)
{
    bool ok = false;
    const qulonglong v = s.toULongLong(&ok);
    if (!ok || v > 4294967294ULL) return false;
    *uid = uint(v);
    return true;
}
}

int adminCommand(const HelperOptions &o, const QStringList &args, const QByteArray &stdinText, QTextStream &out, QTextStream &err)
{
    const QString cmd = args.value(0);
    uint uid = 0;
    if ((cmd == u"--allow"_s || cmd == u"--deny"_s) && args.size() == 2 && uidArg(args[1], &uid))
        return allow(o, uid, cmd == u"--allow"_s, out, err);
    if (cmd == u"--install"_s && args.size() == 1) return install(o, stdinText, out, err);
    if (cmd == u"--remove"_s && args.size() == 2) return remove(o, args[1], out, err);
    if (cmd == u"--test"_s && (args.size() == 2 || (args.size() == 3 && args[2] == u"off"_s)))
        return test(o, args[1], args.size() == 2, out, err);
    err << "usage: solwind-helper [--hand-back | --allow <uid> | --deny <uid> | --install < file | --remove <Brand>/<name> |"
           " --test <Brand>/<name> [off]]" << Qt::endl;
    return 2;
}
