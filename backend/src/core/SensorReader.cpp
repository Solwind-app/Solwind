#include "SensorReader.h"

#include "fan/Temperature.h"

#include <QByteArrayList>
#include <QMap>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace SensorReader {

namespace {

// `[ -r file ]`
bool readable(const QByteArray &path) { return ::access(path.constData(), R_OK) == 0; }

// The whole (small) file, or nullopt-like empty with ok=false on an open/read error
struct Raw {
    bool ok = false;
    QByteArray bytes;
};
Raw slurp(const QByteArray &path, qsizetype limit = 1 << 16)
{
    Raw r;
    const int fd = ::open(path.constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return r;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) { if (errno == EINTR) continue; ::close(fd); return r; }
        if (n == 0) break;
        r.bytes.append(buf, n);
        if (r.bytes.size() >= limit) break;
    }
    ::close(fd);
    r.ok = true;
    return r;
}

bool ifsSpace(char c) { return c == ' ' || c == '\t' || c == '\n'; }
// [[:space:]] in sed (C locale; the process locale is not used for these bytes)
bool posixSpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

// `read -r var < file` with the default IFS: the first line, without leading and trailing spaces/tabs.
// `complete` is read's exit status: false on a read error or when the file ends without a new line.
struct Line {
    bool complete = false;
    QByteArray value;
};
Line readLine(const QByteArray &path)
{
    Line l;
    const Raw r = slurp(path);
    if (!r.ok) return l;
    const qsizetype nl = r.bytes.indexOf('\n');
    QByteArray v = nl < 0 ? r.bytes : r.bytes.left(nl);
    v.replace('\0', QByteArray());                          // bash drops NUL bytes ("ignored null byte")
    qsizetype a = 0, b = v.size();
    while (a < b && ifsSpace(v[a])) ++a;
    while (b > a && ifsSpace(v[b - 1])) --b;
    l.value = v.mid(a, b - a);
    l.complete = nl >= 0;
    return l;
}

// `$(cat file)`: the content without its trailing new lines ("" if it can't be read)
QByteArray catFile(const QByteArray &path)
{
    QByteArray b = slurp(path).bytes;
    while (b.endsWith('\n')) b.chop(1);
    return b;
}

// A shell glob in one folder (prefix*suffix), sorted the way the old scripts saw it: byte order. Measured on the dev
// machine: bash's glob order under C and en_US.UTF-8 (the service's locale) is the same as byte order here
// (temp10_input < temp1_input < temp2_input).
QByteArrayList glob(const QByteArray &dir, const QByteArray &prefix, const QByteArray &suffix = QByteArray())
{
    QByteArrayList out;
    DIR *d = ::opendir(dir.constData());
    if (!d) return out;
    while (const dirent *e = ::readdir(d)) {
        const QByteArray n(e->d_name);
        if (n.startsWith('.') && !prefix.startsWith('.')) continue;          // a glob doesn't match dot files
        if (n.size() < prefix.size() + suffix.size() || !n.startsWith(prefix) || !n.endsWith(suffix)) continue;
        out << n;
    }
    ::closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

// $(prog args) with a time limit (SIGTERM, then SIGKILL): stdout only, or "" if it couldn't run. Waits in short steps
// so a shutdown (stop) doesn't wait for it.
QByteArray run(const QString &prog, const QStringList &args, int timeoutMs, int killMs, const std::atomic<bool> *stop)
{
    QProcess p;
    p.setStandardInputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());           // 2>/dev/null
    p.start(prog, args);
    if (!p.waitForStarted(timeoutMs)) return QByteArray();
    auto stopped = [&] { return stop && stop->load(); };
    for (int waited = 0; !p.waitForFinished(100); waited += 100) {
        if (stopped()) { p.kill(); p.waitForFinished(-1); return QByteArray(); }
        if (waited + 100 >= timeoutMs) {
            p.terminate();
            for (int k = 0; !p.waitForFinished(100); k += 100)
                if (stopped() || k + 100 >= killMs) { p.kill(); p.waitForFinished(-1); break; }
            break;
        }
    }
    return p.readAllStandardOutput();
}

