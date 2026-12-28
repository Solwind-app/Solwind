#pragma once

// solwindd as a client sees it, for every program of ours that shows it (the QML module, solwind watch): the state of
// its four objects as plain values, kept up to date; its methods, called without D-Bus types; solwindd coming and
// going. Nothing here waits for solwindd (a UI must not freeze with it), except call(), which says so.
//  - state(): every property is there from the start. Before solwindd answered, and after it went, they are empty ones
//    (solwindapi::Object::empty), never what they were, and WriteBlocked says "not-running" with the command that helps.
//  - connected() turns true once all four objects were read.
//  - the topics watched and the graph's history are taken up again when solwindd comes back.

#include "Api.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QVariantMap>

#include <functional>

class SolwindClient : public QObject
{
    Q_OBJECT
public:
    struct Answer {
        bool ok = false;
        QVariantList values;              // what the method returned
        QString error, errorName;         // why not (in the user's language), and its D-Bus name
        QString code = {};                // of a solwind.Error.Failed (Daemon.LastRefusal, docs/DBUS.md), else ""
    };
    using Back = std::function<void(const Answer &)>;
    enum class Link { Looking, NotRunning, Connected };

    explicit SolwindClient(QObject *parent = nullptr);
    void start();                                         // (once the signals are connected)
    void stop();                                          // no change, answer or signal comes any more

    Link link() const { return m_link; }
    bool connected() const { return m_link == Link::Connected; }
    QVariantMap state(const QString &object) const { return m_state.value(object); }
    const QVariantList &history() const { return m_history; }   // the graph's last 10 minutes: [{t, cpu, gpu, fan}]

    // object: daemon | fans | sensors | keyboard; the arguments as they come from JavaScript or JSON
    void send(const QString &object, const QString &method, const QVariantList &args, Back back = {});
    // The same with the D-Bus types given ("ia{sv}"): for a method this build doesn't know
    void send(const QString &object, const QString &method, const QString &signature, const QVariantList &args, Back back);
    Answer call(const QString &object, const QString &method, const QString &signature, const QVariantList &args);   // waits, at most 3 s
    // A topic this client shows ("fans", "window"): asked for again when solwindd comes back
    void watch(const QString &topic, bool on);

    static QString notRunningText();

signals:
    void linkChanged();
    void changed(const QString &object, const QVariantMap &values);   // properties that have a new value
    void sampled(const QVariantMap &sample);
    void historyChanged();

private slots:
    void onPropertiesChanged(const QString &iface, const QVariantMap &values, const QStringList &);
    void onSampled(const QVariantMap &sample);

private:
    void readAll();
    void lost();
    void setLink(Link l);
    void take(const solwindapi::Object &o, const QVariantMap &values);
    void setEmpty();
    void loadHistory();
    // The call as a message, or why it can't be one
    QDBusMessage message(const QString &object, const QString &method, const QStringList &types, const QVariantList &args, Answer *why) const;
    static Answer answer(const QDBusMessage &reply);
    // LastRefusal: the call, and its code put into a refused answer
    static QDBusMessage refusalQuery();
    static Answer withCode(Answer a, const QDBusMessage &refusal);
    void post(const QDBusMessage &m, const Answer &why, Back back);
    // The same for this client's own reads: an answer that comes after solwindd went (m_run) is dropped
    void ask(const QDBusMessage &m, Back back);

    QDBusConnection m_bus;
    QDBusServiceWatcher m_watcher;
    QTimer m_retry;                                       // a read that failed: again in a second
    quint64 m_run = 0;                                    // which read of solwindd's state counts: older answers don't
    QHash<QString, QVariantMap> m_state;
    QVariantList m_history;
    QSet<QString> m_topics;
    Link m_link = Link::Looking;
    bool m_stopped = false;
};
