// SAFETY: a fan plugin's file names only plain file names inside the hwmon folder it matched by name; fan/FanDriver writes
// them. Values written are whole numbers the file declares and the core's speeds, never text from the file. Speeds never go
// below minPercent; the hand-back writes "auto" to the mode files. A plugin that says it wasn't tested writes nothing (the
// core checks trust).
#include "JsonFan.h"

#include "FanId.h"
#include "HelperClient.h"

#include "fan/Clock.h"
#include "plugins/Sysfs.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace Qt::StringLiterals;
using Mode = FanDriver::Mode;

namespace {
// The device a hwmon folder belongs to, as FanId wants it: "<subsystem>/<device folder>" (platform/hp-wmi,
// pci/0000:01:00.0), from its `device` link; "" if it has none
QString hwmonDevice(const QString &dir)
{
    const QString dev = QFileInfo(dir + u"/device"_s).canonicalFilePath();
    if (dev.isEmpty()) return QString();
    const QString subsystem = QFileInfo(QFileInfo(dev + u"/subsystem"_s).canonicalFilePath()).fileName();
    const QString name = QFileInfo(dev).fileName();
    return subsystem.isEmpty() || name.isEmpty() ? QString() : subsystem + u'/' + name;
}
}

JsonFan::JsonFan(QString id, JsonFanSpec spec, const PluginHost &host, QObject *parent, QByteArray viaHelperSha256)
    : FanPlugin(parent), m_id(std::move(id)), m_drv(std::move(spec), host.paths()), m_spec(m_drv.spec()), m_host(host),
      m_helperSha(std::move(viaHelperSha256))
{
    const Paths &paths = m_host.paths();
    // "{board_name}" and the like: DMI fields (only names, never paths)
    m_config = m_spec.configId;
    static const QRegularExpression field(u"\\{([a-z_]{1,32})\\}"_s);
    for (const QRegularExpressionMatch &mt : field.globalMatch(m_spec.configId))
        m_config.replace(mt.captured(0), sysfs::dmi(paths, mt.captured(1)));
    m_config = m_config.simplified();
    for (const JsonFanSpec::Fan &f : m_spec.fans) m_fans << Fan{ f.name };
    m_pct = QList<int>(m_spec.fans.size(), -1);
    m_stillSince = QList<std::optional<qint64>>(m_spec.fans.size());
    m_stillReads = QList<int>(m_spec.fans.size(), 0);
    m_lowest = QList<int>(m_spec.fans.size(), m_spec.minPercent);
    m_linked = QList<bool>(m_spec.fans.size(), false);
    now = &Clock::awakeMs;
    m_mode = QList<FanDriver::Mode>(m_spec.fans.size(), FanDriver::Mode::Automatic);
    m_timer.setInterval(5000);
    connect(&m_timer, &QTimer::timeout, this, &JsonFan::poll);
}

FanPlugin::Trust JsonFan::trust() const
{
    switch (m_spec.trustHere(m_host.paths())) {
    case JsonFanSpec::Trust::WriteTested: return Trust::WriteTested;
    case JsonFanSpec::Trust::Untested: return Trust::Untested;
    case JsonFanSpec::Trust::ReadOnly: break;
    }
    return Trust::ReadOnly;
}

void JsonFan::start()
{
    if (m_spec.driverKnowsBoards && !m_spec.testedHere(m_host.paths()))
        std::fprintf(stderr, "solwindd: %s writes here because the driver supports this board (%s); nobody told of trying it on one yet. "
                             "Watch the temperatures and the fan speeds at first\n", qPrintable(m_id),
                     qPrintable(sysfs::dmi(m_host.paths(), u"board_name"_s)));
    m_nbfc = m_spec.conflictsNbfc && sysfs::nbfcRuns(m_host.paths());
    if (!m_helperSha.isEmpty()) {
        // (the helper hands back what a helper that died left on manual)
        const bool writes = m_spec.mayWrite(m_host.paths());
        if (writes || restsInSleep()) {
            m_helper = new HelperClient({}, this);
            connect(m_helper, &HelperClient::lost, this, [this](const QString &why) {
                std::fprintf(stderr, "solwindd: the fan helper's lease is gone (%s): the fans are back on automatic\n", qPrintable(why));
                m_writable = false;
                m_helperCode = why;
                m_helperError.clear();
                m_pct.fill(-1);
                emit changed();
            });
            claim();
        }
        if (writes && m_spec.speed == JsonFanSpec::Speed::Clevo)
            std::fprintf(stderr, "solwindd: %s: this driver tells no RPM: a fan that doesn't turn isn't noticed. Watch the temperatures\n", qPrintable(m_id));
        m_timer.start();
        poll();
        return;
    }
    m_writable = writableNow();
    // Left by a solwindd that died without its hand-back: nothing watches these fans now. (Only by a plugin that may
    // write at all: an untested one only reads, and the manual mode may be another program's.)
    if (m_spec.mayWrite(m_host.paths()) && m_writable && !m_nbfc)
        for (const QString &f : m_drv.handBackLeftManual().failed)
            std::fprintf(stderr, "solwindd: handing back a fan left on manual failed: %s\n", qPrintable(f));
    m_timer.start();
    poll();
}

