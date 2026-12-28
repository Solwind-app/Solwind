#include "NbfcPlugin.h"

#include "core/JsCompat.h"
#include "fan/Clock.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>

using namespace Qt::StringLiterals;

NbfcPlugin::NbfcPlugin(const PluginHost &host, QObject *parent)
    : FanPlugin(parent), m_paths(host.paths()), m_host(host), m_mon(host.paths())
{
    now = &Clock::awakeMs;
    m_mon.lostHeld = [this] { return m_quitting || quiet(); };
    connect(&m_mon, &NbfcMonitor::statusRead, this, [this](bool ok) { syncFans(); emit statusRead(ok); });
    connect(&m_mon, &NbfcMonitor::changed, this, [this] { syncFans(); emit changed(); });
    connect(&m_mon, &NbfcMonitor::configIdChanged, this, &FanPlugin::configIdChanged);
    connect(&m_mon, &NbfcMonitor::serviceLost, this, &FanPlugin::serviceLost);
}

void NbfcPlugin::syncFans()
{
    QList<Fan> fans;
    for (const Nbfc::FanStatus &f : m_mon.fans())
        fans.append({ f.name, f.temp, f.autoControl, f.critical, f.current, f.target });
    m_fans = fans;
}

// While an admin action runs and for a few seconds after it, NBFC may stop and start: that is not reported as
// "stopped unexpectedly" or "could not set the speed". A clock jump back doesn't stretch it.
bool NbfcPlugin::quiet() const
{
    const qint64 left = m_adminQuietUntil - now();
    return adminBusy() || (left > 0 && left <= 5000);
}

QString NbfcPlugin::blockedReason(bool withHolding) const
{
    if (!running()) return m_host.t(u"The NBFC service is not running"_s);
    if (readOnly()) return m_host.t(u"NBFC is in read-only mode, fan speeds can't be written"_s);
    if (withHolding && holding()) return m_host.t(u"Waiting for the NBFC service action to finish"_s);
    return QString();
}

// ---------- speed commands ----------

// nbfc set <args>, queued under the key; done gets the first line of what it said if it failed
void NbfcPlugin::set(const QString &key, const QStringList &args, const Done &done)
{
    m_mon.queue().enqueue(key, QStringList{ u"nbfc"_s, u"set"_s } + args, [done](int code, const QByteArray &out, const QByteArray &err) {
        if (done) done(code == 0, code == 0 ? QString() : Nbfc::firstLine(QString::fromUtf8(err.isEmpty() ? out : err)));
    });
}

void NbfcPlugin::setPercent(int fan, int pct, Done done)
{
    set(u"spd:%1"_s.arg(fan), { u"-f"_s, QString::number(fan), u"-s"_s, QString::number(pct) }, done);
}

void NbfcPlugin::setAuto(int fan, Done done)
{
    if (fan < 0) set(u"auto:all"_s, { u"-a"_s }, done);
    else set(u"auto:%1"_s.arg(fan), { u"-f"_s, QString::number(fan), u"-a"_s }, done);
}

void NbfcPlugin::releaseAll(Done done)
{
    // Key "": never replaced by a later command, runs after the speed commands already waiting
    set(QString(), { u"-a"_s }, done);
}

void NbfcPlugin::willRestoreFixedSpeeds(std::function<void(bool)> done)
{
    // NBFC saved its targets when it stopped and sets them again at its next start (/var/lib/nbfc/state.json):
    // (JSON.parse(out).TargetFanSpeeds || []).some(v => Number(v) >= 0); unreadable -> false
    QFile f(m_paths.nbfc(u"/var/lib/nbfc/state.json"_s));
    bool fixed = false;
    if (f.open(QIODevice::ReadOnly)) {
        const auto v = js::parseJson(f.read(1 << 20));
        if (v && !v->isNull()) {                          // null.TargetFanSpeeds threw: false
            const QJsonValue t = v->isObject() ? v->toObject().value(u"TargetFanSpeeds"_s) : QJsonValue();
            if (t.isArray())
                for (const QJsonValue &x : t.toArray()) if (js::number(x) >= 0) { fixed = true; break; }
        }
    }
    QTimer::singleShot(0, this, [done, fixed] { done(fixed); });
}

