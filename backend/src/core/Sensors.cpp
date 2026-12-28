#include "Sensors.h"

#include "JsCompat.h"

#include <QDateTime>
#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace {
constexpr double NaN = std::numeric_limits<double>::quiet_NaN();
bool same(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }

QRegularExpression jsRe(const QString &pattern, bool caseless = false)
{
    return QRegularExpression(pattern, caseless ? QRegularExpression::CaseInsensitiveOption : QRegularExpression::NoPatternOption);
}
} // namespace

bool Reading::operator==(const Reading &o) const
{
    return label == o.label && model == o.model && threads == o.threads && same(value, o.value) && note == o.note
        && same(usage, o.usage);
}

// ---------- names ----------

// "13th Gen Intel(R) Core(TM) i7-13700H" -> "Intel Core i7-13700H"
QString SensorParser::cleanCpu(const QString &n)
{
    const QString S = QString::fromUtf16(js::reSpace), D = QString::fromUtf16(js::reDot);
    static const QRegularExpression marks = jsRe(u"\\((R|TM|tm|r)\\)"_s);
    static const QRegularExpression gen = jsRe(u"^\\d+(st|nd|rd|th) Gen"_s + S + u"+"_s, true);
    static const QRegularExpression word = jsRe(S + u"+(CPU|Processor)\\b"_s + D + u"*\\z"_s, true);
    static const QRegularExpression at = jsRe(S + u"+@"_s + D + u"*\\z"_s);
    static const QRegularExpression spaces = jsRe(S + u"+"_s);
    QString s = n;
    s.replace(marks, QString());
    s.replace(gen, QString());                     // (no g flag: the pattern is anchored, at most one match anyway)
    s.replace(word, QString());
    s.replace(at, QString());
    s.replace(spaces, u" "_s);
    return js::trim(s);
}

// "Raptor Lake-P [Iris Xe Graphics]" -> "Iris Xe Graphics"; "NVIDIA GeForce RTX 3050 ..." -> "GeForce RTX 3050 ..."
QString SensorParser::cleanGpu(const QString &n)
{
    static const QRegularExpression bracket = jsRe(u"\\[([^\\]]+)\\]"_s);
    static const QRegularExpression nvidia = jsRe(u"^NVIDIA"_s + QString::fromUtf16(js::reSpace) + u"+"_s);
    const QRegularExpressionMatch m = bracket.match(n);
    QString s = m.hasMatch() ? m.captured(1) : n;
    s.replace(nvidia, QString());
    return js::trim(s);
}

void SensorParser::parseHw(const QString &txt)
{
    HwNames h;
    struct Gpu { QString vendor, address, name; };
    QList<Gpu> gpus;
    for (const QString &line : txt.split(u'\n')) {
        const QStringList p = line.split(u'|');
        if (p[0] == u"cpu"_s && p.size() >= 3) { h.cpu = cleanCpu(p[1]); h.cores = p[2]; }
        else if (p[0] == u"gpu"_s && p.size() >= 4) gpus.append({ p[1], p[2], cleanGpu(p.mid(3).join(u'|')) });
    }
    auto find = [&](auto pred) -> qsizetype {
        for (qsizetype i = 0; i < gpus.size(); ++i) if (pred(i)) return i;
        return -1;
    };
    const qsizetype dgpu = find([&](qsizetype i) { return gpus[i].vendor == u"0x10de"_s; });
    qsizetype igpu = find([&](qsizetype i) { return gpus[i].vendor == u"0x8086"_s; });
    if (igpu < 0 && dgpu >= 0) igpu = find([&](qsizetype i) { return gpus[i].vendor == u"0x1002"_s; });
    const qsizetype other = find([&](qsizetype i) { return i != dgpu && i != igpu; });
    h.gpu = dgpu >= 0 ? gpus[dgpu].name : (other >= 0 ? gpus[other].name : QString());
    h.igpu = igpu >= 0 ? gpus[igpu].name : QString();
    h.igpuAddress = igpu >= 0 ? gpus[igpu].address : QString();
    hw = h;
}

// ---------- one round ----------

