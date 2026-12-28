#include "SolwindClient.h"

#include "DBusValue.h"
#include "core/History.h"

#include <QDBusPendingCallWatcher>
#include <QLocale>

#include <cstdio>
#include <memory>
#include <utility>

using namespace Qt::StringLiterals;

namespace {
const QString propsIface = u"org.freedesktop.DBus.Properties"_s;
const QString errUsage = u"solwind.Error.Usage"_s;
const QString errFailed = u"solwind.Error.Failed"_s;

bool nobodyThere(const QString &errorName)
{
    return errorName == u"org.freedesktop.DBus.Error.ServiceUnknown"_s || errorName == u"org.freedesktop.DBus.Error.NameHasNoOwner"_s;
}
} // namespace

// (solwindd isn't there to say it in its language: the system's)
QString SolwindClient::notRunningText()
{
    return QLocale().language() == QLocale::Turkish ? u"Solwind çalışmıyor (başlatmak için: solwind start)"_s
                                                    : u"Solwind isn't running (to start it: solwind start)"_s;
}

namespace {
QString oldText()
{
    return QLocale().language() == QLocale::Turkish ? u"Solwind güncellendi ama eskisi hâlâ çalışıyor (yenisi için: solwind restart)"_s
                                                    : u"Solwind was updated, but the old one still runs (to start the new one: solwind restart)"_s;
}
QVariantMap blocked(const QString &code, const QString &reason, const QString &command)
{
    return { { u"code"_s, code }, { u"reason"_s, reason }, { u"command"_s, command }, { u"action"_s, QString() } };
}
} // namespace

SolwindClient::SolwindClient(QObject *parent)
    : QObject(parent), m_bus(QDBusConnection::sessionBus()),
      m_watcher(solwindapi::service, m_bus, QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration)
{
    m_retry.setSingleShot(true);
    m_retry.setInterval(1000);
    connect(&m_retry, &QTimer::timeout, this, &SolwindClient::readAll);
    connect(&m_watcher, &QDBusServiceWatcher::serviceRegistered, this, &SolwindClient::readAll);
    connect(&m_watcher, &QDBusServiceWatcher::serviceUnregistered, this, &SolwindClient::lost);
    setEmpty();
}

void SolwindClient::start()
{
    for (const auto &o : solwindapi::objects())
        m_bus.connect(solwindapi::service, o.path, propsIface, u"PropertiesChanged"_s, this,
                      SLOT(onPropertiesChanged(QString, QVariantMap, QStringList)));
    m_bus.connect(solwindapi::service, u"/solwind/Fans"_s, u"solwind.Fans"_s, u"Sampled"_s, this, SLOT(onSampled(QVariantMap)));
    readAll();
}

void SolwindClient::stop()
{
    m_stopped = true;
    m_retry.stop();
    ++m_run;
    qDeleteAll(findChildren<QDBusPendingCallWatcher *>(Qt::FindDirectChildrenOnly));
}

// ---------- solwindd's state ----------

void SolwindClient::setEmpty()
{
    for (const auto &o : solwindapi::objects()) {
        QVariantMap e = o.empty();
        if (e.contains(u"WriteBlocked"_s))
            e.insert(u"WriteBlocked"_s, blocked(u"not-running"_s, notRunningText(), u"solwind start"_s));
        if (e.contains(u"BoostBlocked"_s)) e.insert(u"BoostBlocked"_s, notRunningText());
        m_state.insert(o.name, e);
    }
}

void SolwindClient::readAll()
{
    if (m_stopped) return;
    m_retry.stop();
    ++m_run;
    auto left = std::make_shared<qsizetype>(solwindapi::objects().size());
    for (const auto &o : solwindapi::objects()) {
        QDBusMessage m = QDBusMessage::createMethodCall(solwindapi::service, o.path, propsIface, u"GetAll"_s);
        m << o.iface;
        ask(m, [this, &o, left](const Answer &a) {
            if (!a.ok) {
                if (nobodyThere(a.errorName)) return lost();
                std::fprintf(stderr, "[solwind] could not read solwindd's state (%s); trying again in a second\n", qPrintable(a.error));
                ++m_run;                                  // (this one's other answers don't count: read again as a whole)
                m_retry.start();
                return;
            }
            QVariantMap v = a.values.value(0).toMap();
            // (a solwindd from before an update, still running, doesn't say this for every object)
            if (m_state.value(o.name).contains(u"WriteBlocked"_s) && !v.contains(u"WriteBlocked"_s))
                v.insert(u"WriteBlocked"_s, blocked(u"old-solwindd"_s, oldText(), u"solwind restart"_s));
            take(o, v);
            if (--*left > 0) return;
            const QSet<QString> topics = m_topics;        // (a copy: send() edits them)
            for (const QString &t : topics) send(u"daemon"_s, u"Watch"_s, { t });
            loadHistory();
            for (const auto &x : solwindapi::objects()) emit changed(x.name, m_state.value(x.name));   // (see take())
            setLink(Link::Connected);
        });
    }
}

