#pragma once

// solwindd's D-Bus interfaces as data, for clients: read from docs/dbus/*.xml (built in; a test keeps them equal to
// solwindd), so nobody writes a signature or a list of properties a second time.

#include <QHash>
#include <QList>
#include <QString>
#include <QVariantMap>

namespace solwindapi {
extern const QString service;                  // the D-Bus name

struct Arg { QString name, type; };
struct Object {
    QString name;                              // what clients call it: daemon, fans, sensors, keyboard
    QString path, iface;
    QHash<QString, QString> properties;        // name -> D-Bus type
    QHash<QString, QList<Arg>> methods;        // name -> its arguments
    // Every property while solwindd hasn't said anything: false, 0, "", NaN for a number that may be unknown, an empty
    // list or map
    QVariantMap empty() const;
};
const QList<Object> &objects();
const Object *object(const QString &name);     // nullptr: none is called that
}