void JsonFan::setFast(bool fast)
{
    const int ms = fast ? 3000 : 5000;
    if (m_timer.interval() != ms) m_timer.setInterval(ms);
}

void JsonFan::poll()
{
    ++m_seq;
    const Paths &paths = m_host.paths();
    // The driver loaded again can come back as another hwmon<n>, and its old number can be another driver's now:
    // looked up again whenever the folder isn't this driver's any more
    const bool moved = m_drv.relocate();
    const QString &dir = m_drv.dir();
    nameFans();
    if (m_spec.temperature == u"cpu"_s) {
        if (m_tempFile.isEmpty() || !QFileInfo::exists(m_tempFile)) m_tempFile = sysfs::cpuTempFile(paths);
    } else {
        m_tempFile = dir.isEmpty() ? QString() : dir + u'/' + m_spec.temperature;
    }
    const bool nbfc = m_spec.conflictsNbfc && sysfs::nbfcRuns(paths);
    const bool writable = writableNow();
    if (m_askedAt && now() - *m_askedAt >= 15000) m_told.clear();   // (it hangs: the last answer isn't how it is now)
    const bool up = m_drv.sameDriver() && told();
    m_mode = up ? m_drv.modes() : QList<Mode>(m_pct.size(), Mode::Unknown);
    // (msi-ec's switch turned on by its key isn't Solwind's to turn off)
    if (m_spec.speed == JsonFanSpec::Speed::Full && m_pct.value(0) < 0 && m_mode.value(0) == Mode::Manual) m_mode[0] = Mode::Automatic;
    const bool modesRead = up && m_up && !m_mode.contains(Mode::Unknown);   // (just back: nothing is judged yet)
    m_temp = sysfs::readMilliCelsius(m_tempFile);

    const QList<int> takenBack = modesRead ? takenByFirmware() : QList<int>();
    for (int i : takenBack) m_pct[i] = -1;
    const bool changedNow = moved || nbfc != m_nbfc || writable != m_writable || up != m_up;
    m_nbfc = nbfc;
    m_writable = writable;
    m_up = up;
    if (m_nbfc && up && m_helperSha.isEmpty()) leaveToNbfc();
    readFans(up);
    if (const QList<int> still = modesRead && m_writable ? notTurning() : QList<int>(); !still.isEmpty()) giveUpOn(still);
    if (!takenBack.isEmpty()) {
        const QString why = m_host.t(u"The firmware took the fans back; Solwind leaves them to it"_s);
        // (one mode file: all of them went back)
        if (m_spec.sharedMode() || takenBack.size() == m_pct.size()) emit handedBack(-1, why);
        else for (int i : takenBack) emit handedBack(i, why);
    }
    emit statusRead(up);
    // The read and the control round it ran (statusRead's slots) are over: only now the helper hears from solwindd
    // again. A read or a loop that hangs sends no ping, and 15 s later the helper hands the fans back.
    if (m_helper) {
        if (m_helper->held() && up) m_helper->ping();
        else claim();
        if (restsInSleep()) askHelper();
    }
    if (changedNow) emit changed();
}

bool JsonFan::boardUnnamed() const { return sysfs::dmi(m_host.paths(), u"board_name"_s).isEmpty(); }

