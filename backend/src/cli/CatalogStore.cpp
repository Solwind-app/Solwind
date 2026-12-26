#include "CatalogStore.h"

#include "ToolProcess.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>

using namespace Qt::StringLiterals;

namespace PluginTool {

namespace {
// The same in Solwind-plugins' tools/catalog.py, which publishes: the branch and its files, what a signature is made
// for (ssh-keygen -n) and who signs (-I)
const QString kBranch = u"catalog"_s, kJson = u"catalog.json"_s, kSignature = u"catalog.json.sig"_s;
const QString kPurpose = u"plugin-catalog@solwind"_s, kSigner = u"catalog@solwind"_s;
// (a plugin's entry is under 1 KiB)
constexpr qint64 kMaxJson = 1024 * 1024, kMaxSignature = 16 * 1024;
// What the server may send (one pack file: fetch.unpackLimit), so that it can't fill the disk
constexpr qint64 kMaxFetch = 8 * kMaxJson;

QString program(const QString &name, QString *why)
{
    const QString p = QStandardPaths::findExecutable(name);
    if (p.isEmpty()) *why = u"%1 isn't installed"_s.arg(name);
    return p;
}

std::optional<QByteArray> readUpTo(const QString &path, qint64 most, QString *why)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { *why = f.errorString(); return std::nullopt; }
    QByteArray text = f.read(most + 1);
    if (text.size() > most) { *why = u"bigger than %1 KiB"_s.arg(most / 1024); return std::nullopt; }
    return text;
}
} // namespace

bool CatalogStore::hasKeys() const
{
    QString why;
    const auto text = readUpTo(m_files.signers, kMaxJson, &why);
    if (!text) return false;
    for (const QByteArray &line : text->split('\n'))
        if (const QByteArray l = line.trimmed(); !l.isEmpty() && !l.startsWith('#')) return true;
    return false;
}

bool CatalogStore::signedWell(const Signed &s, QString *why) const
{
    const QString keygen = program(u"ssh-keygen"_s, why);
    if (keygen.isEmpty()) return false;
    QTemporaryFile signature;
    if (!signature.open() || signature.write(s.signature) != s.signature.size() || !signature.flush()) {
        *why = signature.errorString();
        return false;
    }
    return toolOutput(keygen, { u"-Y"_s, u"verify"_s, u"-f"_s, m_files.signers, u"-I"_s, kSigner, u"-n"_s, kPurpose,
                                u"-s"_s, signature.fileName() }, 10000, why, s.json).has_value();
}

std::optional<CatalogStore::Text> CatalogStore::bundled(QString *why) const
{
    const auto json = readUpTo(m_files.bundled, kMaxJson, why);
    Text t;
    if (!json || !parseCatalog(*json, &t.catalog, why)) return std::nullopt;
    t.json = *json;
    return t;
}

std::optional<CatalogStore::Text> CatalogStore::kept() const
{
    QString why;
    if (!hasKeys()) return std::nullopt;
    const auto file = readUpTo(m_files.kept, 2 * (kMaxSignature + kMaxJson), &why);
    if (!file) return std::nullopt;
    const QJsonObject o = QJsonDocument::fromJson(*file).object();
    const Signed s{ QByteArray::fromBase64(o.value(kJson).toString().toLatin1()), QByteArray::fromBase64(o.value(kSignature).toString().toLatin1()) };
    Text t;
    if (!signedWell(s, &why) || !parseCatalog(s.json, &t.catalog, &why)) return std::nullopt;
    t.json = s.json;
    return t;
}

bool CatalogStore::keep(const Signed &s, QString *why) const
{
    // One file, so that the two always belong together; both exactly as they came: what was checked is what is read again
    const QByteArray text = QJsonDocument(QJsonObject{ { kJson, QString::fromLatin1(s.json.toBase64()) },
                                                       { kSignature, QString::fromLatin1(s.signature.toBase64()) } }).toJson();
    QSaveFile f(m_files.kept);
    if (f.open(QIODevice::WriteOnly) && f.write(text) == text.size() && f.commit()) return true;
    *why = u"%1: %2"_s.arg(m_files.kept, f.errorString());
    return false;
}

