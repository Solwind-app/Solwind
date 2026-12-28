#pragma once

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QVariantMap>

// Daemon.LastRefusal as this connection is told it: { code, reason }, {} if it was never refused
inline QVariantMap lastRefusal(const QDBusConnection &bus = QDBusConnection::sessionBus())
{
    const QDBusMessage r = bus.call(QDBusMessage::createMethodCall(QStringLiteral("solwind.Daemon"), QStringLiteral("/solwind"),
                                                                   QStringLiteral("solwind.Daemon"), QStringLiteral("LastRefusal")));
    if (r.type() != QDBusMessage::ReplyMessage) return { { QStringLiteral("code"), r.errorName() } };
    return qdbus_cast<QVariantMap>(r.arguments().value(0).value<QDBusArgument>());
}

// Why r, the last refusal this connection got, was sent. The error itself carries only its text (docs/DBUS.md, "Errors")
inline QString codeOf(const QDBusMessage &r, const QDBusConnection &bus = QDBusConnection::sessionBus())
{
    if (r.arguments().size() != 1) return QStringLiteral("(the error has more than its text)");
    const QVariantMap why = lastRefusal(bus);
    if (why.value(QStringLiteral("reason")).toString() != r.errorMessage()) return QStringLiteral("(not about this call)");
    return why.value(QStringLiteral("code")).toString();
}
