#include "SleepWatch.h"

#include <QDBusMessage>
#include <QDBusReply>

#include <cstdio>

using namespace Qt::StringLiterals;

SleepWatch::SleepWatch(QDBusConnection bus, QObject *parent) : QObject(parent), m_bus(bus)
{
    if (!bus.isConnected()) {
        std::fprintf(stderr, "solwindd: no system bus: waking up is noticed only from the clock\n");
        return;
    }
    m_listening = bus.connect(u"org.freedesktop.login1"_s, u"/org/freedesktop/login1"_s,
                              u"org.freedesktop.login1.Manager"_s, u"PrepareForSleep"_s, this, SLOT(prepareForSleep(bool)));
    if (!m_listening) std::fprintf(stderr, "solwindd: logind's sleep signal not watched: waking up is noticed only from the clock\n");
}

void SleepWatch::hold(bool on)
{
    m_lock = {};                                          // (the last copy of it: closed, and let go by that)
    if (!on || !m_listening) return;
    QDBusMessage call = QDBusMessage::createMethodCall(u"org.freedesktop.login1"_s, u"/org/freedesktop/login1"_s,
                                                       u"org.freedesktop.login1.Manager"_s, u"Inhibit"_s);
    call << u"sleep"_s << u"Solwind"_s << u"Giving the fans back"_s << u"delay"_s;
    const QDBusReply<QDBusUnixFileDescriptor> lock = m_bus.call(call, QDBus::Block, 2000);
    if (lock.isValid()) m_lock = lock.value();
    else std::fprintf(stderr, "solwindd: the computer can't be asked to wait before it sleeps: %s\n", qPrintable(lock.error().message()));
}

void SleepWatch::prepareForSleep(bool start)
{
    m_sleeping = start;
    if (start) emit goingToSleep();
    else emit wokeUp();
}
