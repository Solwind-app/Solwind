#include "SystemdWatchdog.h"

#include <QCoreApplication>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

SystemdWatchdog::SystemdWatchdog(QObject *parent) : QObject(parent)
{
    bool ok = false;
    const qint64 usec = qEnvironmentVariable("WATCHDOG_USEC").toLongLong(&ok);
    const QByteArray pidText = qgetenv("WATCHDOG_PID");
    QByteArray path = qgetenv("NOTIFY_SOCKET");
    // Read once and gone: the programs solwindd starts (nbfc, pkexec, a plugin's) are not systemd's main process
    for (const char *v : { "WATCHDOG_USEC", "WATCHDOG_PID", "NOTIFY_SOCKET" }) qunsetenv(v);
    if (!ok || usec <= 0) return;
    if (!pidText.isEmpty() && pidText.toLongLong(&ok) != qint64(::getpid())) return;   // meant for another process
    if (path.startsWith('@')) path[0] = '\0';             // abstract namespace
    else if (!path.startsWith('/')) return;               // unset, or a kind of address this doesn't speak (vsock:)
    if (path.size() >= qsizetype(sizeof(sockaddr_un::sun_path))) return;
    m_fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (m_fd < 0) {
        std::fprintf(stderr, "%s: no socket for systemd's watchdog: %s\n", qPrintable(QCoreApplication::applicationName()), std::strerror(errno));
        return;
    }
    m_address = path;
    // Three pings per period: one late timer is not yet a hang
    m_timer.setInterval(int(std::clamp<qint64>(usec / 3000, 100, 60000)));
    connect(&m_timer, &QTimer::timeout, this, &SystemdWatchdog::ping);
}

SystemdWatchdog::~SystemdWatchdog()
{
    if (m_fd >= 0) ::close(m_fd);
}

void SystemdWatchdog::start()
{
    if (!enabled()) return;
    ping();
    m_timer.start();
    std::fprintf(stderr, "%s: systemd's watchdog on, a ping every %d ms\n", qPrintable(QCoreApplication::applicationName()), m_timer.interval());
}

void SystemdWatchdog::ping()
{
    sockaddr_un a = {};
    a.sun_family = AF_UNIX;
    std::memcpy(a.sun_path, m_address.constData(), size_t(m_address.size()));
    const socklen_t len = socklen_t(offsetof(sockaddr_un, sun_path) + size_t(m_address.size())
                                    + (m_address.startsWith('\0') ? 0 : 1));
    static const char msg[] = "WATCHDOG=1";
    if (::sendto(m_fd, msg, sizeof msg - 1, MSG_NOSIGNAL, reinterpret_cast<const sockaddr *>(&a), len) < 0) {
        static bool told = false;                         // (once: every few seconds would flood the journal)
        if (!told) std::fprintf(stderr, "%s: systemd's watchdog not reached: %s\n", qPrintable(QCoreApplication::applicationName()), std::strerror(errno));
        told = true;
    }
}
