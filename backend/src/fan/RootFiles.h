#pragma once

// The files solwind-helper relies on, and the test mode mark (docs/HELPER.md), Qt Core only: solwind-helper checks them
// before it writes, solwindd reads the same mark to know whether an untested plugin is being tested.

#include <QByteArray>
#include <QString>

#include <sys/types.h>

namespace rootfiles {
constexpr qint64 testingNs = 2LL * 3600 * 1000000000;   // a test mode mark lasts 2 h of CLOCK_BOOTTIME
// A file relied on: not a link, owner's, nobody else may change it or a folder above it up to `top`. "" or why not.
QString unsafeFile(const QString &path, uid_t owner, const QString &top);
QByteArray bootId();                      // this boot's id (/proc/sys/kernel/random/boot_id)
qint64 boottimeNs();                      // CLOCK_BOOTTIME (counts suspend)
// A mark's text: this boot's id and the boot time it is made at
QByteArray markAt(qint64 madeNs);
inline QByteArray markNow() { return markAt(boottimeNs()); }
// A valid mark at path (safe as unsafeFile says, this boot's, made less than `lastsNs` ago by `now`, not in the future);
// *endsInMs: how long it still lasts
bool markValid(const QString &path, uid_t owner, const QString &top, qint64 now, qint64 *endsInMs = nullptr, qint64 lastsNs = testingNs);
}
