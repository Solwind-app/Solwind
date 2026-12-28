#pragma once

#include <QDBusConnection>
#include <QObject>

// systemd-logind's PrepareForSleep(bool) on the system bus: true just before suspend or hibernate, false right after
// waking up. Any user may listen; nothing is asked of logind here (no inhibitor). Without a system bus or logind it stays
// silent, and the keyboard's clock check still finds a wake-up.
class SleepWatch : public QObject
{
    Q_OBJECT
public:
    explicit SleepWatch(QDBusConnection bus, QObject *parent = nullptr);
    bool listening() const { return m_listening; }
    bool sleeping() const { return m_sleeping; }           // told that it is about to sleep, and not yet that it woke up

signals:
    void goingToSleep();
    void wokeUp();

private slots:
    void prepareForSleep(bool start);

private:
    bool m_listening = false, m_sleeping = false;
};