// A card's drivers. Asked for a temperature or a fan speed, amdgpu (before Linux 6.18), xe and i915 wake a sleeping card
// for the answer
const QByteArrayList cardDrivers = { "i915", "xe", "amdgpu", "nouveau" };
const QByteArrayList cpuDrivers = { "coretemp", "k10temp", "zenpower", "acpitz" };

// One fdinfo text as drmClients() lines: nothing for a client that was seen already, or for a driver whose counters
// aren't known here (i915_drm_client.c, amdgpu_fdinfo.c, xe_drm_client.c)
void addClient(const QByteArray &fdinfo, QSet<QByteArray> &seen, QByteArray &out)
{
    struct Engine { QByteArray busy, total, capacity = "1"; };
    QByteArray driver, client;
    QMap<QByteArray, Engine> engines;
    for (const QByteArray &line : fdinfo.split('\n')) {
        const qsizetype c = line.indexOf(':');
        if (c < 0 || !line.startsWith("drm-")) continue;
        const QByteArray key = line.left(c);
        const QByteArray value = line.mid(c + 1).trimmed().split(' ').first();   // (a unit may follow: "12 ns")
        if (key == "drm-driver") driver = value;
        else if (key == "drm-client-id") client = value;
        else if (key.startsWith("drm-engine-capacity-")) engines[key.mid(20)].capacity = value;
        else if (key.startsWith("drm-engine-")) engines[key.mid(11)].busy = value;
        else if (key.startsWith("drm-cycles-")) engines[key.mid(11)].busy = value;
        else if (key.startsWith("drm-total-cycles-")) engines[key.mid(17)].total = value;
    }
    const bool cycles = driver == "xe";
    if (!(cycles || driver == "i915" || driver == "amdgpu") || client.isEmpty() || seen.contains(client)) return;
    seen.insert(client);
    timespec t{};
    ::clock_gettime(CLOCK_MONOTONIC, &t);
    out += "drm|" + client + '|' + QByteArray::number(qint64(t.tv_sec) * 1000000000 + t.tv_nsec) + '\n';
    for (auto e = engines.cbegin(); e != engines.cend(); ++e) {
        if (e->busy.isEmpty() || (cycles && e->total.isEmpty())) continue;
        out += "drm|" + client + '|' + e.key() + '|' + e->busy + '|' + e->total + '|' + e->capacity + '\n';
    }
}

} // namespace

