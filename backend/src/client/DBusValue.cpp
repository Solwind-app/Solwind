#include "DBusValue.h"

#include <QDBusArgument>
#include <QDBusVariant>

#include <cmath>

using namespace Qt::StringLiterals;

namespace {
QVariant fromArgument(const QDBusArgument &a)
{
    switch (a.currentType()) {
    case QDBusArgument::BasicType:
    case QDBusArgument::VariantType:
        return dbusvalue::plain(a.asVariant());
    case QDBusArgument::ArrayType: {
        QVariantList l;
        a.beginArray();
        while (!a.atEnd()) l << fromArgument(a);
        a.endArray();
        return l;
    }
    case QDBusArgument::MapType: {
        QVariantMap m;
        a.beginMap();
        while (!a.atEnd()) {
            a.beginMapEntry();
            const QVariant k = fromArgument(a);
            const QVariant v = fromArgument(a);
            a.endMapEntry();
            m.insert(k.toString(), v);
        }
        a.endMap();
        return m;
    }
    case QDBusArgument::StructureType: {
        QVariantList l;
        a.beginStructure();
        while (!a.atEnd()) l << fromArgument(a);
        a.endStructure();
        return l;
    }
    default:
        return QVariant();
    }
}

// (a JavaScript number is a double: NaN or infinity is no whole number, whatever toInt() makes of it)
bool unusable(const QVariant &v) { return v.metaType().id() == QMetaType::Double && !std::isfinite(v.toDouble()); }
} // namespace

QVariant dbusvalue::plain(const QVariant &v)
{
    if (v.metaType() == QMetaType::fromType<QDBusVariant>()) return plain(v.value<QDBusVariant>().variant());
    if (v.metaType() == QMetaType::fromType<QDBusArgument>()) return fromArgument(v.value<QDBusArgument>());
    if (v.metaType() == QMetaType::fromType<QVariantList>()) {
        QVariantList l;
        for (const QVariant &x : v.toList()) l << plain(x);
        return l;
    }
    if (v.metaType() == QMetaType::fromType<QVariantMap>()) {
        QVariantMap m;
        const QVariantMap in = v.toMap();
        for (auto it = in.begin(); it != in.end(); ++it) m.insert(it.key(), plain(it.value()));
        return m;
    }
    return v;
}

QVariant dbusvalue::typed(const QVariant &v, const QString &type, bool *ok)
{
    *ok = true;
    if (type == u"i"_s || type == u"u"_s || type == u"x"_s) {
        if (unusable(v)) { *ok = false; return QVariant(); }
        return type == u"i"_s ? QVariant(v.toInt(ok)) : type == u"u"_s ? QVariant(v.toUInt(ok)) : QVariant(v.toLongLong(ok));
    }
    if (type == u"d"_s) return v.toDouble(ok);
    if (type == u"b"_s) return v.toBool();
    if (type == u"s"_s) return v.toString();
    if (type == u"as"_s) return v.toStringList();
    if (type == u"ad"_s) {
        QList<double> l;
        for (const QVariant &x : v.toList()) l << x.toDouble();
        return QVariant::fromValue(l);
    }
    if (type == u"a{sv}"_s) {
        *ok = v.canConvert<QVariantMap>();
        return v.toMap();                                 // (nested lists go out as av, maps as a{sv})
    }
    if (type == u"v"_s) return QVariant::fromValue(QDBusVariant(v));
    *ok = false;
    return QVariant();
}

QString dbusvalue::missing(const QVariant &v, const QString &name)
{
    if (!v.isValid() || v.metaType() == QMetaType::fromType<std::nullptr_t>()) return name;
    if (v.metaType() == QMetaType::fromType<QVariantList>()) {
        for (const QVariant &x : v.toList()) if (const QString m = missing(x, name); !m.isEmpty()) return m;
    } else if (v.metaType() == QMetaType::fromType<QVariantMap>()) {
        const QVariantMap in = v.toMap();
        for (auto it = in.begin(); it != in.end(); ++it) if (const QString m = missing(it.value(), it.key()); !m.isEmpty()) return m;
    }
    return QString();
}

QStringList dbusvalue::split(const QString &sig)
{
    QStringList out;
    qsizetype i = 0;
    while (i < sig.size()) {
        qsizetype j = i;
        int depth = 0;
        do {
            const QChar c = sig[j];
            if (c == u'(' || c == u'{') ++depth;
            else if (c == u')' || c == u'}') --depth;
            ++j;
        } while (j < sig.size() && (depth > 0 || sig[j - 1] == u'a'));
        out << sig.mid(i, j - i);
        i = j;
    }
    return out;
}
