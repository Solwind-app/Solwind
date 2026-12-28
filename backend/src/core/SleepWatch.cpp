#include "SleepWatch.h"

#include <cstdio>

using namespace Qt::StringLiterals;

SleepWatch::SleepWatch(QDBusConnection bus, QObject *parent) : QObject(parent)
{
    if (!bus.isConnected()) {
        std::fprintf(stderr, "solwindd: no system bus: waking up is noticed only from the clock\n");
        return;
    }
    m_listening = bus.connect(u"org.freedesktop.login1"_s, u"/org/freedesktop/login1"_s,
                              u"org.freedesktop.login1.Manager"_s, u"PrepareForSleep"_s, this, SLOT(prepareForSleep(bool)));
    if (!m_listening) std::fprintf(stderr, "solwindd: logind's sleep signal not watched: waking up is noticed only from the clock\n");
}

void SleepWatch::prepareForSleep(bool start)
{
    m_sleeping = start;
    if (start) emit goingToSleep();
    else emit wokeUp();
}