QString round(const Paths &paths, bool gpu, const Options &opt)
{
    QByteArray out;
    // The first line of /proc/stat: cpu user nice system idle iowait irq softirq steal (guest time is part of user)
    const QByteArray stat = slurp("/proc/stat", 4096).bytes;
    const QList<QByteArray> f = stat.left(stat.indexOf('\n')).simplified().split(' ');
    if (f.size() >= 9 && f[0] == "cpu") {
        qulonglong total = 0;
        for (int i = 1; i <= 8; ++i) total += f[i].toULongLong();
        out += "usage|cpu|" + QByteArray::number(total) + '|' + QByteArray::number(f[4].toULongLong() + f[5].toULongLong()) + '\n';
    }
    const QByteArray hwmon = paths.sys(u"/class/hwmon"_s).toLocal8Bit();
    for (const QByteArray &e : glob(hwmon, "hwmon")) {
        const QByteArray h = hwmon + '/' + e;
        if (!readable(h + "/name")) continue;
        const QByteArray n = readLine(h + "/name").value;
        if (cardDrivers.contains(n) && readLine(h + "/device/power/runtime_status").value == "suspended") {
            out += n + "||asleep\n";
            continue;
        }
        const bool cpu = cpuDrivers.contains(n);
        if (cpu || cardDrivers.contains(n)) {
            for (const QByteArray &t : glob(h, "temp", "_input")) {
                const QByteArray f = h + '/' + t;
                if (!readable(f)) continue;
                const Line v = readLine(f);
                if (!v.complete) continue;                       // read -r v < "$t" || continue
                // (a sensor that answers without measuring is left out: another one of the CPU's may still tell)
                bool number = false;
                const double c = double(v.value.toLongLong(&number)) / 1000;
                if (cpu && number && !std::isfinite(plausibleCelsius(c))) continue;
                const QByteArray label = f.left(f.size() - 6) + "_label";
                const QByteArray l = readable(label) ? readLine(label).value : QByteArray();
                out += n + '|' + l + '|' + v.value + '\n';
            }
        }
        for (const QByteArray &fn : glob(h, "fan", "_input")) {
            const QByteArray f = h + '/' + fn;
            if (!readable(f)) continue;
            const Line v = readLine(f);
            if (!v.complete) continue;
            out += "fan|" + n + '|' + fn.mid(3, fn.size() - 9) + '|' + v.value + '\n';   // ${f##*/fan}, %_input
        }
    }

    // NVIDIA: a card that is asleep is left alone (nvidia-smi would wake it). nvidia-smi runs at most once per round:
    // sensors.sh ran the same command once per awake card, which gives the same first temperature.
    const QByteArray pci = paths.sys(u"/bus/pci/devices"_s).toLocal8Bit();
    bool smiDone = false;
    QByteArray smiTemp, smiUsage;
    QString smi;
    bool smiLooked = false;
    for (const QByteArray &e : glob(pci, "")) {
        const QByteArray d = pci + '/' + e;
        if (!readable(d + "/vendor")) continue;
        if (readLine(d + "/vendor").value != "0x10de") continue;
        if (!readLine(d + "/class").value.startsWith("0x03")) continue;
        const QByteArray rs = readable(d + "/power/runtime_status") ? readLine(d + "/power/runtime_status").value : QByteArray();
        if (rs == "suspended") { out += "nvidia||asleep\n"; continue; }
        if (!gpu) { out += "nvidia||skip\n"; continue; }
        if (!smiLooked) {
            smiLooked = true;
            smi = opt.nvidiaSmi.isEmpty() ? QStandardPaths::findExecutable(u"nvidia-smi"_s) : opt.nvidiaSmi;
        }
        if (smi.isEmpty()) continue;                             // not installed: no line
        if (!smiDone) {
            smiDone = true;
            const QByteArray o = run(smi, { u"--query-gpu=temperature.gpu,utilization.gpu"_s, u"--format=csv,noheader,nounits"_s },
                                     opt.smiTimeoutMs, opt.smiKillMs, opt.stop);
            qsizetype k = 0;                                     // ${t%%[!0-9]*}: the leading digits
            while (k < o.size() && o[k] >= '0' && o[k] <= '9') ++k;
            smiTemp = o.left(k);
            const QByteArray u = o.mid(k).left(o.mid(k).indexOf('\n')).trimmed();      // ", 13" (or ", [N/A]")
            if (u.startsWith(',')) smiUsage = u.mid(1).trimmed();
        }
        out += smiTemp.isEmpty() ? QByteArray("nvidia||fail\n") : "nvidia||" + smiTemp + "000\n";
        if (!smiTemp.isEmpty() && !smiUsage.isEmpty()) out += "usage|gpu|" + smiUsage + '\n';
    }
    return QString::fromUtf8(out);
}

