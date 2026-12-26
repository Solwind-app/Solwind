#pragma once

// D-Bus values and the plain ones programs work with: a{sv} <-> a map, arrays <-> lists, variants unwrapped. For
// clients (SolwindClient, the QML module, solwind watch): JavaScript and JSON values in and out.

#include <QString>
#include <QStringList>
#include <QVariant>

namespace dbusvalue {
// What came over D-Bus as plain values: maps, lists, strings, numbers, booleans
QVariant plain(const QVariant &v);
// A plain value as the D-Bus type `type` (one complete type: i u x d b s as ad a{sv} v); ok false if it can't be one
QVariant typed(const QVariant &v, const QString &type, bool *ok);
// "ia{sv}" -> "i", "a{sv}"
QStringList split(const QString &signature);
}
