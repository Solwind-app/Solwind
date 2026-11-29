#include "CallClient.h"

#include "dbus/DaemonApi.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMetaType>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QHash>

#include <cstdio>
#include <optional>

using namespace Qt::StringLiterals;

namespace CallClient {
namespace {

struct Target { QString path, iface; };

bool target(const QString &name, Target *t)
{
    static const QHash<QString, Target> objects{
        { u"daemon"_s, { u"/solwind"_s, u"solwind.Daemon"_s } }, { u"fans"_s, { u"/solwind/Fans"_s, u"solwind.Fans"_s } },
        { u"sensors"_s, { u"/solwind/Sensors"_s, u"solwind.Sensors"_s } },
        { u"keyboard"_s, { u"/solwind/Keyboard"_s, u"solwind.Keyboard"_s } } };
    const auto it = objects.constFind(name);
    if (it == objects.cend()) return false;
    *t = *it;
    return true;
}

// (UTF-8, as stdout: the messages may be Turkish, and the terminal's locale may be C)
void printErr(const QString &s)
{
    const QByteArray b = s.toUtf8() + '\n';
    std::fwrite(b.constData(), 1, size_t(b.size()), stderr);
}

// One argument as the D-Bus type `type`; false if it isn't one
bool convert(const QString &type, const QString &text, QVariant *out)
{
    bool ok = true;
    if (type == u"s"_s) *out = text;
    else if (type == u"i"_s) *out = text.toInt(&ok);
    else if (type == u"u"_s) *out = text.toUInt(&ok);
    else if (type == u"x"_s) *out = text.toLongLong(&ok);
    else if (type == u"d"_s) *out = text.toDouble(&ok);
    else if (type == u"b"_s) {
        ok = text == u"true"_s || text == u"false"_s;
        *out = text == u"true"_s;
    } else ok = false;
    return ok;
}

QString text(const QVariant &v)
{
    const QVariant x = v.metaType() == QMetaType::fromType<QDBusVariant>() ? v.value<QDBusVariant>().variant() : v;
    if (x.metaType().id() == QMetaType::Bool) return x.toBool() ? u"true"_s : u"false"_s;
    return x.toString();
}

void print(const QString &s)
{
    if (s.isEmpty()) return;
    const QByteArray b = s.toUtf8();
    std::fwrite(b.constData(), 1, size_t(b.size()), stdout);
    if (!s.endsWith(u'\n')) std::fputc('\n', stdout);
}

int send(QDBusMessage m, int timeoutMs)
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) { printErr(u"no D-Bus session bus: "_s + bus.lastError().message()); return Refused; }
    const QDBusMessage r = bus.call(m, QDBus::Block, timeoutMs);
    if (r.type() == QDBusMessage::ReplyMessage) {
        if (!r.arguments().isEmpty()) print(text(r.arguments().at(0)));
        return Ok;
    }
    const QString name = r.errorName();
    // Nobody holds the name: solwindd isn't running (bin/solwind says so in the user's language)
    if (name == u"org.freedesktop.DBus.Error.ServiceUnknown"_s || name == u"org.freedesktop.DBus.Error.NameHasNoOwner"_s)
        return NotRunning;
    printErr(r.errorMessage());
    return name == u"solwind.Error.Usage"_s || name == u"org.freedesktop.DBus.Error.InvalidArgs"_s ? Usage : Refused;
}

} // namespace

int call(const QStringList &args)
{
    Target t;
    if (args.size() < 2 || !target(args[0], &t)) {
        printErr(u"usage: solwindd --call daemon|fans|sensors|keyboard <method> [<signature> <argument>...]"_s);
        return Usage;
    }
    QVariantList values;
    if (args.size() > 2) {
        const QString sig = args[2];
        const QStringList rest = args.mid(3);
        if (sig.size() != rest.size()) { printErr(u"%1 arguments for the signature \"%2\""_s.arg(rest.size()).arg(sig)); return Usage; }
        for (qsizetype i = 0; i < rest.size(); ++i) {
            QVariant v;
            if (!convert(QString(sig[i]), rest[i], &v)) { printErr(u"not a %1: %2"_s.arg(sig[i]).arg(rest[i])); return Usage; }
            values << v;
        }
    }
    QDBusMessage m = QDBusMessage::createMethodCall(QString::fromLatin1(DaemonApi::serviceName), t.path, t.iface, args[1]);
    m.setArguments(values);
    // (no auto-start: there is no D-Bus activation file, and a terminal command never starts the daemon by itself)
    m.setAutoStartService(false);
    return send(m, 30000);                                // (an NBFC action can be queued behind others)
}