void SensorParser::parse(const QString &txt, qint64 nowMs)
{
    double pkg = NaN, coreMax = NaN, amdCpu = NaN, acpi = NaN;
    double nv = NaN, amdGpu = NaN, igpu = NaN;
    QString nvNote;
    bool hasNv = false, nvFailed = false, amdAsleep = false, igpuAsleep = false;
    double cpuUsage = NaN, nvUsage = NaN;
    QString fanDrv;
    QList<double> fanRpm;                          // a JS array with holes: unset entries are NaN
    for (DriverFans &d : fanDrivers) d.rpm.clear();
    for (const QString &line : txt.split(u'\n')) {
        const QStringList p = line.split(u'|');
        if (p[0] == u"fan"_s && p.size() == 4) {
            if (const double v = js::parseInt(p[3]); std::isfinite(v)) {
                DriverFans &d = fanDrivers[p[1]];
                if (const QString file = u"fan%1_input"_s.arg(p[2]); !d.rpm.contains(file)) d.rpm.insert(file, v);
                d.works = d.works || v > 0;
            }
            if (fanDrv.isEmpty()) fanDrv = p[1];   // the first fan driver (hp, thinkpad, dell_smm, ...)
            if (p[1] == fanDrv) {
                const double idx = js::parseInt(p[2]) - 1;
                // fanRpm[idx] = ...: only a valid array index makes an element (negative/NaN become properties)
                if (std::isfinite(idx) && idx >= 0 && idx < (1 << 16)) {
                    const qsizetype k = qsizetype(idx);
                    while (fanRpm.size() <= k) fanRpm.append(NaN);
                    fanRpm[k] = js::parseInt(p[3]);
                }
            }
            continue;
        }
        if (p[0] == u"usage"_s) {
            if (p.size() == 4 && p[1] == u"cpu"_s) {
                const double total = p[2].toDouble(), idle = p[3].toDouble();
                const double dt = total - lastCpuTotal, di = idle - lastCpuIdle;
                if (lastCpuTotal > 0 && dt > 0 && di >= 0 && di <= dt) cpuUsage = 100 * (1 - di / dt);
                lastCpuTotal = total;
                lastCpuIdle = idle;
            } else if (p.size() == 3 && p[1] == u"gpu"_s) {
                bool ok = false;
                const double v = p[2].toDouble(&ok);
                if (ok && v >= 0 && v <= 100) nvUsage = v;
            }
            continue;
        }
        if (p.size() != 3) continue;
        const QString &n = p[0], &raw = p[2];
        const QString l = p[1].toLower();
        if (n == u"nvidia"_s || n == u"nouveau"_s) {
            hasNv = true;
            // not read this round: the last value (while backing off: the error, not an older "asleep")
            if (raw == u"skip"_s) { nv = lastNv; nvUsage = lastNvUsage; nvNote = nvFails > 0 ? u"error"_s : lastNvNote; }
            else if (raw == u"asleep"_s) nvNote = u"asleep"_s;
            else if (raw == u"fail"_s) { nvFailed = true; nvNote = u"error"_s; }
            else nv = js::max(std::isfinite(nv) ? nv : -1, js::parseInt(raw) / 1000);
            continue;
        }
        if (raw == u"asleep"_s) { (n == u"amdgpu"_s ? amdAsleep : igpuAsleep) = true; continue; }
        const double v = js::parseInt(raw) / 1000;
        if (!std::isfinite(v)) continue;
        if (n == u"coretemp"_s) {
            if (l.contains(u"package"_s)) pkg = v;
            else coreMax = std::isfinite(coreMax) ? js::max(coreMax, v) : v;
        } else if (n == u"k10temp"_s || n == u"zenpower"_s) {
            if (!std::isfinite(amdCpu) || l.contains(u"tctl"_s) || l.contains(u"tdie"_s)) amdCpu = v;
        } else if (n == u"acpitz"_s) {
            if (!std::isfinite(acpi)) acpi = v;
        } else if (n == u"i915"_s || n == u"xe"_s) {
            igpu = v;
        } else if (n == u"amdgpu"_s) {
            if (!std::isfinite(amdGpu) || l.contains(u"edge"_s)) amdGpu = v;
        }
    }
    const double cpu = std::isfinite(pkg) ? pkg : (std::isfinite(amdCpu) ? amdCpu : (std::isfinite(coreMax) ? coreMax : acpi));
    QList<Reading> out{ { u"CPU"_s, hw.cpu, hw.cores, cpu, QString(), cpuUsage } };
    double gpu = nv;
    // An AMD card: the GPU, or the iGPU next to an NVIDIA one
    if (std::isfinite(amdGpu)) { if (hasNv) igpu = amdGpu; else gpu = amdGpu; }
    if (amdAsleep && hasNv) igpuAsleep = true;
    const bool gpuAsleep = amdAsleep && !hasNv && !std::isfinite(gpu);
    if (hasNv || std::isfinite(gpu) || gpuAsleep || !hw.gpu.isEmpty())
        out.append({ u"GPU"_s, hw.gpu, QString(), gpu, gpuAsleep ? u"asleep"_s : nvNote, std::isfinite(nv) ? nvUsage : NaN });
    if (std::isfinite(igpu) || igpuAsleep || !hw.igpu.isEmpty())
        out.append({ u"iGPU"_s, hw.igpu, QString(), igpu, std::isfinite(igpu) ? QString() : igpuAsleep ? u"asleep"_s : u"nosensor"_s,
                     igpuUsage });
    if (hasNv) { lastNv = nv; lastNvUsage = nvUsage; lastNvNote = nvNote; }   // used on rounds where the GPU is skipped
    if (nvFailed && !std::isfinite(nv)) {
        nvFails++;
        const double wait = nvFails < 2 ? 0 : std::min(600000.0, 30000 * std::pow(2.0, nvFails - 2));
        nvRetryAt = nowMs + qint64(wait);
        if ((nvFails == 2 || (wait == 600000 && nvFails % 6 == 0)) && log)
            log(u"[solwind] nvidia-smi gave no temperature (failures: %1), next try in %2 s. After an NVIDIA driver update a reboot usually fixes this."_s
                    .arg(nvFails).arg(qint64(js::round(wait / 1000))));
    } else if (std::isfinite(nv) && nvFails > 0) {
        if (log) log(u"[solwind] nvidia-smi works again"_s);
        nvFails = 0;
        nvRetryAt = 0;
    }
    readings = out;
    rpms = fanRpm;
    for (double v : rpms) if (v > 0) { rpmWorks = true; break; }
}