// (without the helper nothing would give a Clevo's fans back after a crash)
bool JsonFan::writableNow() const
{
    if (viaHelper()) return m_helper && m_helper->held();
    return m_spec.speed != JsonFanSpec::Speed::Clevo && sysfs::allWritable(m_drv.dir(), m_drv.writeFiles());
}

void JsonFan::askHelper()
{
    if (!m_askedAt) m_askedAt = now();
    m_helper->readFans(m_id, [this](const QJsonObject &a) {
        m_askedAt.reset();
        const bool before = told();
        m_told.clear();
        for (const QJsonValue &f : a.value(u"fans"_s).toArray()) m_told << FanDriver::Told{ f[u"percent"_s].toDouble(), f[u"temp"_s].toDouble() };
        if (m_told.size() != m_fans.size()) m_told.clear();
        if (!told() && !m_helper->held()) {
            m_helperCode = a.value(u"code"_s).toString();
            if (m_helperCode == u"bad-request"_s) m_helperCode = u"protocol"_s;   // (a helper before 1.6.0 doesn't know "read")
            m_helperError = a.value(u"error"_s).toString();
        }
        if (told() && !before) poll();                    // (shown now, not only at the next read)
    });
}

void JsonFan::goingToSleep(const std::function<void()> &done)
{
    m_asleep = true;
    const int sleep = ++m_sleeps;
    if (!m_helper || !m_helper->held()) return done();
    // (refused: the helper tries again each second, and logind lets the computer sleep after its 5 s)
    m_helper->release([this, sleep, done](const QJsonObject &a) {
        if (m_asleep && sleep == m_sleeps && a.value(u"automatic"_s).toBool(true)) done();
    });
    m_pct.fill(-1);
    m_writable = false;
    emit changed();
}

// The fans' stable ids: the plugin, the device the driver belongs to, the speed file (a driver without a device link: its
// hwmon name). Made from the first folder found and kept for as long as solwindd runs, also when the driver comes back as
// another hwmon<n> or another device: the core keeps a driven fan's state under its id, and a new id would leave that
// state without a fan (the fans would go back to automatic and the setting be lost)
void JsonFan::nameFans()
{
    const QString &dir = m_drv.dir();
    if (dir.isEmpty() || !m_fans.value(0).id.isEmpty()) return;
    QString device = hwmonDevice(dir);
    if (device.isEmpty()) device = m_spec.platform.isEmpty() ? u"name/"_s + m_spec.hwmonName : u"platform/"_s + m_spec.platform;
    for (int i = 0; i < m_fans.size(); ++i) m_fans[i].id = FanId::json(m_id, FanId::escaped(device), m_spec.fans[i].pwm);
}

// The fans the firmware took back by itself (only if the file says it does that on purpose): they are left to it. Only
// from a mode file read well that says "auto": a failed read or another mode (full speed) isn't taken for it.
// Not right after a speed: the fan helper may hold it for up to a second, and a curve reads "auto" while it is written.
// What was asked is taken to hold until the next read then: shown as automatic, the control would write the speed again,
// and a firmware that did take the fans would never be noticed.
QList<int> JsonFan::takenByFirmware()
{
    QList<int> out;
    if (!m_spec.firmwareTakesOver) return out;
    const bool settled = !m_speedAt || now() - *m_speedAt >= 2000;
    for (int i = 0; i < m_pct.size(); ++i) {
        if (m_pct[i] < 0 || m_mode[i] != Mode::Automatic) continue;
        if (settled) out << i;
        else m_mode[i] = Mode::Untold;
    }
    return out;
}

// What the driver really does, per fan; up: its folder is there
void JsonFan::readFans(bool up)
{
    const QList<int> run = m_drv.runsAt(m_pct);
    for (int i = 0; i < m_fans.size(); ++i) {
        Fan &f = m_fans[i];
        // (a Clevo's channel has one of its own: the hotter counts, the CPU's too for the graphics card's fan. NaN stays NaN)
        f.temp = m_told.isEmpty() ? m_temp : std::max(m_temp, m_told[i].celsius);
        // With one mode file, a fan asked to be automatic next to one with a speed runs with that one (it counts as
        // handed back)
        m_linked[i] = manual(i) && m_pct[i] < 0 && run[i] >= 0;
        f.autoControl = !manual(i) || m_linked[i];
        // (a driver that doesn't tell how fast it runs: what was asked, 0 on automatic)
        const auto speed = !up ? 0 : m_told.isEmpty() ? m_drv.speed(i) : m_told[i].percent;
        f.current = speed.value_or(manual(i) ? std::max(run[i], 0) : 0);
        // (on manual without a speed of ours: somebody else set it)
        f.target = f.autoControl || m_pct[i] < 0 ? f.current : m_pct[i];
        m_lowest[i] = m_drv.lowestPercent(i);
    }
}

