#pragma once

#include "client/SolwindClient.h"

#include <QJSValue>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QQmlPropertyMap>

// The properties of one of solwindd's objects (QQmlPropertyMap's own constructor for subclasses)
class DBusMirror : public QQmlPropertyMap
{
    Q_OBJECT
public:
    explicit DBusMirror(QObject *parent) : QQmlPropertyMap(this, parent) {}
};

// The QML module of solwindd's API (docs/WRITING-A-UI.md): import Solwind, then Solwind.fans.Fans,
// Solwind.send("fans", "ChangeFan", [id, { mode: 1, fixed: 0.4 }]). SolwindClient does the work; this gives it to QML.
class SolwindBus : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Solwind)
    QML_SINGLETON
    // solwindd runs and all of its state is here. The properties below exist either way (empty while it doesn't run)
    Q_PROPERTY(bool connected READ connected NOTIFY connectedChanged)
    Q_PROPERTY(QQmlPropertyMap *daemon READ daemon CONSTANT)     // /solwind, solwind.Daemon
    Q_PROPERTY(QQmlPropertyMap *fans READ fans CONSTANT)         // /solwind/Fans, solwind.Fans
    Q_PROPERTY(QQmlPropertyMap *sensors READ sensors CONSTANT)   // /solwind/Sensors, solwind.Sensors
    Q_PROPERTY(QQmlPropertyMap *keyboard READ keyboard CONSTANT) // /solwind/Keyboard, solwind.Keyboard
    // The graph: the last 10 minutes, [{ t (ms since the epoch), cpu, gpu, fan (average %) }]
    Q_PROPERTY(QVariantList history READ history NOTIFY historyChanged)

public:
    // Made by the engine through create() (Qt takes a default constructor over create(): qqmlprivate.h, so there is none)
    explicit SolwindBus(QObject *parent);
    static SolwindBus *create(QQmlEngine *qml, QJSEngine *js);   // Qt.quit() stops the updates, see close()

    bool connected() const { return m_client.connected(); }
    QQmlPropertyMap *daemon() { return &m_daemon; }
    QQmlPropertyMap *fans() { return &m_fans; }
    QQmlPropertyMap *sensors() { return &m_sensors; }
    QQmlPropertyMap *keyboard() { return &m_keyboard; }
    QVariantList history() const { return m_client.history(); }

    // A method of object "daemon" | "fans" | "sensors" | "keyboard" with its arguments as they are: it doesn't wait.
    // back (if given) is called with { ok, value (what it returned), values, error (in the user's language), errorName,
    // code (of a solwind.Error.Failed, else "") }; without it a refusal comes as refused()
    Q_INVOKABLE void send(const QString &object, const QString &method, const QVariantList &args = {},
                          const QJSValue &back = QJSValue());
    // A topic this UI shows ("fans": the sensors are read; "window": faster), kept when solwindd restarts
    Q_INVOKABLE void watch(const QString &topic, bool on);

    // The same calls with the arguments' D-Bus types in order ("ia{sv}"), for a method this module doesn't know. call()
    // waits for the answer (at most 3 s: the UI stands still meanwhile) and returns it
    Q_INVOKABLE QVariantMap call(const QString &object, const QString &method, const QString &signature = QString(),
                                 const QVariantList &args = {});
    Q_INVOKABLE void callLater(const QString &object, const QString &method, const QString &signature,
                               const QVariantList &args, const QJSValue &back);

signals:
    void connectedChanged();
    void historyChanged();
    void sampled(const QVariantMap &sample);                  // a new sample of the graph
    // a send() without `back` that solwindd refused
    void refused(const QString &method, const QString &error, const QString &code);

private:
    DBusMirror *map(const QString &object);
    // The QML asked to quit (Qt.quit): no more updates or callbacks. The daemon's answer to a last call (its Quit
    // hands the fans back) would otherwise reach bindings while the engine tears them down ("Unable to assign
    // [undefined]", measured); pending answers are dropped with their QJSValue callbacks.
    void close();
    static QVariantMap toMap(const SolwindClient::Answer &a);
    SolwindClient::Back toBack(const QString &method, const QJSValue &back);

    SolwindClient m_client;
    QPointer<QJSEngine> m_engine;                 // (from create(): for the callbacks)
    DBusMirror m_daemon{ this }, m_fans{ this }, m_sensors{ this }, m_keyboard{ this };
};