std::optional<CatalogStore::Loaded> CatalogStore::load(QString *why) const
{
    const auto b = bundled(why);
    auto k = kept();
    if (!k || (b && k->catalog.serial <= b->catalog.serial)) return b ? std::optional(Loaded{ b->catalog, false }) : std::nullopt;
    for (Entry &e : k->catalog.plugins)
        if (const Entry *ours = b ? b->catalog.find(e.id) : nullptr; ours && !e.forThisSolwind()) e.older = ours->commitHere();
    return Loaded{ k->catalog, true };
}

std::optional<CatalogStore::Signed> CatalogStore::download(const QString &repository, int timeoutMs, Asked *asked) const
{
    asked->what = Refresh::Failed;
    const QString git = program(u"git"_s, &asked->why);
    // (looked for before asking: without it nothing that comes back could be checked)
    if (git.isEmpty() || program(u"ssh-keygen"_s, &asked->why).isEmpty()) return std::nullopt;
    QTemporaryDir work;
    if (!work.isValid()) { asked->why = work.errorString(); return std::nullopt; }
    const QStringList g{ u"-c"_s, u"core.hooksPath=/dev/null"_s, u"-C"_s, work.path() };
    if (!toolOutput(git, g + QStringList{ u"init"_s, u"-q"_s, u"--bare"_s }, 10000, &asked->why)
        || !toolOutput(git, g + QStringList{ u"-c"_s, u"fetch.fsckObjects=true"_s, u"-c"_s, u"fetch.unpackLimit=1"_s, u"fetch"_s, u"-q"_s, u"--depth=1"_s, u"--no-tags"_s,
                                             repository, u"refs/heads/"_s + kBranch }, timeoutMs, &asked->why, {}, kMaxFetch))
        return std::nullopt;
    // It answered: from here on a wrong answer is the server's
    asked->what = Refresh::Refused;
    auto file = [&](const QString &name, qint64 most) -> std::optional<QByteArray> {
        const QString object = u"FETCH_HEAD:"_s + name;
        const auto size = toolOutput(git, g + QStringList{ u"cat-file"_s, u"-s"_s, object }, 10000, &asked->why);
        if (!size) return std::nullopt;
        if (size->trimmed().toLongLong() > most) { asked->why = u"%1 is bigger than %2 KiB"_s.arg(name).arg(most / 1024); return std::nullopt; }
        return toolOutput(git, g + QStringList{ u"cat-file"_s, u"blob"_s, object }, 10000, &asked->why);
    };
    const auto json = file(kJson, kMaxJson), signature = json ? file(kSignature, kMaxSignature) : std::nullopt;
    if (!signature) return std::nullopt;
    return Signed{ *json, *signature };
}

CatalogStore::Asked CatalogStore::refresh(qint64 maxAgeS, int timeoutMs) const
{
    if (!hasKeys()) return { Refresh::Off };
    // One at a time: of two, the older answer could come last. The other one then finds what the first one got
    QDir().mkpath(QFileInfo(m_files.kept).absolutePath());
    QLockFile lock(m_files.kept + u".lock"_s);
    if (!lock.tryLock(timeoutMs)) return { Refresh::Failed, u"%1.lock can't be locked"_s.arg(m_files.kept) };
    QString why;
    const auto b = bundled(&why), k = kept();
    if (!b && !k) return { Refresh::Failed, why };
    // (the file is written again whenever the server answered with nothing newer: its time is when that was)
    const qint64 age = QFileInfo(m_files.kept).lastModified().secsTo(QDateTime::currentDateTime());
    if (k && age >= 0 && age < maxAgeS) return { Refresh::Recent };
    const Text &here = k && (!b || k->catalog.serial > b->catalog.serial) ? *k : *b;

    Asked asked{ Refresh::Failed };
    const auto s = download(here.catalog.repository, timeoutMs, &asked);
    if (!s) return asked;
    // Signed first: nothing of an unsigned text is read
    Catalog there;
    if (!signedWell(*s, &why) || !parseCatalog(s->json, &there, &why)) return { Refresh::Refused, why };
    if (there.serial < here.catalog.serial)
        return { Refresh::Refused, u"it is older (number %1) than the one here (%2)"_s.arg(there.serial).arg(here.catalog.serial) };
    const bool same = there.serial == here.catalog.serial;
    if (same && s->json != here.json)
        return { Refresh::Refused, u"it has the number of the one here (%1) but says something else"_s.arg(there.serial) };
    if (!keep(*s, &why)) return { Refresh::Failed, why };
    return { same ? Refresh::Same : Refresh::New };
}
}