bool SensorParser::parseDrm(const QString &txt)
{
    return showUsage(drmUsage(txt));
}

bool SensorParser::showUsage(double usage)
{
    igpuUsage = usage;
    for (Reading &r : readings) {
        if (r.label != u"iGPU"_s || same(r.usage, usage)) continue;
        r.usage = usage;
        return true;
    }
    return false;
}

// The "drm|" lines of a look (SensorReader::drmClients) against those of the look before
double SensorParser::drmUsage(const QString &txt)
{
    QHash<QString, DrmClient> clients;
    QHash<QString, double> engineBusy;             // the share of the time each engine was busy, the clients added up
    for (const QString &line : txt.split(u'\n')) {
        const QStringList p = line.split(u'|');
        if (p[0] != u"drm"_s) continue;
        if (p.size() == 3) clients[p[1]].ns = p[2].toULongLong();
        if (p.size() != 6) continue;
        DrmClient &client = clients[p[1]];
        const bool ns = p[4].isEmpty();
        DrmEngine e{ p[3].toULongLong(), ns ? client.ns : p[4].toULongLong() };
        const auto before = drmClients.constFind(p[1]);
        if (before != drmClients.cend()) {         // (a new client has nothing to compare with)
            // amdgpu names an engine only once it was used: before that it was 0
            const DrmEngine b = before->engines.value(p[2], { 0, ns ? before->ns : e.total });
            if (e.total > b.total)
                engineBusy[p[2]] += double(e.busy > b.busy ? e.busy - b.busy : 0) / double(e.total - b.total)
                                    / std::max(1.0, p[5].toDouble());
            // A counter may go back for a while (drm-usage-stats.rst): the larger value stays
            e.busy = std::max(e.busy, b.busy);
        }
        client.engines.insert(p[2], e);
    }
    // An engine that is missing this round keeps what it had
    for (auto client = clients.begin(); client != clients.end(); ++client) {
        const QHash<QString, DrmEngine> before = drmClients.value(client.key()).engines;
        for (auto e = before.cbegin(); e != before.cend(); ++e)
            if (!client->engines.contains(e.key())) client->engines.insert(e.key(), *e);
    }
    drmClients = clients;
    // The busiest engine: they work side by side, so their sum would pass 100 % and their average would hide one
    double usage = NaN;
    for (const double share : std::as_const(engineBusy))
        usage = std::fmax(usage, std::min(100.0, 100 * share));
    return usage;
}