void SolwindClient::lost()
{
    if (m_stopped) return;
    m_retry.stop();
    ++m_run;
    const bool had = connected();
    setEmpty();
    setLink(Link::NotRunning);
    if (!had) return;
    for (const auto &o : solwindapi::objects()) emit changed(o.name, m_state.value(o.name));
    m_history.clear();
    emit historyChanged();
}

void SolwindClient::setLink(Link l)
{
    if (l == m_link) return;
    m_link = l;
    emit linkChanged();
}

void SolwindClient::take(const solwindapi::Object &o, const QVariantMap &values)
{
    m_state[o.name].insert(values);
    if (connected()) emit changed(o.name, values);        // (else the whole state is said at once, when it is here)
}

void SolwindClient::onPropertiesChanged(const QString &iface, const QVariantMap &values, const QStringList &)
{
    if (m_stopped) return;
    for (const auto &o : solwindapi::objects()) if (o.iface == iface) take(o, dbusvalue::plain(values).toMap());
}

// ---------- the graph ----------

void SolwindClient::loadHistory()
{
    QDBusMessage m = QDBusMessage::createMethodCall(solwindapi::service, u"/solwind/Fans"_s, u"solwind.Fans"_s, u"History"_s);
    ask(m, [this](const Answer &a) {
        if (!a.ok) return;
        m_history = a.values.value(0).toList();           // (samples that came before this answer are in it)
        emit historyChanged();
    });
}

void SolwindClient::onSampled(const QVariantMap &raw)
{
    if (m_stopped || !connected()) return;                // (what came before is in History's answer)
    const QVariantMap s = dbusvalue::plain(raw).toMap();
    const qint64 t = s.value(u"t"_s).toLongLong();
    m_history.removeIf([t](const QVariant &x) { return t - x.toMap().value(u"t"_s).toLongLong() > SampleHistory::spanMs; });
    m_history.append(s);
    emit sampled(s);
    emit historyChanged();
}

void SolwindClient::watch(const QString &topic, bool on)
{
    if (on == m_topics.contains(topic)) return;
    if (connected()) return send(u"daemon"_s, on ? u"Watch"_s : u"Unwatch"_s, { topic });
    if (on) m_topics.insert(topic);
    else m_topics.remove(topic);
}

// ---------- calls ----------

SolwindClient::Answer SolwindClient::answer(const QDBusMessage &r)
{
    Answer a;
    a.ok = r.type() == QDBusMessage::ReplyMessage;
    if (a.ok) for (const QVariant &v : r.arguments()) a.values << dbusvalue::plain(v);
    else {
        a.errorName = r.errorName();
        a.error = nobodyThere(a.errorName) ? notRunningText() : r.errorMessage();
    }
    return a;
}

QDBusMessage SolwindClient::refusalQuery()
{
    QDBusMessage m = QDBusMessage::createMethodCall(solwindapi::service, u"/solwind"_s, u"solwind.Daemon"_s, u"LastRefusal"_s);
    m.setAutoStartService(false);
    return m;
}

// (a solwindd before API 5 doesn't know the method: no code)
SolwindClient::Answer SolwindClient::withCode(Answer a, const QDBusMessage &refusal)
{
    if (refusal.type() != QDBusMessage::ReplyMessage) return a;
    const QVariantMap why = dbusvalue::plain(refusal.arguments().value(0)).toMap();
    if (why.value(u"reason"_s).toString() == a.error) a.code = why.value(u"code"_s).toString();
    return a;
}

