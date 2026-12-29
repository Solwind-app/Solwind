#pragma once

// solwindd's side of solwind-helper's socket (docs/HELPER.md): one connection, requests answered in order. A JSON fan
// plugin installed for the helper writes through this; it never blocks the event loop.

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

class QLocalSocket;

class HelperClient : public QObject
{
    Q_OBJECT
public:
    using Answer = std::function<void(const QJsonObject &)>;
    // socketPath "": $SOLWIND_HELPER_SOCKET, else /run/solwind/helper.sock
    explicit HelperClient(QString socketPath = {}, QObject *parent = nullptr);
    ~HelperClient() override;

    bool held() const { return m_held; }
    bool claiming() const { return m_claiming; }
    // Connects if needed, greets, claims; answer: the claim's answer (ok, or code / error; "no-helper" if there is no
    // helper to connect to, "disconnected" if the connection closed before the answer)
    void claim(const QString &plugin, const QByteArray &sha256, Answer answer);
    // The same to measure the plugin's lowest speed (docs/HELPER.md "Measuring"): only an answer with "measuring": true is
    // a measurement, a helper that doesn't know it yet gives an ordinary lease
    void claimToMeasure(const QString &plugin, const QByteArray &sha256, Answer answer);
    void set(int fan, const QString &pwm, int percent, Answer answer);
    void setAuto(int fan, const QString &pwm, Answer answer);   // fan -1 (pwm ""): all
    void ping(Answer answer = nullptr);   // (without the lease: nothing is sent, no answer)
    void status(Answer answer);
    // What the plugin's fans do, for a driver only root can read ("fans": [{ percent, temp }]); without a lease too
    void readFans(const QString &plugin, Answer answer);
    // The lease ends (the helper hands the fans back, then answers). Without the lease: nothing is sent, no answer
    void release(Answer answer = nullptr);

signals:
    // The lease is gone (the connection closed, the helper said there is none): the helper handed the fans back
    void lost(const QString &why);

private:
    void claim(const QJsonObject &req, Answer answer);
    void send(const QJsonObject &req, Answer answer);
    void connected();
    void read();
    void closed(const QString &why);

    QString m_path;
    QLocalSocket *m_socket = nullptr;
    QByteArray m_buffer;
    QList<QByteArray> m_out;              // lines written once connected
    QList<Answer> m_waiting;              // one per line sent, in order
    bool m_held = false, m_claiming = false;
};