// Fans that don't turn although they are asked to (the driver may not take speeds on this laptop: a board where the
// command does nothing; or the fan is stuck): back to automatic, and said
void JsonFan::giveUpOn(const QList<int> &still)
{
    QStringList named;
    for (int i : still) named << m_spec.fans[i].name;
    const QString why = m_host.t(u"%1 didn't turn for 15 s although Solwind asked for half its speed or more: back on automatic. The driver may not take speeds on this laptop, or the fan is stuck."_s)
                            .arg(named.join(u", "_s));
    std::fprintf(stderr, "solwindd: %s\n", qPrintable(why));
    // Said to the user only once it took: a hand-back that failed is tried again by the same rule, without a new notice
    // each time
    const auto gone = [this, why](int fan) {
        return [this, fan, why](bool ok, const QString &error) {
            if (ok) emit handedBack(fan, why);
            else std::fprintf(stderr, "solwindd: handing it back failed: %s\n", qPrintable(error));
        };
    };
    // (one mode file: none can be handed back alone)
    const QList<int> which = m_spec.sharedMode() || still.size() == m_pct.size() ? QList<int>{ -1 } : still;
    if (!m_helperSha.isEmpty()) {
        for (int i : which) helperChange(i, -1, gone(i));
        return;
    }
    if (which.contains(-1)) m_pct.fill(-1);
    else for (int i : still) m_pct[i] = -1;
    const QString e = apply();
    for (int i : which) gone(i)(e.isEmpty(), e);
}

// NBFC was started meanwhile: no speed is written next to it any more, not even the safety limit's 100 %. So the fans don't
// stay at the last one. (Through the fan helper: it does the same)
void JsonFan::leaveToNbfc()
{
    if (!m_drv.unsure() && std::all_of(m_pct.begin(), m_pct.end(), [](int p) { return p < 0; })) return;
    m_pct.fill(-1);
    const QStringList failed = m_drv.handBack();           // (failed: unsure() until it took, so again at the next read)
    m_mode = m_drv.modes();
    std::fprintf(stderr, "solwindd: the NBFC service runs: the fans go back to automatic%s%s\n", failed.isEmpty() ? "" : ", which failed: ",
                 qPrintable(failed.join(u", "_s)));
}

// (a driver that never tells its mode: what was asked is taken to hold)
bool JsonFan::manual(int fan) const
{
    return m_mode[fan] == Mode::Manual || (m_mode[fan] == Mode::Untold && m_drv.runsAt(m_pct)[fan] >= 0);
}

QList<int> JsonFan::notTurning()
{
    QList<int> out;
    const QList<int> run = m_drv.runsAt(m_pct);
    const qint64 t = now();
    for (int i = 0; i < m_pct.size(); ++i) {
        // By the speed it was given (never below the lowest one it takes; -1: it's on automatic), not by what the speed
        // file reads: hp-wmi works pwm<N> out from the RPM, so a fan that doesn't turn reads 0 there too
        const bool still = manual(i) && run[i] >= 0 && std::max(run[i], m_drv.lowestPercent(i)) >= FanDriver::mustTurnFrom
            // (no RPM: all that would show is a speed that didn't take)
            && (m_told.isEmpty() ? m_drv.rpm(i) == 0 : m_told[i].percent == 0);
        if (!still) { m_stillSince[i].reset(); m_stillReads[i] = 0; continue; }
        if (!m_stillSince[i] || t < *m_stillSince[i]) { m_stillSince[i] = t; m_stillReads[i] = 0; }
        ++m_stillReads[i];
        if (t - *m_stillSince[i] >= notTurningMs && m_stillReads[i] >= 3) {
            out << i;
            m_stillSince[i].reset();
            m_stillReads[i] = 0;
        }
    }
    return out;
}

