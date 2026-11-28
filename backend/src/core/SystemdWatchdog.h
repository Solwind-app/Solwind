#pragma once

#include <QByteArray>
#include <QObject>
#include <QTimer>

// systemd's watchdog (WatchdogSec= in the unit): a "WATCHDOG=1" datagram to $NOTIFY_SOCKET from a timer on the main
// thread, the one the fan loop runs on. If the main thread hangs (a driver call that never returns), the pings stop,
// systemd ends solwindd with SIGABRT and ExecStopPost hands the fans back, instead of the fans staying at their last
// manual speed. Off when the unit sets no watchdog ($WATCHDOG_USEC unset, or $WATCHDOG_PID another process's).
class SystemdWatchdog : public QObject
{
    Q_OBJECT
public:
    explicit SystemdWatchdog(QObject *parent = nullptr);
    ~SystemdWatchdog() override;

    bool enabled() const { return m_fd >= 0; }
    int intervalMs() const { return m_timer.interval(); }
    void start();

private:
    void ping();

    int m_fd = -1;
    QByteArray m_address;                                 // sockaddr_un.sun_path, a leading 0 for an abstract one
    QTimer m_timer;
};
