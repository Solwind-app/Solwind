#include "ClientHints.h"

#include "DBusUtil.h"

#include <QDBusConnectionInterface>
#include <QDBusMessage>

using namespace Qt::StringLiterals;

ClientHints::ClientHints(QDBusConnection bus, QObject *parent)
    : QObject(parent), m_watcher(QString(), bus, QDBusServiceWatcher::WatchForUnregistration)
{
    connect(&m_watcher, &QDBusServiceWatcher::serviceUnregistered, this, &ClientHints::drop);
}

bool ClientHints::validTopic(const QString &topic) { return topic == u"window"_s || topic == u"fans"_s; }

void ClientHints::watch(const QString &client, const QString &topic)
{
    if (!validTopic(topic) || m_byClient.contains(client, topic)) return;
    const bool before = has(topic);
    const bool fresh = !known(client);
    m_byClient.insert(client, topic);
    if (!before) emit changed();
    if (fresh) follow(client);
}

void ClientHints::unwatch(const QString &client, const QString &topic)
{
    if (!m_byClient.contains(client, topic)) return;
    const bool before = has(topic);
    m_byClient.remove(client, topic);
    if (!known(client)) m_watcher.removeWatchedService(client);
    if (before != has(topic)) emit changed();
}

void ClientHints::refuse(const QDBusContext &call, const QString &text, const QString &code)
{
    if (!call.calledFromDBus()) return;
    const QString client = call.message().service();
    const bool fresh = !known(client);
    m_refused.insert(client, { { u"code"_s, code }, { u"reason"_s, text } });
    if (fresh) follow(client);
    call.sendErrorReply(QString(DBusUtil::errFailed), text);
}

QVariantMap ClientHints::lastRefusal(const QString &client) const { return m_refused.value(client); }

bool ClientHints::known(const QString &client) const { return m_byClient.contains(client) || m_refused.contains(client); }

// After the first thing kept about it: watched until it goes
void ClientHints::follow(const QString &client)
{
    m_watcher.addWatchedService(client);
    // Gone between its call and the watch: it would never be dropped
    if (m_watcher.connection().interface() && !m_watcher.connection().interface()->isServiceRegistered(client))
        drop(client);
}

void ClientHints::drop(const QString &client)
{
    if (!known(client)) return;
    const bool window = has(u"window"_s), fans = has(u"fans"_s);
    m_byClient.remove(client);
    m_refused.remove(client);
    m_watcher.removeWatchedService(client);
    if (window != has(u"window"_s) || fans != has(u"fans"_s)) emit changed();
}

bool ClientHints::has(const QString &topic) const
{
    for (auto it = m_byClient.begin(); it != m_byClient.end(); ++it) if (it.value() == topic) return true;
    return false;
}