void SensorParser::deactivate()
{
    for (Reading &r : readings) { r.value = NaN; r.usage = NaN; }
    lastCpuTotal = lastCpuIdle = 0;                // the next round has nothing to compare with
    drmClients.clear();
    igpuUsage = NaN;
    rpms.clear();
    for (DriverFans &d : fanDrivers) d.rpm.clear();
}

bool SensorParser::nextRoundReadsGpu(bool fast, qint64 nowMs)
{
    if (nvRetryAt - nowMs > 600000) nvRetryAt = nowMs + 600000;   // the clock went back: never wait more than the cap
    const bool gpu = (fast || tick % 4 == 0) && nowMs >= nvRetryAt;
    tick++;
    return gpu;
}

double SensorParser::gpu() const
{
    for (const Reading &r : readings) if (r.label == u"GPU"_s) return r.value;
    return NaN;
}
double SensorParser::cpu() const
{
    for (const Reading &r : readings) if (r.label == u"CPU"_s) return r.value;
    return NaN;
}
bool SensorParser::hasGpu() const
{
    for (const Reading &r : readings) if (r.label == u"GPU"_s) return true;
    return false;
}
double SensorParser::rpm(int i, int nbfcFans) const
{
    return rpmWorks && rpms.size() == nbfcFans && i >= 0 && i < rpms.size() ? rpms[i] : NaN;
}
double SensorParser::rpm(const QString &driver, const QString &file) const
{
    const auto it = fanDrivers.constFind(driver);
    return it != fanDrivers.cend() && it->works ? it->rpm.value(file, NaN) : NaN;
}

// ---------- the service ----------

// Lives in the worker thread: only reads files and runs nvidia-smi / nproc / lspci, never touches the service's state
class SensorWorker : public QObject
{
    Q_OBJECT
public:
    SensorWorker(const Paths &paths, const std::atomic<bool> *stop) : m_paths(paths) { m_opt.stop = stop; }
    void setOptions(SensorReader::Options o) { o.stop = m_opt.stop; m_opt = o; }
public slots:
    void readRound(bool gpu, quint64 generation) { emit roundRead(SensorReader::round(m_paths, gpu, m_opt), generation); }
    void readHw() { emit hwRead(SensorReader::hwInfo(m_paths, m_opt.stop)); }
signals:
    void roundRead(const QString &txt, quint64 generation);
    void hwRead(const QString &txt);
private:
    Paths m_paths;
    SensorReader::Options m_opt;
};

Sensors::Sensors(const Paths &paths, QObject *parent) : QObject(parent), m_paths(paths)
{
    now = [] { return QDateTime::currentMSecsSinceEpoch(); };
    m_p.log = [](const QString &s) { qInfo("%s", qPrintable(s)); };
    m_worker = new SensorWorker(paths, &m_stop);
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &SensorWorker::roundRead, this, [this](const QString &txt, quint64 generation) {
        m_busy = false;
        if (!m_active) return;                    // turned off while it was reading: no fresh values once it is off
        // Started before the sensors were turned off (and on again): not a fresh round. Read again now instead.
        if (generation != m_generation) { poll(); return; }
        const SensorParser before = m_p;
        m_p.parse(txt, now());
        if (!(m_p.readings == before.readings) || m_p.fanDrivers != before.fanDrivers
            || m_p.rpms.size() != before.rpms.size() || m_p.rpmWorks != before.rpmWorks
            || !std::equal(m_p.rpms.begin(), m_p.rpms.end(), before.rpms.begin(), same))
            emit changed();
    });
    connect(m_worker, &SensorWorker::hwRead, this, [this](const QString &txt) {
        m_hwBusy = false;
        const HwNames before = m_p.hw;
        m_p.parseHw(txt);
        if (!(m_p.hw == before)) emit changed();
    });
    m_thread.setObjectName(u"sensors"_s);
    m_timer.setInterval(3000);
    connect(&m_timer, &QTimer::timeout, this, &Sensors::poll);
}

