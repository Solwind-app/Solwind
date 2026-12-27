#include "Catalog.h"

#include "fan/JsonFanSpec.h"
#include "plugins/Sysfs.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <QVersionNumber>

#include <algorithm>
#include <cmath>
#include <functional>

using namespace Qt::StringLiterals;

namespace PluginTool {

const Entry *Catalog::find(const QString &id) const
{
    for (const Entry &e : plugins) if (e.id == id) return &e;
    return nullptr;
}

bool Entry::forThisSolwind() const
{
    return needs.isEmpty() || QVersionNumber::fromString(QStringLiteral(SOLWIND_VERSION)) >= QVersionNumber::fromString(needs);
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

bool plainName(const QString &s) { return !s.isEmpty() && !s.contains(u'/'); }
bool sysPath(const QString &s) { return s.startsWith(u"/sys/"_s) && !s.contains(u".."_s); }

bool parseDriver(const QJsonObject &o, Fits::Driver *d)
{
    if (o.contains(u"path"_s)) {
        d->path = o.value(u"path"_s).toString();
        return o.size() == 1 && sysPath(d->path);
    }
    d->hwmon = o.value(u"hwmon"_s).toString();
    const bool files = o.contains(u"files"_s);
    return plainName(d->hwmon) && o.size() == (files ? 2 : 1) && (!files || stringList(o.value(u"files"_s), &d->files, plainName));
}

bool parseFits(const QJsonObject &o, Fits *f, QString *why)
{
    for (auto it = o.begin(); it != o.end(); ++it) {
        const QString k = it.key();
        bool ok = false;
        if (k == u"programs"_s)
            ok = stringList(*it, &f->programs, plainName);
        else if (k == u"paths"_s)
            ok = stringList(*it, &f->paths, sysPath);
        else if (k == u"vendors"_s)
            ok = stringList(*it, &f->vendors, [](const QString &s) { return !s.trimmed().isEmpty(); });
        else if (k == u"hwmon"_s)
            ok = stringList(*it, &f->hwmon, plainName);
        else if (k == u"drivers"_s) {
            const QJsonArray drivers = it->toArray();
            ok = !drivers.isEmpty();
            for (const QJsonValue &x : drivers) ok = parseDriver(x.toObject(), &f->drivers.emplaceBack()) && ok;
        }
        else if (k != u"leds"_s) { f->newer = true; continue; }
        else if (it->isArray()) {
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
    const double serial = root.value(u"serial"_s).toDouble(0);
    if ((root.contains(u"serial"_s) && !root.value(u"serial"_s).isDouble()) || serial < 0 || serial > 1e15 || serial != std::floor(serial)) {
        *why = u"serial isn't a whole number"_s;
        return false;
    }
    c.serial = qint64(serial);
    c.date = root.value(u"date"_s).toString();
    if (root.contains(u"date"_s) && !QDate::fromString(c.date, Qt::ISODate).isValid()) { *why = u"date isn't a date (yyyy-MM-dd)"_s; return false; }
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
        if (!v.isObject() || !validPluginId(en.id)) return bad(u"not a plugin id"_s);
        if (c.find(en.id)) return bad(u"listed twice"_s);
        if (!validCommit(en.commit)) return bad(u"the commit isn't a full commit id"_s);
        if (en.description.trimmed().isEmpty()) return bad(u"no description"_s);
        if (o.contains(u"fits"_s) && (!o.value(u"fits"_s).isObject() || !parseFits(o.value(u"fits"_s).toObject(), &en.fits, why)))
            return bad(why->isEmpty() ? u"fits isn't an object"_s : *why);
        en.sha256 = o.value(u"sha256"_s).toString();
        static const QRegularExpression sha256(u"\\A[0-9a-f]{64}\\z"_s);
        if (o.contains(u"sha256"_s) && !sha256.match(en.sha256).hasMatch()) return bad(u"sha256 isn't a checksum"_s);
        en.needs = o.value(u"needs"_s).toString();
        static const QRegularExpression version(u"\\A[0-9]{1,4}(\\.[0-9]{1,4}){1,2}\\z"_s);
        if (o.contains(u"needs"_s) && !version.match(en.needs).hasMatch()) return bad(u"needs isn't a version (1.2.0)"_s);
        // (a published catalog is read by every Solwind there is: one kind of plugin more must not take the others away)
        if (en.kind != u"fan"_s && en.kind != u"keyboard"_s) {
            if (en.kind.isEmpty()) return bad(u"no kind"_s);
            c.skipped << u"%1: kind %2"_s.arg(en.id, en.kind);
            continue;
        }
        // (a JSON plugin has its checksum, and one without, a fan service's, says it needs 1.3.0)
        if (en.sha256.isEmpty() && en.needs.isEmpty()) { c.built << en.id; continue; }
        c.plugins << en;
    }
    *out = c;
    return true;
}

Fit fits(const Fits &f, const QString &sysRoot)
{
    if (f.empty()) return Fit::Unknown;
    const QString sys = sysRoot + u"/sys"_s;
    Paths paths;
    paths.sysRoot = sysRoot;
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
    if (!f.hwmon.isEmpty()
        && std::none_of(f.hwmon.begin(), f.hwmon.end(), [&](const QString &name) { return !sysfs::findHwmon(paths, name).isEmpty(); }))
        return Fit::No;
    if (!f.drivers.isEmpty() && std::none_of(f.drivers.begin(), f.drivers.end(), [&](const Fits::Driver &d) {
            return d.path.isEmpty() ? !sysfs::findHwmon(paths, d.hwmon, d.files).isEmpty() : QFileInfo::exists(sysRoot + d.path);
        }))
        return Fit::No;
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
    return f.newer ? Fit::Unknown : Fit::Yes;
}
}