QDBusMessage SolwindClient::message(const QString &object, const QString &method, const QStringList &types, const QVariantList &args,
                                    Answer *why) const
{
    const auto *o = solwindapi::object(object);
    if (!o) { *why = { false, {}, u"no such object: "_s + object, errUsage }; return {}; }
    if (types.size() != args.size()) {
        *why = { false, {}, u"%1: %2 arguments given, it takes %3 (%4)"_s.arg(method).arg(args.size()).arg(types.size()).arg(types.join(u", "_s)), errUsage };
        return {};
    }
    QVariantList out;
    for (qsizetype i = 0; i < args.size(); ++i) {
        if (const QString m = dbusvalue::missing(args[i], u"argument %1"_s.arg(i + 1)); !m.isEmpty()) {
            *why = { false, {}, u"%1: %2 has no value (null or undefined)"_s.arg(method, m), errUsage };
            return {};
        }
        bool ok = false;
        out << dbusvalue::typed(args[i], types[i], &ok);
        if (!ok) { *why = { false, {}, u"%1: argument %2 isn't a %3"_s.arg(method).arg(i + 1).arg(types[i]), errUsage }; return {}; }
    }
    QDBusMessage m = QDBusMessage::createMethodCall(solwindapi::service, o->path, o->iface, method);
    m.setArguments(out);
    return m;
}

void SolwindClient::ask(const QDBusMessage &msg, Back back)
{
    QDBusMessage m = msg;
    m.setAutoStartService(false);
    auto *w = new QDBusPendingCallWatcher(m_bus.asyncCall(m, 10000), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, w, run = m_run, back = std::move(back)] {
        w->deleteLater();
        if (run == m_run) back(answer(w->reply()));
    });
}

void SolwindClient::post(const QDBusMessage &msg, const Answer &why, Back back)
{
    if (m_stopped) return;
    if (!why.error.isEmpty()) { if (back) back(why); return; }
    QDBusMessage m = msg;
    m.setAutoStartService(false);
    auto *w = new QDBusPendingCallWatcher(m_bus.asyncCall(m, 30000), this);   // (Recommend can take a while)
    // Why it was refused is asked right behind it, before it is known whether it will be: solwindd answers in order, so
    // that is about this call, and the answers still come in the order of the calls
    auto *asked = back ? new QDBusPendingCallWatcher(m_bus.asyncCall(refusalQuery(), 30000), this) : nullptr;
    connect(w, &QDBusPendingCallWatcher::finished, this, [w, asked, back = std::move(back)] {
        w->deleteLater();
        if (!back) return;
        const Answer a = answer(w->reply());
        const auto finish = [asked, back, a] {
            asked->deleteLater();
            back(a.errorName == errFailed ? withCode(a, asked->reply()) : a);
        };
        if (a.errorName != errFailed || asked->isFinished()) finish();
        else connect(asked, &QDBusPendingCallWatcher::finished, asked, finish);
    });
}

void SolwindClient::send(const QString &object, const QString &method, const QVariantList &args, Back back)
{
    Answer why;
    QStringList types;
    const auto *o = solwindapi::object(object);
    if (o && !o->methods.contains(method)) why = { false, {}, u"no such method: "_s + object + u'.' + method, errUsage };
    else if (o) for (const auto &a : o->methods.value(method)) types << a.type;
    const QDBusMessage m = why.error.isEmpty() ? message(object, method, types, args, &why) : QDBusMessage();
    // (a topic asked for as a plain call is kept too, also for when solwindd runs; not one it doesn't know)
    if (object == u"daemon"_s && why.error.isEmpty() && (method == u"Watch"_s || method == u"Unwatch"_s)) {
        const QString topic = args.value(0).toString();
        if (method == u"Unwatch"_s) m_topics.remove(topic);
        else {
            m_topics.insert(topic);
            back = [this, topic, back = std::move(back)](const Answer &a) {
                if (a.errorName == u"org.freedesktop.DBus.Error.InvalidArgs"_s) m_topics.remove(topic);
                if (back) back(a);
            };
        }
    }
    post(m, why, std::move(back));
}

void SolwindClient::send(const QString &object, const QString &method, const QString &signature, const QVariantList &args, Back back)
{
    Answer why;
    const QDBusMessage m = message(object, method, dbusvalue::split(signature), args, &why);
    post(m, why, std::move(back));
}

SolwindClient::Answer SolwindClient::call(const QString &object, const QString &method, const QString &signature, const QVariantList &args)
{
    Answer why;
    QDBusMessage m = message(object, method, dbusvalue::split(signature), args, &why);
    if (!why.error.isEmpty()) return why;
    m.setAutoStartService(false);
    const Answer a = answer(m_bus.call(m, QDBus::Block, 3000));
    return a.errorName == errFailed ? withCode(a, m_bus.call(refusalQuery(), QDBus::Block, 3000)) : a;
}
