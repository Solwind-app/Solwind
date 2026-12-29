#include "HelperClient.h"

#include <QJsonDocument>
#include <QLocalSocket>

using namespace Qt::StringLiterals;

namespace {
QJsonObject failed(const QString &code, const QString &error)
{
    return { { u"ok"_s, false }, { u"code"_s, code }, { u"error"_s, error } };
}
}

HelperClient::HelperClient(QString socketPath, QObject *parent) : QObject(parent), m_path(std::move(socketPath))
{
    if (m_path.isEmpty()) m_path = qEnvironmentVariable("SOLWIND_HELPER_SOCKET", u"/run/solwind/helper.sock"_s);
}

HelperClient::~HelperClient()
{
    if (m_socket) m_socket->disconnect(this);
}

void HelperClient::send(const QJsonObject &req, Answer answer)
{
    const bool fresh = !m_socket;
    if (fresh) {
        m_socket = new QLocalSocket(this);
        connect(m_socket, &QLocalSocket::connected, this, &HelperClient::connected);
        connect(m_socket, &QLocalSocket::readyRead, this, &HelperClient::read);
        connect(m_socket, &QLocalSocket::disconnected, this, [this] { closed(u"disconnected"_s); });
        connect(m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError) {
            if (m_socket && m_socket->state() != QLocalSocket::ConnectedState) closed(u"no-helper"_s);
        });
        m_out << QJsonDocument(QJsonObject{ { u"op"_s, u"hello"_s }, { u"protocol"_s, 1 } }).toJson(QJsonDocument::Compact) + '\n';
        // (another protocol: the helper closes the connection; what waits is answered "protocol")
        m_waiting << [this](const QJsonObject &a) { if (!a.value(u"ok"_s).toBool()) closed(u"protocol"_s); };
    }
    m_out << QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n';
    m_waiting << std::move(answer);
    // (connecting can fail at once - no helper -: then closed() has answered everything and m_socket is gone)
    if (fresh) m_socket->connectToServer(m_path);
    if (m_socket && m_socket->state() == QLocalSocket::ConnectedState) connected();
}

void HelperClient::connected()
{
    for (const QByteArray &line : std::exchange(m_out, {})) m_socket->write(line);
}

void HelperClient::read()
{
    m_buffer += m_socket->readAll();
    qsizetype nl;
    while ((nl = m_buffer.indexOf('\n')) >= 0) {
        const QJsonObject a = QJsonDocument::fromJson(m_buffer.left(nl)).object();
        m_buffer.remove(0, nl + 1);
        if (m_waiting.isEmpty()) continue;
        Answer answer = m_waiting.takeFirst();
        if (m_held && !a.value(u"ok"_s).toBool() && a.value(u"code"_s).toString() == u"no-lease"_s) {
            m_held = false;
            emit lost(u"no-lease"_s);
        }
        if (answer) answer(a);
        if (!m_socket) return;                            // (closed by the answer)
    }
}

void HelperClient::closed(const QString &why)
{
    if (!m_socket) return;
    QLocalSocket *s = std::exchange(m_socket, nullptr);
    s->disconnect(this);
    s->abort();
    s->deleteLater();
    m_buffer.clear();
    m_out.clear();
    const bool was = std::exchange(m_held, false);
    m_claiming = false;
    for (const Answer &answer : std::exchange(m_waiting, {}))
        if (answer) answer(failed(why, why == u"no-helper"_s ? u"the fan helper (solwind-helper) isn't running"_s
                                       : why == u"protocol"_s ? u"the fan helper is another Solwind version's"_s
                                                              : u"the connection to the fan helper closed"_s));
    if (was) emit lost(why);
}

void HelperClient::claim(const QString &plugin, const QByteArray &sha256, Answer answer)
{
    claim({ { u"op"_s, u"claim"_s }, { u"plugin"_s, plugin }, { u"sha256"_s, QString::fromLatin1(sha256) } }, std::move(answer));
}

void HelperClient::claimToMeasure(const QString &plugin, const QByteArray &sha256, Answer answer)
{
    claim({ { u"op"_s, u"claim"_s }, { u"plugin"_s, plugin }, { u"sha256"_s, QString::fromLatin1(sha256) }, { u"measure"_s, true } },
          std::move(answer));
}

void HelperClient::claim(const QJsonObject &req, Answer answer)
{
    m_claiming = true;
    send(req, [this, answer = std::move(answer)](const QJsonObject &a) {
        m_claiming = false;
        m_held = a.value(u"ok"_s).toBool();
        if (answer) answer(a);
    });
}

void HelperClient::set(int fan, const QString &pwm, int percent, Answer answer)
{
    send({ { u"op"_s, u"set"_s }, { u"fan"_s, fan }, { u"pwm"_s, pwm }, { u"percent"_s, percent } }, std::move(answer));
}

void HelperClient::setAuto(int fan, const QString &pwm, Answer answer)
{
    QJsonObject req{ { u"op"_s, u"auto"_s }, { u"fan"_s, fan } };
    if (fan >= 0) req.insert(u"pwm"_s, pwm);
    send(req, std::move(answer));
}

void HelperClient::ping(Answer answer)
{
    if (m_held) send({ { u"op"_s, u"ping"_s } }, std::move(answer));
}

void HelperClient::status(Answer answer)
{
    send({ { u"op"_s, u"status"_s } }, std::move(answer));
}

void HelperClient::readFans(const QString &plugin, Answer answer)
{
    send({ { u"op"_s, u"read"_s }, { u"plugin"_s, plugin } }, std::move(answer));
}

void HelperClient::release(Answer answer)
{
    if (!m_held) return;
    m_held = false;
    send({ { u"op"_s, u"release"_s } }, std::move(answer));
    if (m_socket) m_socket->flush();
}