// ---------- admin actions ----------

void NbfcPlugin::setMessage(const QString &text, bool error)
{
    if (m_message == text && m_messageError == error) return;
    m_message = text;
    m_messageError = error;
    emit changed();
}

void NbfcPlugin::pumpAdmin()
{
    if (m_admin.busy() || m_adminQueue.isEmpty()) return;
    AdminJob j = m_adminQueue.takeFirst();
    m_admin.go(j.cmd, [this, done = std::move(j.done)](int code, const QByteArray &out, const QByteArray &err) {
        if (done) done(code, out, err);
        QTimer::singleShot(0, this, &NbfcPlugin::pumpAdmin);
    });
}

// Whether systemd knows nbfc_service, and whether the NBFC that runs is its (asked again each time: NBFC may have been
// installed, or started another way, a moment ago). Only its unit runs `nbfc reset-ec` after a crash
void NbfcPlugin::withUnit(std::function<void(Unit)> then)
{
    m_adminQueue.append({ { u"systemctl"_s, u"show"_s, u"-p"_s, u"LoadState,ActiveState"_s, u"nbfc_service"_s },
                          [then](int, const QByteArray &out, const QByteArray &) {
        const QList<QByteArray> lines = out.split('\n');      // (no systemd: nothing)
        then({ lines.contains("LoadState=loaded"),
               !out.isEmpty() && !lines.contains("ActiveState=inactive") && !lines.contains("ActiveState=failed") });
    } });
    emit changed();                                        // (busy)
    pumpAdmin();
}

void NbfcPlugin::sudo(const QStringList &args, const QString &label, std::function<void(int)> then)
{
    setMessage(label, false);
    m_adminQueue.append({ QStringList{ u"pkexec"_s } + args, [this, then](int code, const QByteArray &out, const QByteArray &err) {
        m_adminQuietUntil = now() + 5000;
        if (code == 0) setMessage(QString(), false);
        else setMessage(m_host.t(u"Failed: %1"_s).arg(Nbfc::firstLine(QString::fromUtf8(err.isEmpty() ? out : err)) + u" ("_s
                                                        + m_host.t(u"code %1"_s).arg(code) + u")"_s), true);
        if (then) then(code);
        m_mon.pollNow();
        emit changed();
    } });
    emit changed();                                        // (busy)
    pumpAdmin();
}

void NbfcPlugin::handBackThen(std::function<QStringList(Unit)> command, std::function<void(int, Unit)> then)
{
    ++m_holds;
    emit changed();
    auto act = [this, command, then] {
        withUnit([this, command, then](Unit unit) {
            sudo(command(unit), m_host.t(u"Waiting for admin permission…"_s), [this, then, unit](int code) {
                --m_holds;
                if (then) then(code, unit);
                emit changed();
            });
        });
    };
    // Always, also when the last read shows them on auto: a speed may still be on its way, and in read-only mode NBFC
    // keeps and saves the targets too. Key "" runs after the speed commands already waiting.
    if (running()) releaseAll([act](bool, const QString &) { act(); });
    else act();
}

void NbfcPlugin::startService()
{
    m_mon.clearLost();
    withUnit([this, ro = readOnly()](Unit unit) {
        // (its unit can't start it read-only; it writes nothing then, so nothing is left behind by a crash)
        const QStringList args = ro ? QStringList{ u"nbfc"_s, u"start"_s, u"-r"_s }
                          : unit.there ? QStringList{ u"systemctl"_s, u"start"_s, u"nbfc_service"_s } : QStringList{ u"nbfc"_s, u"start"_s };
        sudo(args, m_host.t(u"Waiting for admin permission…"_s), [this, ro, unit](int code) { sayUnguarded(code, ro, unit); });
    });
}

void NbfcPlugin::stopService()
{
    handBackThen([](Unit unit) {
        return unit.runs ? QStringList{ u"systemctl"_s, u"stop"_s, u"nbfc_service"_s } : QStringList{ u"nbfc"_s, u"stop"_s };
    }, [this](int code, Unit) { if (code == 0) m_mon.setUserStopped(); });
}