void Sensors::start()
{
    if (m_started) return;
    m_started = true;
    m_thread.start();
    // Hardware names once, before the first round (same thread, so they come first)
    m_hwBusy = true;
    QMetaObject::invokeMethod(m_worker, &SensorWorker::readHw, Qt::QueuedConnection);
    if (m_active) { m_timer.start(); poll(); }
}

Sensors::~Sensors()
{
    m_stop = true;                                // a program the worker runs (nvidia-smi, lspci) is killed now
    *m_scanStop = true;                           // the look through /proc ends between two files
    m_thread.quit();
    m_thread.wait();
    if (!m_started) delete m_worker;              // never moved into a running thread: finished() won't delete it
    // A look stuck in a read can't be interrupted: after a second it is left behind (it holds nothing of this object's)
    if (m_scan && m_scan->wait(1000)) delete m_scan;
}

void Sensors::setReaderOptions(const SensorReader::Options &o)
{
    QMetaObject::invokeMethod(m_worker, [w = m_worker, o] { w->setOptions(o); }, Qt::QueuedConnection);
}

void Sensors::setActive(bool on)
{
    if (on == m_active) return;
    m_active = on;
    if (on) {
        if (!m_started) return;                   // start() begins the reading
        m_timer.start();
        poll();                                   // triggeredOnStart
    } else {
        m_timer.stop();
        ++m_generation;
        m_p.deactivate();                         // the last values would go stale in the tray, status and graph
        emit changed();
    }
}

void Sensors::setFast(bool on)
{
    if (on == m_fast) return;
    m_fast = on;
    m_timer.setInterval(on ? 3000 : 5000);       // (restarts a running timer)
}

void Sensors::setWatched(bool on)
{
    m_watched = on;
}

void Sensors::poll()
{
    if (m_busy || !m_started || !m_active) return;
    const bool gpu = m_p.nextRoundReadsGpu(m_fast, now());
    m_busy = true;
    QMetaObject::invokeMethod(m_worker, [w = m_worker, gpu, g = m_generation] { w->readRound(gpu, g); }, Qt::QueuedConnection);
    scanClients();
}

// The iGPU's usage, next to a round: in a thread of its own, one at a time. While one is stuck only this number is
// missing
void Sensors::scanClients()
{
    if (!m_watched || m_p.hw.igpuAddress.isEmpty()) {
        if (m_p.parseDrm(QString())) emit changed();  // not looked for: nothing to show or to compare the next look with
        return;
    }
    if (m_scan) {
        // (a usage as old as this would be shown as current; half a round, as the timer may fire a little early)
        if (now() - m_scanAt >= m_timer.interval() / 2 && m_p.showUsage(NaN)) emit changed();
        return;
    }
    const auto lines = std::make_shared<QString>();
    m_scan = QThread::create([lines, paths = m_paths, igpu = m_p.hw.igpuAddress, stop = m_scanStop] {
        *lines = SensorReader::drmClients(paths, igpu, stop.get());
    });
    m_scan->setObjectName(u"drm"_s);
    m_scanAt = now();
    connect(m_scan, &QThread::finished, this, [this, lines, g = m_generation] {
        m_scan = nullptr;
        if (!m_active || !m_watched || g != m_generation) return;   // looked for before they were turned off
        if (m_p.parseDrm(*lines)) emit changed();
    });
    connect(m_scan, &QThread::finished, m_scan, &QObject::deleteLater);
    m_scan->start();
}

#include "Sensors.moc"
