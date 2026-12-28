#include "RootFiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>

#include <ctime>

#include <sys/stat.h>

using namespace Qt::StringLiterals;

QString rootfiles::unsafeFile(const QString &path, uid_t owner, const QString &top)
{
    struct stat st{};
    const QByteArray p = QFile::encodeName(path);
    if (::lstat(p.constData(), &st) != 0) return u"%1 can't be read"_s.arg(path);
    if (S_ISLNK(st.st_mode)) return u"%1 is a link"_s.arg(path);
    if (st.st_uid != owner) return u"%1 doesn't belong to uid %2"_s.arg(path).arg(owner);
    if (st.st_mode & (S_IWGRP | S_IWOTH)) return u"others can change %1"_s.arg(path);
    // every folder above it, up to and with `top`
    const QString t = QDir::cleanPath(top);
    for (QString dir = QFileInfo(path).absolutePath(); dir == t || dir.startsWith(t + u'/'); dir = QFileInfo(dir).path()) {
        struct stat ds{};
        if (::lstat(QFile::encodeName(dir).constData(), &ds) != 0 || S_ISLNK(ds.st_mode)) return u"%1 can't be checked"_s.arg(dir);
        if (ds.st_uid != owner) return u"%1 doesn't belong to uid %2"_s.arg(dir).arg(owner);
        if (ds.st_mode & (S_IWGRP | S_IWOTH)) return u"others can change %1"_s.arg(dir);
        if (dir == t) break;
    }
    return QString();
}

QByteArray rootfiles::bootId()
{
    QFile f(u"/proc/sys/kernel/random/boot_id"_s);
    return f.open(QIODevice::ReadOnly) ? f.read(64).trimmed() : QByteArray();
}

qint64 rootfiles::boottimeNs()
{
    timespec ts{};
    ::clock_gettime(CLOCK_BOOTTIME, &ts);
    return qint64(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

QByteArray rootfiles::markAt(qint64 madeNs)
{
    return bootId() + '\n' + QByteArray::number(madeNs) + '\n';
}

bool rootfiles::markValid(const QString &path, uid_t owner, const QString &top, qint64 now, qint64 *endsInMs, qint64 lastsNs)
{
    if (!QFileInfo::exists(path) || !unsafeFile(path, owner, top).isEmpty()) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QList<QByteArray> lines = f.read(256).split('\n');
    if (lines.size() < 2 || lines[0].trimmed() != bootId()) return false;   // (another boot's: no mark)
    bool okNum = false;
    const qint64 made = lines[1].trimmed().toLongLong(&okNum);
    if (!okNum || made > now || now - made >= lastsNs) return false;
    if (endsInMs) *endsInMs = (lastsNs - (now - made)) / 1000000;
    return true;
}