namespace {
// A property's value (Properties.Get), nullopt and the exit code if it couldn't be read
std::optional<QVariant> property(const Target &t, const QString &name, int *rc)
{
    QDBusMessage m = QDBusMessage::createMethodCall(QString::fromLatin1(DaemonApi::serviceName), t.path,
                                                    u"org.freedesktop.DBus.Properties"_s, u"Get"_s);
    m << t.iface << name;
    m.setAutoStartService(false);
    const QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 5000);
    if (r.type() != QDBusMessage::ReplyMessage || r.arguments().isEmpty()) {
        const QString e = r.errorName();
        *rc = e == u"org.freedesktop.DBus.Error.ServiceUnknown"_s || e == u"org.freedesktop.DBus.Error.NameHasNoOwner"_s ? NotRunning : Refused;
        if (*rc != NotRunning) printErr(r.errorMessage());
        return std::nullopt;
    }
    const QVariant v = r.arguments().at(0);
    return v.metaType() == QMetaType::fromType<QDBusVariant>() ? v.value<QDBusVariant>().variant() : v;
}

// A setting as solwindd sends it, as plain values it takes back (the curve's points as a list of maps)
QVariantMap plain(const QVariant &v)
{
    QVariantMap m = v.metaType() == QMetaType::fromType<QDBusArgument>() ? qdbus_cast<QVariantMap>(v.value<QDBusArgument>()) : v.toMap();
    const QVariant c = m.value(u"curve"_s);
    if (c.metaType() == QMetaType::fromType<QDBusArgument>()) {
        QVariantList pts;
        for (const QVariantMap &p : qdbus_cast<QList<QVariantMap>>(c.value<QDBusArgument>())) pts << p;
        m.insert(u"curve"_s, pts);
    }
    return m;
}
}

