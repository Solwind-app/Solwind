#pragma once

// Reading a plugin's JSON strictly (Qt Core only): every field checked, an unknown one is an error. Shared by
// solwindd's JSON plugins and solwind-helper.

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <cmath>
#include <limits>
#include <optional>

namespace jsonread {
using namespace Qt::StringLiterals;
struct Reader {
    QString *error;
    bool ok = true;
    bool fail(const QString &what) { if (ok) *error = what; ok = false; return false; }
    // Only the keys it knows: a misspelt one is an error, not a setting that silently does nothing
    bool only(const QJsonObject &o, const QStringList &keys, const QString &where)
    {
        for (auto it = o.begin(); it != o.end(); ++it)
            if (!keys.contains(it.key())) return fail(u"%1: unknown field \"%2\""_s.arg(where, it.key()));
        return ok;
    }
    QString str(const QJsonObject &o, const QString &key, const QString &where, bool required, const QString &fallback = {})
    {
        const QJsonValue v = o.value(key);
        if (v.isUndefined()) { if (required) fail(u"%1: \"%2\" is missing"_s.arg(where, key)); return fallback; }
        if (!v.isString()) { fail(u"%1: \"%2\" must be text"_s.arg(where, key)); return fallback; }
        return v.toString();
    }
    int integer(const QJsonObject &o, const QString &key, const QString &where, int lo, int hi, std::optional<int> fallback)
    {
        const QJsonValue v = o.value(key);
        if (v.isUndefined()) {
            if (!fallback) fail(u"%1: \"%2\" is missing"_s.arg(where, key));
            return fallback.value_or(lo);
        }
        const double d = v.toDouble(std::numeric_limits<double>::quiet_NaN());
        if (!v.isDouble() || d != std::floor(d) || d < lo || d > hi) {
            fail(u"%1: \"%2\" must be a whole number from %3 to %4"_s.arg(where, key).arg(lo).arg(hi));
            return lo;
        }
        return int(d);
    }
    bool boolean(const QJsonObject &o, const QString &key, const QString &where, bool fallback)
    {
        const QJsonValue v = o.value(key);
        if (v.isUndefined()) return fallback;
        if (!v.isBool()) { fail(u"%1: \"%2\" must be true or false"_s.arg(where, key)); return fallback; }
        return v.toBool();
    }
    QStringList strings(const QJsonObject &o, const QString &key, const QString &where)
    {
        const QJsonValue v = o.value(key);
        QStringList out;
        if (v.isUndefined()) return out;
        if (!v.isArray()) { fail(u"%1: \"%2\" must be a list"_s.arg(where, key)); return out; }
        for (const QJsonValue &x : v.toArray()) {
            if (!x.isString()) { fail(u"%1: \"%2\" must be a list of texts"_s.arg(where, key)); return {}; }
            out << x.toString();
        }
        return out;
    }
    QJsonObject object(const QJsonObject &o, const QString &key, const QString &where, bool required)
    {
        const QJsonValue v = o.value(key);
        if (v.isUndefined()) { if (required) fail(u"%1: \"%2\" is missing"_s.arg(where, key)); return {}; }
        if (!v.isObject()) { fail(u"%1: \"%2\" must be an object"_s.arg(where, key)); return {}; }
        return v.toObject();
    }
    // A file in the driver's folder: a plain name (and "{n}" where a fan number goes, if allowed)
    QString file(const QString &name, const QString &where, bool fanNumber = false)
    {
        static const QRegularExpression plain(u"^[A-Za-z0-9_]{1,64}$"_s);
        QString bare = name;
        if (fanNumber) bare.replace(u"{n}"_s, u"1"_s);
        if (!plain.match(bare).hasMatch()) fail(u"%1: \"%2\" is not a plain file name"_s.arg(where, name));
        return name;
    }
};
}
