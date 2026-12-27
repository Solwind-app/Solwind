#include "CallClient.h"

#include "client/Api.h"
#include "client/DBusValue.h"
#include "core/I18n.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QVariantMap>

#include <cstdio>
#include <optional>

using namespace Qt::StringLiterals;

namespace CallClient {
namespace {

// (UTF-8, as stdout: the messages may be Turkish, and the terminal's locale may be C)
void printErr(const QString &s)
{
    std::fflush(stdout);                                  // (in the order they were said, also into a pipe)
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
    const QVariant x = dbusvalue::plain(v);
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

// A call to solwindd. (No auto-start: there is no D-Bus activation file, and a terminal command never starts the daemon
// by itself)
QDBusMessage method(const solwindapi::Object &o, const QString &iface, const QString &name, const QVariantList &args)
{
    QDBusMessage m = QDBusMessage::createMethodCall(solwindapi::service, o.path, iface, name);
    m.setArguments(args);
    m.setAutoStartService(false);
    return m;
}

// The exit code of an answer; a refusal's message goes to stderr. Nobody holds the name: solwindd isn't running
// (bin/solwind says so in the user's language)
int outcome(const QDBusMessage &r)
{
    if (r.type() == QDBusMessage::ReplyMessage) return Ok;
    const QString name = r.errorName();
    if (name == u"org.freedesktop.DBus.Error.ServiceUnknown"_s || name == u"org.freedesktop.DBus.Error.NameHasNoOwner"_s)
        return NotRunning;
    printErr(r.errorMessage());
    return name == u"solwind.Error.Usage"_s || name == u"org.freedesktop.DBus.Error.InvalidArgs"_s ? Usage : Refused;
}

int send(QDBusMessage m, int timeoutMs)
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) { printErr(u"no D-Bus session bus: "_s + bus.lastError().message()); return Refused; }
    const QDBusMessage r = bus.call(m, QDBus::Block, timeoutMs);
    const int rc = outcome(r);
    if (rc == Ok && !r.arguments().isEmpty()) print(text(r.arguments().at(0)));
    return rc;
}

} // namespace

int call(const QStringList &args)
{
    const auto *o = args.size() < 2 ? nullptr : solwindapi::object(args[0]);
    if (!o) {
        printErr(u"usage: solwindd --call daemon|fans|sensors|keyboard <method> [<signature> <argument>...]"_s);
        return Usage;
    }
    QVariantList values;
    if (args.size() > 2) {
        const QString sig = args[2];
        const QStringList rest = args.mid(3);
        const bool list = sig == u"as"_s;
        if (list) values << QVariant(rest);
        else if (sig.size() != rest.size()) { printErr(u"%1 arguments for the signature \"%2\""_s.arg(rest.size()).arg(sig)); return Usage; }
        for (qsizetype i = 0; !list && i < rest.size(); ++i) {
            QVariant v;
            if (!convert(QString(sig[i]), rest[i], &v)) { printErr(u"not a %1: %2"_s.arg(sig[i]).arg(rest[i])); return Usage; }
            values << v;
        }
    }
    return send(method(*o, o->iface, args[1], values), 30000);   // (an NBFC action can be queued behind others)
}

