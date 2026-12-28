#include "SolwindBus.h"

#include <QJSEngine>

using namespace Qt::StringLiterals;

namespace {
void put(QQmlPropertyMap *m, const QVariantMap &values)
{
    QVariantHash h;
    for (auto it = values.begin(); it != values.end(); ++it) h.insert(it.key(), it.value());
    m->insert(h);                                         // (all of them set before the first binding hears of one)
}

QVariantList plainArgs(const QVariantList &args)
{
    QVariantList out;
    for (const QVariant &a : args) out << (a.metaType() == QMetaType::fromType<QJSValue>() ? a.value<QJSValue>().toVariant() : a);
    return out;
}
} // namespace

SolwindBus::SolwindBus(QObject *parent) : QObject(parent)
{
    for (const auto &o : solwindapi::objects()) put(map(o.name), m_client.state(o.name));
    connect(&m_client, &SolwindClient::changed, this, [this](const QString &o, const QVariantMap &v) { put(map(o), v); });
    connect(&m_client, &SolwindClient::sampled, this, &SolwindBus::sampled);
    connect(&m_client, &SolwindClient::historyChanged, this, &SolwindBus::historyChanged);
    connect(&m_client, &SolwindClient::linkChanged, this, [this, was = false]() mutable {
        if (connected() == was) return;                   // (looking -> not running: not connected either way)
        was = connected();
        emit connectedChanged();
    });
    m_client.start();
}

SolwindBus *SolwindBus::create(QQmlEngine *qml, QJSEngine *)
{
    auto *b = new SolwindBus(nullptr);
    b->m_engine = qml;
    if (qml) {
        connect(qml, &QQmlEngine::quit, b, &SolwindBus::close);
        connect(qml, &QQmlEngine::exit, b, &SolwindBus::close);
    }
    return b;
}

DBusMirror *SolwindBus::map(const QString &object)
{
    return object == u"fans"_s ? &m_fans : object == u"sensors"_s ? &m_sensors : object == u"keyboard"_s ? &m_keyboard : &m_daemon;
}

void SolwindBus::close() { m_client.stop(); }

void SolwindBus::watch(const QString &topic, bool on) { m_client.watch(topic, on); }

QVariantMap SolwindBus::toMap(const SolwindClient::Answer &a)
{
    if (a.ok) return { { u"ok"_s, true }, { u"value"_s, a.values.value(0) }, { u"values"_s, a.values } };
    return { { u"ok"_s, false }, { u"error"_s, a.error }, { u"errorName"_s, a.errorName }, { u"code"_s, a.code } };
}

SolwindClient::Back SolwindBus::toBack(const QString &method, const QJSValue &back)
{
    return [this, method, back](const SolwindClient::Answer &a) {
        if (!back.isCallable()) {
            if (!a.ok) emit refused(method, a.error, a.code);
            return;
        }
        if (!m_engine) return;
        const QJSValue x = QJSValue(back).call({ m_engine->toScriptValue(toMap(a)) });
        if (x.isError()) qWarning("[solwind] %s: the callback: %s", qPrintable(method), qPrintable(x.toString()));
    };
}

void SolwindBus::send(const QString &object, const QString &method, const QVariantList &args, const QJSValue &back)
{
    m_client.send(object, method, plainArgs(args), toBack(method, back));
}

QVariantMap SolwindBus::call(const QString &object, const QString &method, const QString &signature, const QVariantList &args)
{
    return toMap(m_client.call(object, method, signature, plainArgs(args)));
}

void SolwindBus::callLater(const QString &object, const QString &method, const QString &signature, const QVariantList &args,
                           const QJSValue &back)
{
    m_client.send(object, method, signature, plainArgs(args), toBack(method, back));
}