QString JsonFan::blockedReason(bool withHolding) const
{
    Q_UNUSED(withHolding)
    if (m_drv.dir().isEmpty()) return m_host.t(u"The fans' driver isn't there (hwmon \"%1\")"_s).arg(m_spec.hwmonName);
    if (unread()) return viaHelper() ? helperReason() : m_host.t(u"Only Solwind's fan helper can use this driver: solwind helper install %1"_s).arg(m_id);
    if (m_nbfc) return m_host.t(u"The NBFC service is running and drives these fans too. Stop it first: sudo nbfc stop"_s);
    if (!m_writable && !m_helperSha.isEmpty()) return helperReason();
    if (!m_writable)
        return m_host.t(u"Solwind can't write the fan speed: these files of the driver need a write permission: %1"_s)
            .arg(m_drv.writeFiles().join(u", "_s));
    return QString();
}

QString JsonFan::apply()
{
    QString error;
    switch (m_drv.apply(m_pct, m_mode, m_writable, m_nbfc, &error)) {
    case FanDriver::Problem::None: return QString();
    case FanDriver::Problem::NotThere: return m_host.t(u"The fans' driver isn't there (hwmon \"%1\")"_s).arg(m_spec.hwmonName);
    case FanDriver::Problem::Nbfc:
    case FanDriver::Problem::NotWritable: return blockedReason();
    case FanDriver::Problem::WriteFailed: break;
    }
    return error;
}

void JsonFan::finish(const Done &done, const QString &error)
{
    if (done) QTimer::singleShot(0, this, [done, error] { done(error.isEmpty(), error); });
    QTimer::singleShot(0, this, &JsonFan::poll);
}

// What was refused or failed isn't kept: a later command must not carry it out
void JsonFan::change(const std::function<void()> &what, const Done &done)
{
    const QList<int> before = m_pct;
    what();
    const QString error = apply();
    if (!error.isEmpty()) {
        m_pct = before;
        // A fan apply() put back on automatic after a failed write is automatic now, not "taken back by the firmware"
        QList<int> kept = before;
        for (int i = 0; i < kept.size(); ++i) if (!manual(i)) kept[i] = -1;
        m_pct = kept;
    }
    finish(done, error);
}

void JsonFan::setPercent(int fan, int pct, Done done)
{
    if (fan < 0 || fan >= m_pct.size()) { finish(done, m_host.t(u"No such fan"_s)); return; }
    if (!m_helperSha.isEmpty()) { helperChange(fan, std::clamp(pct, 0, 100), done); return; }
    m_speedAt = now();
    change([&] { m_pct[fan] = std::clamp(pct, 0, 100); }, done);
}

void JsonFan::setAuto(int fan, Done done)
{
    if (fan >= m_pct.size()) { finish(done, m_host.t(u"No such fan"_s)); return; }
    if (!m_helperSha.isEmpty()) { helperChange(fan < 0 ? -1 : fan, -1, done); return; }
    change([&] { if (fan < 0) m_pct.fill(-1); else m_pct[fan] = -1; }, done);
}

void JsonFan::releaseAll(Done done)
{
    if (!m_helperSha.isEmpty()) {
        // Without the lease there is nothing to give back: the helper did it when the lease ended, or there never was one.
        // Only a fan found on manual after a speed of ours is said ("busy": it is another client's by now)
        if (!m_helper || !m_helper->held()) {
            const bool left = m_speedAt && m_helperCode != u"busy"_s && m_drv.sameDriver() && m_drv.modes().contains(Mode::Manual);
            finish(done, left ? blockedReason() : QString());
            return;
        }
        // (quitting: the lease ends after it, which hands everything back too)
        helperChange(-1, -1, done);
        return;
    }
    // Files that can't be written are no failure while no fan has a speed: Solwind never wrote one
    bool held = m_drv.unsure();
    for (int i = 0; i < m_pct.size(); ++i) held = held || m_pct[i] >= 0 || manual(i);
    change([&] { m_pct.fill(-1); }, held ? done : [done](bool, const QString &) { if (done) done(true, QString()); });
}

// ---------- through solwind-helper ----------