namespace {
const QString propsIface = u"org.freedesktop.DBus.Properties"_s;

// A text in the user's language (SOLWIND_LANG, which bin/solwind works out; else the system's)
QString t(const QString &s)
{
    static const I18n i18n;
    const QString lang = qEnvironmentVariable("SOLWIND_LANG");
    return i18n.tIn(lang.isEmpty() ? i18n.lang() : lang, s);
}

// A property's value, nullopt and the exit code if it couldn't be read
std::optional<QVariant> property(const solwindapi::Object &o, const QString &name, int *rc)
{
    const QDBusMessage r = QDBusConnection::sessionBus().call(method(o, propsIface, u"Get"_s, { o.iface, name }), QDBus::Block, 5000);
    *rc = outcome(r);
    return *rc == Ok ? std::optional(dbusvalue::plain(r.arguments().value(0))) : std::nullopt;
}

struct FanChange {
    QVariantMap fields;        // for ChangeFan / ChangeAllFans
    QString said;              // "fixed 40%", in the user's language
};

// auto | fixed <percent> | curve [<°C:%>...], and --source <cpu|gpu|max> anywhere after it. nullopt: why ("" = the usage)
std::optional<FanChange> fanChange(QStringList words, QString *why)
{
    FanChange c;
    if (const qsizetype i = words.indexOf(u"--source"_s); i >= 0) {
        if (i + 1 >= words.size()) return std::nullopt;
        c.fields.insert(u"src"_s, words[i + 1]);
        words.remove(i, 2);
    }
    const QString mode = words.value(0);
    if (mode == u"auto"_s && words.size() == 1) {
        c.fields.insert(u"mode"_s, 0);
        c.said = t(u"automatic"_s);
    } else if (mode == u"fixed"_s && words.size() == 2) {
        bool ok = false;
        const int p = QString(words[1]).remove(u'%').toInt(&ok);
        if (!ok || p < 0 || p > 100) { *why = t(u"fixed: a whole percent from 0 to 100"_s); return std::nullopt; }
        c.fields.insert(u"mode"_s, 1);
        c.fields.insert(u"fixed"_s, p / 100.0);
        c.said = t(u"fixed %1%"_s).arg(p);
    } else if (mode == u"curve"_s && words.size() != 2) {      // (alone: the curve it has)
        QVariantList pts;
        for (const QString &x : words.mid(1)) {
            const QStringList ts = QString(x).remove(u'%').split(u':');
            bool okT = false, okS = false;
            const int t = ts.value(0).toInt(&okT), s = ts.value(1).toInt(&okS);
            if (ts.size() != 2 || !okT || !okS) { *why = CallClient::t(u"curve: points are <°C>:<percent>, e.g. 45:20 60:50 80:100"_s); return std::nullopt; }
            pts << QVariantMap{ { u"t"_s, t }, { u"s"_s, s } };
        }
        c.fields.insert(u"mode"_s, 2);
        if (!pts.isEmpty()) c.fields.insert(u"curve"_s, pts);
        c.said = QStringList(QStringList{ t(u"curve"_s) } + words.mid(1)).join(u' ');
    } else {
        return std::nullopt;
    }
    if (c.fields.contains(u"src"_s)) c.said += u" ("_s + t(u"source %1"_s).arg(c.fields.value(u"src"_s).toString()) + u')';
    return c;
}
} // namespace

int fan(const QStringList &args)
{
    const auto usage = [] {
        printErr(u"usage: solwind fan <n|all> auto | fixed <percent> | curve <°C:%> <°C:%>... [--source cpu|gpu|max] | all off"_s);
        return Usage;
    };
    const auto &fans = *solwindapi::object(u"fans"_s);
    if (args == QStringList{ u"all"_s, u"off"_s }) {
        if (const int rc = send(method(fans, fans.iface, u"SetGlobalOn"_s, { false }), 30000); rc != Ok) return rc;
        print(t(u"Global setting off: every fan follows its own setting"_s));
        return Ok;
    }
    const bool all = args.value(0) == u"all"_s;
    const int n = args.value(0).toInt();
    if (!all && n < 1) return usage();
    QString why;
    const auto change = fanChange(args.mid(1), &why);
    if (!change) {
        if (why.isEmpty()) return usage();
        printErr(why);
        return Usage;
    }
    int rc = Ok;
    if (all) {
        rc = send(method(fans, fans.iface, u"ChangeAllFans"_s, { change->fields }), 30000);
        if (rc == Ok) print(t(u"Global setting (every fan): %1"_s).arg(change->said));
        return rc;
    }
    const auto list = property(fans, u"Fans"_s, &rc);
    const auto global = list ? property(fans, u"GlobalOn"_s, &rc) : std::nullopt;
    if (!global) return rc;
    const QVariantList known = list->toList();
    if (n > known.size()) {
        printErr(known.isEmpty() ? t(u"there are no fans"_s) : t(u"no fan %1: there are %2 (1 to %2)"_s).arg(QString::number(n), QString::number(known.size())));
        return Usage;
    }
    rc = send(method(fans, fans.iface, u"ChangeFan"_s, { known[n - 1].toMap().value(u"id"_s), change->fields }), 30000);
    if (rc != Ok) return rc;
    print(t(u"Fan %1: %2"_s).arg(QString::number(n), change->said));
    if (global->toBool())
        printErr(u"  ("_s + t(u"it left the Global setting, or the profile, all fans ran by; the others keep that as their own setting"_s) + u')');
    return Ok;
}

int get(const QStringList &args)
{
    const auto *o = args.size() != 2 ? nullptr : solwindapi::object(args[0]);
    if (!o) {
        printErr(u"usage: solwindd --get daemon|fans|sensors|keyboard <property>"_s);
        return Usage;
    }
    return send(method(*o, propsIface, u"Get"_s, { o->iface, args[1] }), 5000);   // (a property is answered at once)
}

} // namespace CallClient