// Into its unit, also where NBFC was started past it before. Never `nbfc restart` where systemd runs it: the new one would be
// outside the unit, and the unit, whose NBFC ended, would stop it and reset the EC under it
QString NbfcPlugin::restartScript(bool ro, Unit unit) const
{
    if (ro) return unit.runs ? u"systemctl stop nbfc_service && nbfc start -r"_s : u"nbfc restart -r"_s;
    if (!unit.there) return u"nbfc restart"_s;
    return unit.runs || !running() ? u"systemctl restart nbfc_service"_s : u"nbfc stop && systemctl start nbfc_service"_s;
}

void NbfcPlugin::restartService(bool ro)
{
    withUnit([this, ro](Unit unit) {
        const QString script = restartScript(ro, unit);
        sudo(script.contains(u'&') ? QStringList{ u"sh"_s, u"-c"_s, script } : script.split(u' '), m_host.t(u"Waiting for admin permission…"_s),
             [this, ro, unit](int code) { sayUnguarded(code, ro, unit); });
    });
}

// NBFC runs and nothing would look after the fans if it crashed: said, where nothing can be done about it
void NbfcPlugin::sayUnguarded(int code, bool ro, Unit unit)
{
    if (code == 0 && !ro && !unit.there)
        setMessage(m_host.t(u"NBFC runs, but not as a systemd service (there is no nbfc_service here): if it crashes, the fans stay at their last speed until it is started again."_s), false);
}

void NbfcPlugin::setReadOnly(bool on)
{
    const bool was = running();
    m_mon.setReadOnlyWanted(on);
    if (was) restartService(on);
}

void NbfcPlugin::setBoot(bool on)
{
    sudo({ u"systemctl"_s, on ? u"enable"_s : u"disable"_s, u"nbfc_service"_s }, m_host.t(u"Waiting for admin permission…"_s),
         [this](int) { m_mon.refreshBoot(); });
}

void NbfcPlugin::applyConfig(const QString &name)
{
    // The name goes in as a positional parameter of the shell, never into the script text
    const bool ro = readOnly();
    handBackThen([this, name, ro](Unit unit) {
        // Its unit stopped first: after each stop that runs `nbfc reset-ec`, which goes by the config chosen at that moment
        // (nbfc-linux 1.3.0, cmd_reset_ec.c). A name it doesn't take: started again with the one before
        const QString script = unit.runs ? u"systemctl stop nbfc_service && { nbfc config -s \"$1\"; r=$?; %1 && exit $r; }"_s
                                               .arg(ro ? u"nbfc start -r"_s : u"systemctl start nbfc_service"_s)
                                         : u"nbfc config -s \"$1\" && "_s + restartScript(ro, unit);
        return QStringList{ u"sh"_s, u"-c"_s, script, u"sh"_s, name };
    }, [this, ro](int code, Unit unit) { sayUnguarded(code, ro, unit); });
}

void NbfcPlugin::recommend(std::function<void(bool, const QStringList &)> done)
{
    m_mon.recommend([this, done](bool ok, const QStringList &found) {
        if (ok && found.isEmpty()) setMessage(m_host.t(u"No recommendation found"_s), false);
        // (nbfc config -r warns in a terminal only: names compared loosely, and a wrong config can write to the battery's
        // registers)
        else if (ok) setMessage(m_host.t(u"These configs only have a name like your laptop's. One for another laptop can do damage: try it in read-only mode first."_s), false);
        if (done) done(ok, found);
    });
}

QVariantMap NbfcPlugin::configList() const
{
    return { { u"dirs"_s, m_mon.configDirsUsed() }, { u"fromDirs"_s, int(m_mon.configsFromDirs().size()) },
             { u"fromCli"_s, int(m_mon.configsFromCli().size()) }, { u"cliCode"_s, m_mon.cliListCode() },
             { u"cliLine"_s, m_mon.cliListLine() } };
}

QList<std::optional<FanService::Curve>> NbfcPlugin::configCurves() const
{
    QList<std::optional<Curve>> out;
    for (const auto &c : m_mon.configCurves()) {
        if (!c) { out << std::nullopt; continue; }
        Curve x;
        x.hyst = c->hyst;
        for (const Nbfc::CurvePoint &p : c->points) x.points << CurvePoint{ p.t, p.s };
        out << x;
    }
    return out;
}