void JsonFan::claim()
{
    if (!m_helper || m_helper->held() || m_helper->claiming() || !m_spec.mayWrite(m_host.paths())) return;
    m_helper->claim(m_id, m_helperSha, [this](const QJsonObject &a) {
        const bool held = a.value(u"ok"_s).toBool();
        if (held && m_asleep) return m_helper->release();  // (asked for just before the computer sleeps)
        m_helperCode = held ? QString() : a.value(u"code"_s).toString();
        m_helperError = held ? QString() : a.value(u"error"_s).toString();
        if (held) {
            std::fprintf(stderr, "solwindd: the fan helper writes the fans of %s\n", qPrintable(m_id));
            m_pct.fill(-1);                                // (a new lease: nothing set yet)
            m_holder.clear();
        } else if (m_helperCode == u"busy"_s) {
            m_helper->status([this](const QJsonObject &s) {
                const QJsonObject l = s.value(u"lease"_s).toObject();
                m_holder = l.isEmpty() ? QString() : u"%1, uid %2"_s.arg(l.value(u"exe"_s).toString()).arg(l.value(u"uid"_s).toInteger());
                emit changed();
            });
        }
        if (held != m_writable) {
            m_writable = held;
            emit changed();
        }
    });
}

void JsonFan::helperChange(int fan, int pct, const Done &done)
{
    if (!m_helper || !m_helper->held()) { finish(done, blockedReason()); return; }
    if (pct >= 0 && m_nbfc) { finish(done, blockedReason()); return; }
    auto answered = [this, fan, pct, done](const QJsonObject &a) {
        if (!a.value(u"ok"_s).toBool()) {
            const QString code = a.value(u"code"_s).toString();
            finish(done, code == u"hot"_s ? m_host.t(u"At the temperature limit the fan helper writes only 100 %"_s)
                                          : m_host.t(u"The fan helper didn't take it: %1"_s).arg(a.value(u"error"_s).toString()));
            return;
        }
        if (fan < 0) m_pct.fill(pct);
        else m_pct[fan] = pct;
        if (pct >= 0) m_speedAt = now();
        finish(done, QString());
    };
    if (pct >= 0) m_helper->set(fan, m_spec.fans[fan].pwm, pct, answered);
    else m_helper->setAuto(fan, fan >= 0 ? m_spec.fans[fan].pwm : QString(), answered);
}

QString JsonFan::helperReason() const
{
    const QString &c = m_helperCode;
    if (c == u"no-helper"_s)
        return m_host.t(u"Solwind's fan helper isn't running: sudo systemctl enable --now solwind-helper.socket"_s);
    if (c == u"not-allowed"_s) return m_host.t(u"Solwind may not write fan speeds yet. Allow it once: solwind helper allow"_s);
    if (c == u"no-session"_s) return m_host.t(u"Fan speeds are written only from an active login session"_s);
    if (c == u"busy"_s)
        return m_holder.isEmpty() ? m_host.t(u"Another program writes the fans now"_s)
                                  : m_host.t(u"Another program writes the fans now (%1)"_s).arg(m_holder);
    if (c == u"stale-plugin"_s) return m_host.t(u"%1 changed since Solwind started: restart it (solwind restart)"_s).arg(m_id);
    if (c == u"no-driver"_s)
        return m_host.t(u"The fan helper doesn't see the driver, which was loaded after it: sudo systemctl restart solwind-helper"_s);
    if (c == u"protocol"_s)
        return m_host.t(u"The fan helper is another Solwind version's: sudo systemctl restart solwind-helper"_s);
    if (c == u"disconnected"_s || c == u"no-lease"_s) return m_host.t(u"The connection to the fan helper closed; Solwind connects again"_s);
    if (c.isEmpty()) return m_host.t(u"Waiting for the fan helper"_s);
    return m_host.t(u"The fan helper doesn't write the fans of %1: %2"_s).arg(m_id, m_helperError.isEmpty() ? c : m_helperError);
}

QStringList JsonFan::handBackCommand() const
{
    // (a plugin that may not write never takes the fans over: nothing to give back; the helper's own hands them back
    // itself, also when solwindd dies)
    if (!m_spec.mayWrite(m_host.paths()) || !m_helperSha.isEmpty()) return {};
    return m_drv.handBackCommand();
}
