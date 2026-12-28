#pragma once

// What a driver does with a write, which a plain file can't show. Included by one source file of a test program: every
// write of that process comes by here (Qt's too); only files are asked about

#include <QByteArray>
#include <QString>

#include <cerrno>
#include <functional>
#include <string>
#include <utility>

#include <dlfcn.h>
#include <unistd.h>

// false refuses it (EIO). (Opening the file for writing emptied it: put() what it reads after a refused write)
static std::function<bool(const QString &file, const QByteArray &value)> driverTakes;
extern "C" ssize_t write(int fd, const void *buf, size_t n)
{
    static const auto real = reinterpret_cast<ssize_t (*)(int, const void *, size_t)>(::dlsym(RTLD_NEXT, "write"));
    if (driverTakes) {
        char path[4096];
        const ssize_t len = ::readlink(("/proc/self/fd/" + std::to_string(fd)).c_str(), path, sizeof path);
        if (len > 0 && path[0] == '/') {
            const auto asked = std::exchange(driverTakes, nullptr);        // (it may write itself)
            const bool taken = asked(QString::fromLocal8Bit(path, len), QByteArray(static_cast<const char *>(buf), qsizetype(n)).trimmed());
            driverTakes = asked;
            if (!taken) { errno = EIO; return -1; }
        }
    }
    return real(fd, buf, n);
}
