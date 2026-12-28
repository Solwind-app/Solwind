#include "Watch.h"

#include "client/SolwindClient.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSocketNotifier>
#include <QTimer>

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>
#include <utility>

using namespace Qt::StringLiterals;

namespace {
constexpr int gatherMs = 30;                              // changes that come together are one line
constexpr qsizetype lineMax = 1 << 20;                    // a line on stdin longer than this isn't one

class Watcher : public QObject
{
public:
    explicit Watcher(const QStringList &names) : m_names(names), m_in(STDIN_FILENO, QSocketNotifier::Read), m_out(STDOUT_FILENO, QSocketNotifier::Exception)
    {
        m_gather.setSingleShot(true);
        m_gather.setInterval(gatherMs);
        connect(&m_gather, &QTimer::timeout, this, &Watcher::writeState);
        connect(&m_client, &SolwindClient::linkChanged, this, [this] { for (const QString &n : m_names) changed(n); });
        connect(&m_client, &SolwindClient::changed, this, &Watcher::changed);
        connect(&m_client, &SolwindClient::historyChanged, this, [this] { changed(u"history"_s); });
        connect(&m_in, &QSocketNotifier::activated, this, &Watcher::read);
        // (the reading end closed: an error condition, also while there is nothing to write)
        connect(&m_out, &QSocketNotifier::activated, this, [] { QCoreApplication::exit(0); });
        if (names != QStringList{ u"keyboard"_s }) m_client.watch(u"fans"_s, true);
        m_client.start();
    }

private:
    static void write(const QJsonObject &o)
    {
        const QByteArray b = QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
        if (std::fwrite(b.constData(), 1, size_t(b.size()), stdout) != size_t(b.size()) || std::fflush(stdout) != 0)
            QCoreApplication::exit(0);
    }
    void changed(const QString &name)
    {
        if (!m_names.contains(name)) return;
        m_changed.insert(name);
        // (nothing before it is known whether solwindd runs: the first line would say it doesn't)
        if (m_client.link() != SolwindClient::Link::Looking && !m_gather.isActive()) m_gather.start();
    }
    void writeState()
    {
        m_gather.stop();
        QJsonObject o{ { u"connected"_s, m_client.connected() } };
        for (const QString &n : std::exchange(m_changed, {}))
            o.insert(n, n == u"history"_s ? QJsonValue(QJsonArray::fromVariantList(m_client.history()))
                                          : QJsonValue(QJsonObject::fromVariantMap(m_client.state(n))));
        write(o);
    }

    void read()
    {
        char buf[16384];
        const ssize_t n = ::read(STDIN_FILENO, buf, sizeof buf);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (n <= 0) {
            m_in.setEnabled(false);
            if (const QByteArray last = m_pending.trimmed(); !last.isEmpty()) call(last);
            m_pending.clear();
            return;
        }
        m_pending.append(buf, n);
        qsizetype end;
        while ((end = m_pending.indexOf('\n')) >= 0) {
            const QByteArray line = m_pending.left(end).trimmed();
            m_pending.remove(0, end + 1);
            if (!line.isEmpty()) call(line);
        }
        if (m_pending.size() > lineMax) m_pending.clear();
    }

    void call(const QByteArray &line)
    {
        const QJsonObject o = QJsonDocument::fromJson(line).object();
        const QStringList what = o.value(u"call"_s).toString().split(u'.');
        const auto back = [this, id = o.value(u"id"_s)](const SolwindClient::Answer &a) {
            if (m_gather.isActive()) writeState();
            QJsonObject r{ { u"answer"_s, id.isUndefined() ? QJsonValue() : id }, { u"ok"_s, a.ok } };
            if (a.ok) r.insert(u"value"_s, QJsonValue::fromVariant(a.values.value(0)));
            else {
                r.insert(u"error"_s, a.error);
                r.insert(u"errorName"_s, a.errorName);
                r.insert(u"code"_s, a.code);
            }
            write(r);
        };
        if (what.size() != 2)
            return back({ false, {}, u"not a call: {\"call\": \"<object>.<method>\", \"args\": [...]} on one line"_s, u"solwind.Error.Usage"_s });
        m_client.send(what[0], what[1], o.value(u"args"_s).toArray().toVariantList(), back);
    }

    const QStringList m_names;
    QSet<QString> m_changed;                              // since the last line
    SolwindClient m_client;
    QTimer m_gather;
    QSocketNotifier m_in, m_out;
    QByteArray m_pending;
};
} // namespace

int Watch::run(int argc, char **argv)
{
    // (a standard stream that is closed would be the next file opened: the D-Bus connection)
    for (int fd : { STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO })
        if (::fcntl(fd, F_GETFD) < 0 && errno == EBADF) (void)!::open("/dev/null", O_RDWR);
    QCoreApplication app(argc, argv);
    const QStringList known{ u"daemon"_s, u"fans"_s, u"sensors"_s, u"keyboard"_s, u"history"_s };
    QStringList names = QCoreApplication::arguments().mid(2);
    for (const QString &n : std::as_const(names))
        if (!known.contains(n)) {
            std::fprintf(stderr, "usage: solwind watch [daemon] [fans] [sensors] [keyboard] [history]\n");
            return 2;
        }
    if (names.isEmpty()) names = known.mid(0, 4);
    Watcher w(names);
    return QCoreApplication::exec();
}
