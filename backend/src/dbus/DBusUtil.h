#pragma once

#include <QDBusConnection>
#include <QList>
#include <QObject>
#include <QString>
#include <QVariantMap>

using VariantMapList = QList<QVariantMap>;   // D-Bus aa{sv}
using DoubleList = QList<double>;            // D-Bus ad

namespace DBusUtil {

// The names of the errors every object answers with (docs/DBUS.md): a wrong argument; refused now
inline constexpr char16_t errUsage[] = u"solwind.Error.Usage";
inline constexpr char16_t errFailed[] = u"solwind.Error.Failed";

// Why a Failed was sent, as a code a program can act on (Daemon.LastRefusal, docs/DBUS.md "Errors"). It is a
// WriteBlocked code (core/WriteBlocked.h, which has its own) wherever that says why; these are the refusals it has no
// state for. ("busy" is also the keyboard's WriteBlocked code: the same thing, something is still being done)
inline constexpr char16_t codeUnsupported[] = u"unsupported";   // never here: this light, fan driver or installation
inline constexpr char16_t codeNoColors[] = u"no-colors";        // the colour source hasn't the colours it needs
inline constexpr char16_t codeBusy[] = u"busy";                 // again in a moment

// Registers the D-Bus types above (before any object is registered)
void registerTypes();

// Equal for change signals: NaN equals NaN, lists and maps compared item by item
bool same(const QVariant &a, const QVariant &b);

// All readable properties of an exported object, by name
QVariantMap properties(const QObject *o);

} // namespace DBusUtil

// Sends org.freedesktop.DBus.Properties.PropertiesChanged for the properties of one object that changed since the
// last call (QtDBus doesn't send it by itself), so clients follow the state without polling.
class PropertyPublisher
{
public:
    PropertyPublisher(QDBusConnection bus, QString path, QString iface, const QObject *api);
    void publish();

private:
    QDBusConnection m_bus;
    QString m_path, m_iface;
    const QObject *m_api;
    QVariantMap m_last;
};
