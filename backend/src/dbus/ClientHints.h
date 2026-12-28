#pragma once

#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusServiceWatcher>
#include <QHash>
#include <QMultiHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVariantMap>

// What the daemon keeps about each client connection, and drops when that connection goes (closed, crashed).
// What clients are showing, so it reads as often as today's app did and no more (a client says so with Watch(topic) and
// stops with Unwatch(topic); a crashed UI can't leave the daemon polling fast forever):
//   "window"  a window is open    -> the fan driver every 2 s, sensors in fast mode
//   "fans"    the fan page is open -> sensors are read
// And why each one's last change was refused (Daemon.LastRefusal): a solwind.Error.Failed has only the text, as some
// libraries (GLib) lose that too when an error has more arguments.
class ClientHints : public QObject
{
    Q_OBJECT
public:
    explicit ClientHints(QDBusConnection bus, QObject *parent = nullptr);

    static bool validTopic(const QString &topic);
    void watch(const QString &client, const QString &topic);
    void unwatch(const QString &client, const QString &topic);
    bool has(const QString &topic) const;
    // Answers the call being handled with solwind.Error.Failed and keeps why for its caller. The only way to send one
    void refuse(const QDBusContext &call, const QString &text, const QString &code);
    QVariantMap lastRefusal(const QString &client) const;    // { code, reason }, {} if it was never refused

signals:
    void changed();

private:
    bool known(const QString &client) const;     // something is kept about it: it is watched
    void follow(const QString &client);
    void drop(const QString &client);

    QDBusServiceWatcher m_watcher;
    QMultiHash<QString, QString> m_byClient;     // client bus name -> topic
    QHash<QString, QVariantMap> m_refused;       // client bus name -> its last refusal
};
