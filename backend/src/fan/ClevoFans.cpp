// SAFETY: opened only where the firmware names a Clevo, for one command at a time, and nothing is sent before the driver itself
// says so (R_HWCHECK_CL). Only the two writes below exist: speeds of lowestDuty to 255, and automatic.
#include "ClevoFans.h"
#include "plugins/Sysfs.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
// (tuxedo_io_ioctl.h 24-61. Their size is a pointer's, what they carry is an int32_t)
constexpr unsigned long hwCheck = _IOR(0xEC, 0x05, int32_t *), fanInfo1 = _IOR(0xED, 0x10, int32_t *), fanInfo2 = _IOR(0xED, 0x11, int32_t *),
                        fanInfo3 = _IOR(0xED, 0x12, int32_t *), fanSpeed = _IOW(0xEE, 0x10, int32_t *), fanAuto = _IOW(0xEE, 0x11, int32_t *);

struct Device {
    int fd;
    explicit Device(const Paths &paths) : fd(::open(QFile::encodeName(clevo::folder(paths) + u'/' + clevo::deviceFile).constData(), O_RDWR | O_CLOEXEC)) {}
    ~Device() { if (fd >= 0) ::close(fd); }
    Q_DISABLE_COPY(Device)
    bool ask(unsigned long command, int32_t &value) const { return ::ioctl(fd, command, &value) == 0; }
    bool isClevo() const { int32_t is = 0; return ask(hwCheck, is) && is == 1; }
    // Byte 0 the duty, 2 the temperature ("more consistently implemented" than 1), 1 °C or less for a fan that isn't there
    // (nb01_device.hh 104-115); the driver gives 0 also when the firmware didn't answer
    std::optional<clevo::Reading> info(int fan) const
    {
        int32_t v = 0;
        if (!ask(fan == 0 ? fanInfo1 : fan == 1 ? fanInfo2 : fanInfo3, v)) return std::nullopt;
        const int celsius = int8_t(v >> 16 & 0xff);
        return celsius > 1 ? std::optional(clevo::Reading{ v & 0xff, celsius }) : std::nullopt;
    }
};

bool send(const Paths &paths, unsigned long command, int32_t value, QString *error)
{
    const Device d(paths);
    if (d.fd < 0) { *error = QString::fromLocal8Bit(std::strerror(errno)); return false; }
    if (!d.isClevo()) { *error = u"the driver finds no Clevo here"_s; return false; }
    if (!d.ask(command, value)) { *error = QString::fromLocal8Bit(std::strerror(errno)); return false; }
    // (the driver says it worked whatever the firmware answered, tuxedo_io.c 388 and 398: at least it has to answer at all)
    if (d.info(0)) return true;
    *error = u"the firmware doesn't answer"_s;
    return false;
}
}

QString clevo::folder(const Paths &paths) { return paths.sysRoot + u"/dev"_s; }

bool clevo::here(const Paths &paths)
{
    const auto named = [&](const QString &bus, const QString &name) {
        return !QDir(paths.sys(bus)).entryList({ name + u'*' }, QDir::AllEntries | QDir::System).isEmpty();
    };
    // (clevo_interfaces.h 27-31. The WMI name isn't Clevo's alone)
    if (!QFileInfo::exists(folder(paths) + u'/' + deviceFile)
        || !(named(u"/bus/acpi/devices"_s, u"CLV0001"_s) || named(u"/bus/wmi/devices"_s, u"ABBC0F6B-8EA1-11D1-00A0-C90629100000"_s))) return false;
    const Device d(paths);
    return d.fd >= 0 ? d.isClevo() : errno == EACCES;
}

bool clevo::fourthFanUnknown(const Paths &paths)
{
    const QString board = sysfs::dmi(paths, u"board_name"_s);
    return board.isEmpty() || (board.startsWith(u"V7"_s, Qt::CaseInsensitive) && board != u"V7xxTUx"_s);
}

bool clevo::hidden(const Paths &paths) { return QFileInfo::exists(paths.sys(u"/class/tuxedo_io/tuxedo_io"_s)) && !here(paths); }

std::optional<clevo::Reading> clevo::read(const Paths &paths, int fan)
{
    const Device d(paths);
    return d.fd >= 0 && d.isClevo() ? d.info(fan) : std::nullopt;
}

bool clevo::set(const Paths &paths, std::array<int, 3> duty, QString *error)
{
    int32_t value = 0;                                    // (byte 3, a fourth fan's, stays 0 as TUXEDO's program leaves it: fourthFanUnknown)
    for (int i = 0; i < 3; ++i) value |= std::clamp(duty[i], lowestDuty, highestDuty) << 8 * i;
    return send(paths, fanSpeed, value, error);
}

// (a bit per fan; TUXEDO's program always gives back all four, nb01_device.hh 60-67)
bool clevo::automatic(const Paths &paths, QString *error) { return send(paths, fanAuto, 0xF, error); }