int fan(const QStringList &args)
{
    const QString use = u"usage: solwind fan <n|all> auto | fixed <percent> | curve <°C:%> <°C:%>... [--source cpu|gpu|max] | all off"_s;
    if (args.size() < 2) { printErr(use); return Usage; }
    const Target fans{ u"/solwind/Fans"_s, u"solwind.Fans"_s };
    const bool all = args[0] == u"all"_s;
    bool okN = false;
    const int n = all ? 0 : args[0].toInt(&okN);
    if (!all && (!okN || n < 1)) { printErr(use); return Usage; }
    QStringList rest = args.mid(1);
    int rc = Ok;
    if (all && rest == QStringList{ u"off"_s }) {
        QDBusMessage m = QDBusMessage::createMethodCall(QString::fromLatin1(DaemonApi::serviceName), fans.path, fans.iface, u"SetGlobalOn"_s);
        m << false;
        m.setAutoStartService(false);
        if (const int r = send(m, 30000); r != Ok) return r;
        print(u"all off"_s);
        return Ok;
    }
    // --source <cpu|gpu|max> anywhere after the mode
    QString source;
    for (qsizetype i = 0; i < rest.size(); ++i)
        if (rest[i] == u"--source"_s) {
            if (i + 1 >= rest.size()) { printErr(use); return Usage; }
            source = rest[i + 1];
            rest.remove(i, 2);
            break;
        }
    // What it is now: only the parts given change
    QVariantMap st;
    if (all) {
        const auto g = property(fans, u"Global"_s, &rc);
        if (!g) return rc;
        st = plain(*g);
    } else {
        const auto list = property(fans, u"FanSettings"_s, &rc);
        if (!list) return rc;
        const QList<QVariantMap> fs = list->metaType() == QMetaType::fromType<QDBusArgument>()
            ? qdbus_cast<QList<QVariantMap>>(list->value<QDBusArgument>()) : QList<QVariantMap>();
        if (n > fs.size()) {
            printErr(fs.isEmpty() ? u"there are no fans"_s : u"no fan %1: there are %2 (1 to %2)"_s.arg(n).arg(fs.size()));
            return Usage;
        }
        st = plain(fs[n - 1]);
    }
    const QString mode = rest.value(0);
    QString said;
    if (mode == u"auto"_s && rest.size() == 1) {
        st.insert(u"mode"_s, 0);
        said = u"auto"_s;
    } else if (mode == u"fixed"_s && rest.size() == 2) {
        bool ok = false;
        const int p = QString(rest[1]).remove(u'%').toInt(&ok);
        if (!ok || p < 0 || p > 100) { printErr(u"fixed: a whole percent from 0 to 100"_s); return Usage; }
        st.insert(u"mode"_s, 1);
        st.insert(u"fixed"_s, p / 100.0);
        said = u"fixed %1 %"_s.arg(p);
    } else if (mode == u"curve"_s && rest.size() >= 3) {
        QVariantList pts;
        for (const QString &x : rest.mid(1)) {
            const QStringList ts = QString(x).remove(u'%').split(u':');
            bool okT = false, okS = false;
            const int t = ts.value(0).toInt(&okT), s = ts.value(1).toInt(&okS);
            if (ts.size() != 2 || !okT || !okS) { printErr(u"curve: points are <°C>:<percent>, e.g. 45:20 60:50 80:100"_s); return Usage; }
            pts << QVariantMap{ { u"t"_s, t }, { u"s"_s, s } };
        }
        st.insert(u"mode"_s, 2);
        st.insert(u"curve"_s, pts);
        said = u"curve "_s + rest.mid(1).join(u' ');
    } else if (mode == u"curve"_s && rest.size() == 1) {
        st.insert(u"mode"_s, 2);                          // (the curve it has)
        said = u"curve"_s;
    } else {
        printErr(use);
        return Usage;
    }
    if (!source.isEmpty()) {
        st.insert(u"src"_s, source);
        said += u" (source "_s + source + u')';
    }
    QDBusMessage m = QDBusMessage::createMethodCall(QString::fromLatin1(DaemonApi::serviceName), fans.path, fans.iface,
                                                    all ? u"SetGlobal"_s : u"SetFan"_s);
    if (!all) m << n - 1;
    m << st;
    m.setAutoStartService(false);
    if (const int r = send(m, 30000); r != Ok) return r;
    if (all) {
        QDBusMessage on = QDBusMessage::createMethodCall(QString::fromLatin1(DaemonApi::serviceName), fans.path, fans.iface, u"SetGlobalOn"_s);
        on << true;
        on.setAutoStartService(false);
        if (const int r = send(on, 30000); r != Ok) return r;
        print(u"all: "_s + said);
        return Ok;
    }
    print(u"%1: %2"_s.arg(n).arg(said));
    // (the Global setting, while on, is what every fan gets: this one waits under it)
    if (const auto g = property(fans, u"GlobalOn"_s, &rc); g && g->toBool()) printErr(u"global"_s);
    return Ok;
}

int get(const QStringList &args)
{
    Target t;
    if (args.size() != 2 || !target(args[0], &t)) {
        printErr(u"usage: solwindd --get daemon|fans|sensors|keyboard <property>"_s);
        return Usage;
    }
    QDBusMessage m = QDBusMessage::createMethodCall(QString::fromLatin1(DaemonApi::serviceName), t.path,
                                                    u"org.freedesktop.DBus.Properties"_s, u"Get"_s);
    m << t.iface << args[1];
    m.setAutoStartService(false);
    return send(m, 5000);                                 // (a property is answered at once)
}

} // namespace CallClient