QString drmClients(const Paths &paths, const QString &pciAddress, const std::atomic<bool> *stop)
{
    if (pciAddress.isEmpty()) return QString();
    const QByteArray card = paths.sys(u"/bus/pci/devices/"_s + pciAddress).toLocal8Bit();
    // Reading an xe client's fdinfo takes a runtime PM reference: it would wake a sleeping card
    const QByteArray rs = readLine(card + "/power/runtime_status").value;
    if (rs == "suspended" || rs == "suspending") return QString();
    QByteArrayList nodes;
    for (const char *kind : { "card", "renderD" })
        for (const QByteArray &n : glob(card + "/drm", kind)) nodes << "/dev/dri/" + n;
    if (nodes.isEmpty()) return QString();

    QByteArray out;
    QSet<QByteArray> seen;
    const QByteArray proc = paths.proc(QString()).toLocal8Bit();
    const uid_t me = ::getuid();
    const auto stopped = [stop] { return stop && *stop; };
    for (const QByteArray &pid : glob(proc, "")) {
        if (stopped()) return QString();
        if (pid[0] < '1' || pid[0] > '9') continue;
        const QByteArray process = proc + '/' + pid;
        struct stat st;
        if (::stat(process.constData(), &st) != 0 || st.st_uid != me) continue;
        DIR *fds = ::opendir((process + "/fd").constData());
        if (!fds) continue;                        // gone, or the kernel doesn't let us look into it
        while (const dirent *e = ::readdir(fds)) {
            if (stopped()) break;
            // Only the link is looked at; fdinfo is read for this card's files alone
            char target[64];
            const ssize_t length = ::readlinkat(::dirfd(fds), e->d_name, target, sizeof target);
            if (length <= 0 || !nodes.contains(QByteArray::fromRawData(target, length))) continue;
            addClient(slurp(process + "/fdinfo/" + e->d_name).bytes, seen, out);
        }
        ::closedir(fds);
    }
    return stopped() ? QString() : QString::fromUtf8(out);
}

QString hwInfo(const Paths &paths, const std::atomic<bool> *stop)
{
    QByteArray out;
    // m=$(grep -m1 "model name" /proc/cpuinfo | cut -d: -f2- | sed 's/^[[:space:]]*//')
    QByteArray model;
    for (const QByteArray &line : slurp("/proc/cpuinfo", 1 << 20).bytes.split('\n')) {
        if (!line.contains("model name")) continue;
        const qsizetype c = line.indexOf(':');
        model = c < 0 ? line : line.mid(c + 1);                  // cut prints a line without the delimiter whole
        qsizetype a = 0;
        while (a < model.size() && posixSpace(model[a])) ++a;
        model = model.mid(a);
        break;
    }
    // (the CPUs online; no program needed)
    const long online = ::sysconf(_SC_NPROCESSORS_ONLN);
    const QByteArray threads = online > 0 ? QByteArray::number(qlonglong(online)) : QByteArray();
    out += "cpu|" + model + '|' + threads + '\n';

    const QByteArray pci = paths.sys(u"/bus/pci/devices"_s).toLocal8Bit();
    QString lspci;
    bool lspciLooked = false;
    for (const QByteArray &e : glob(pci, "")) {
        const QByteArray d = pci + '/' + e;
        if (!catFile(d + "/class").startsWith("0x03")) continue;
        const QByteArray v = catFile(d + "/vendor");
        QByteArray n;
        if (v == "0x10de") {
            // The driver's information file doesn't wake the card
            for (const QByteArray &line : slurp("/proc/driver/nvidia/gpus/" + e + "/information").bytes.split('\n')) {
                if (!line.startsWith("Model:")) continue;
                qsizetype a = 6;
                while (a < line.size() && posixSpace(line[a])) ++a;
                n = line.mid(a);
                break;
            }
            // Asleep: lspci could wake it (reading config space)
            if (n.isEmpty() && catFile(d + "/power/runtime_status") == "suspended") n = "NVIDIA GPU";
        }
        if (n.isEmpty()) {
            if (!lspciLooked) { lspciLooked = true; lspci = QStandardPaths::findExecutable(u"lspci"_s); }
            if (!lspci.isEmpty()) {
                // awk -F'\t' '$1=="Device:"{print $2; exit}'
                for (const QByteArray &line : run(lspci, { u"-s"_s, QString::fromLocal8Bit(e), u"-vmm"_s }, 10000, 2000, stop).split('\n')) {
                    const QByteArrayList f = line.split('\t');
                    if (f[0] != "Device:") continue;
                    n = f.size() > 1 ? f[1] : QByteArray();
                    break;
                }
            }
        }
        out += "gpu|" + v + '|' + e + '|' + n + '\n';
    }
    return QString::fromUtf8(out);
}

} // namespace SensorReader
