#include "FansApi.h"

#include "ClientHints.h"

#include "core/FanController.h"
#include "core/FanState.h"
#include "core/History.h"
#include "core/I18n.h"
#include "core/JsonFan.h"
#include "core/Sensors.h"
#include "plugins/FanPlugin.h"
#include "plugins/FanService.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace {

// A number from a client (any D-Bus integer or double type; not a bool, not a string)
std::optional<double> number(const QVariant &v)
{
    switch (v.metaType().id()) {
    case QMetaType::Int: case QMetaType::UInt: case QMetaType::LongLong: case QMetaType::ULongLong:
    case QMetaType::Short: case QMetaType::UShort: case QMetaType::UChar: case QMetaType::Double:
        return v.toDouble();
    default: return std::nullopt;
    }
}
std::optional<int> wholeNumber(const QVariant &v, int lo, int hi)
{
    const auto n = number(v);
    if (!n || !std::isfinite(*n) || *n != std::floor(*n) || *n < lo || *n > hi) return std::nullopt;
    return int(*n);
}

// The curve's points as maps, from aa{sv}, av of a{sv}, or (in-process) a list of maps
std::optional<QList<QVariantMap>> pointMaps(const QVariant &v)
{
    if (v.canConvert<QDBusArgument>() && v.metaType() == QMetaType::fromType<QDBusArgument>()) {
        const QDBusArgument a = v.value<QDBusArgument>();
        if (a.currentSignature() == u"aa{sv}"_s) return qdbus_cast<QList<QVariantMap>>(a);
        if (a.currentSignature() == u"av"_s) {
            QList<QVariantMap> out;
            for (const QVariant &x : qdbus_cast<QVariantList>(a)) {
                if (x.metaType() == QMetaType::fromType<QDBusArgument>() && x.value<QDBusArgument>().currentSignature() == u"a{sv}"_s)
                    out << qdbus_cast<QVariantMap>(x.value<QDBusArgument>());
                else if (x.metaType().id() == QMetaType::QVariantMap) out << x.toMap();
                else return std::nullopt;
            }
            return out;
        }
        return std::nullopt;
    }
    if (v.metaType() == QMetaType::fromType<VariantMapList>()) return v.value<VariantMapList>();
    if (v.metaType().id() == QMetaType::QVariantList) {
        QList<QVariantMap> out;
        for (const QVariant &x : v.toList()) {
            if (x.metaType().id() != QMetaType::QVariantMap) return std::nullopt;
            out << x.toMap();
        }
        return out;
    }
    return std::nullopt;
}
} // namespace

FansApi::FansApi(FanPlugin &fan, const QString &pluginId, const Sensors &sensors, const SampleHistory &history, FanController &control,
                 FanState &state, const I18n &i18n, Settings &settings, ClientHints &clients, QObject *parent)
    : QObject(parent), m_fan(fan), m_pluginId(pluginId), m_sensors(sensors), m_history(history), m_control(control), m_state(state),
      m_i18n(i18n), m_settings(settings), m_clients(clients)
{
}

// ---------- reading ----------

FanService *FansApi::svc() const { return m_fan.service(); }
bool FansApi::hasService() const { return svc() != nullptr; }
bool FansApi::canSetSpeeds() const { return m_fan.canSetSpeeds(); }

QString FansApi::trust() const
{
    if (m_pluginId.isEmpty()) return QString();
    switch (m_fan.trust()) {
    case FanPlugin::Trust::WriteTested: return u"writeTested"_s;
    case FanPlugin::Trust::Untested: return m_control.testing() ? u"testing"_s : u"untested"_s;
    case FanPlugin::Trust::ReadOnly: break;
    }
    return u"readOnly"_s;
}

// A plugin that doesn't write: a change would be taken and saved but never reach the fans, so it is refused, saying
// why. (No fan plugin at all: blockedReason says that, later.)
bool FansApi::writeRefused()
{
    if (m_pluginId.isEmpty() || m_control.canWrite()) return false;
    return refusedNow();
}

bool FansApi::speedsRefused(int mode)
{
    if (mode == 0 || m_fan.canSetSpeeds()) return false;
    failed(m_i18n.t(u"This fan driver can only do automatic and max fan"_s), QString(DBusUtil::codeUnsupported));
    return true;
}
bool FansApi::noService()
{
    if (svc()) return false;
    // (without a fan plugin that is the reason, as WriteBlocked says)
    failed(m_i18n.t(u"This fan plugin has no service to control"_s),
           m_pluginId.isEmpty() ? blocked().code : QString(DBusUtil::codeUnsupported));
    return true;
}

bool FansApi::running() const { return m_fan.running(); }
WriteBlock FansApi::blocked() const
{
    const WriteBlock b = ::writeBlocked(m_fan, m_control, m_i18n, m_pluginId);
    if (b.code.isEmpty() && !m_state.restored()) return { u"starting"_s, m_state.notReadYet(), {}, {} };
    return b;
}
QVariantMap FansApi::writeBlocked() const { return blocked().map(); }
// What WriteBlocked says is what a change gets
bool FansApi::refusedNow()
{
    const WriteBlock b = blocked();
    if (b.code.isEmpty()) return false;
    failed(b.reason, b.code);
    return true;
}
bool FansApi::readOnly() const { return m_fan.readOnly(); }
double FansApi::temp() const { return m_fan.temp(); }

namespace {
QString word(FanController::Doing d)
{
    switch (d) {
    case FanController::Doing::Fixed: return u"fixed"_s;
    case FanController::Doing::Curve: return u"curve"_s;
    case FanController::Doing::Boost: return u"boost"_s;
    case FanController::Doing::Safety: return u"safety"_s;
    case FanController::Doing::Auto: break;
    }
    return u"auto"_s;
}
}

VariantMapList FansApi::fans() const
{
    VariantMapList out;
    const auto &fans = m_fan.fans();
    const auto *json = qobject_cast<const JsonFan *>(&m_fan);
    for (int i = 0; i < fans.size(); ++i) {
        const FanPlugin::Fan &f = fans[i];
        const bool linked = json && json->linked(i);
        // The file the plugin names; one that names none: the first fan driver's, if it has as many fans (not for a Clevo, whose
        // driver is no hwmon one: that would be another driver's)
        const QString rpmFile = json ? json->rpmFile(i) : QString();
        const double rpm = rpmFile.isEmpty() && !(json && json->hwmonName() == u"tuxedo_io") ? m_sensors.state().rpm(i, int(fans.size()))
                                             : m_sensors.state().rpm(json->hwmonName(), rpmFile);
        const auto doing = m_control.doing(i);
        out.append({ { u"id"_s, m_control.fanId(i) }, { u"name"_s, f.name }, { u"temp"_s, f.temp }, { u"auto"_s, f.autoControl },
                     { u"critical"_s, f.critical }, { u"current"_s, f.current }, { u"target"_s, f.target },
                     { u"rpm"_s, rpm },
                     { u"follows"_s, m_control.follows(i) }, { u"linked"_s, linked },
                     { u"state"_s, linked && doing == FanController::Doing::Auto ? u"linked"_s : word(doing) },
                     { u"setting"_s, m_state.restored() && i < m_state.fanSt().size() ? stMap(m_state.settingOf(i)) : QVariantMap() },
                     { u"followsTemp"_s, m_control.followsTemp(i) }, { u"min"_s, json ? json->minPercent(i) : 0 } });
    }
    return out;
}

QString FansApi::configId() const { return m_fan.configId(); }
QString FansApi::fileConfigId() const { return svc() ? svc()->fileConfigId() : QString(); }
bool FansApi::noConfig() const { return svc() && svc()->noConfig(); }
bool FansApi::configPending() const { return svc() && svc()->configPending(); }
bool FansApi::bootEnabled() const { return svc() && svc()->bootEnabled(); }
QStringList FansApi::configs() const { return svc() ? svc()->configs() : QStringList(); }

QVariantMap FansApi::configList() const { return svc() ? svc()->configList() : QVariantMap(); }

VariantMapList FansApi::configCurves() const
{
    VariantMapList out;
    if (!svc()) return out;
    for (const auto &c : svc()->configCurves()) {
        if (!c) { out.append(QVariantMap()); continue; }
        VariantMapList pts;
        for (const FanService::CurvePoint &p : c->points) pts.append({ { u"t"_s, p.t }, { u"s"_s, p.s } });
        out.append({ { u"points"_s, QVariant::fromValue(pts) }, { u"hyst"_s, c->hyst } });
    }
    return out;
}

QStringList FansApi::recommended() const { return svc() ? svc()->recommended() : QStringList(); }

QVariantMap FansApi::stMap(const FanSt &st)
{
    VariantMapList pts;
    for (const CurvePoint &p : st.curve) pts.append({ { u"t"_s, p.t }, { u"s"_s, p.s } });
    return { { u"mode"_s, st.mode }, { u"fixed"_s, st.fixed }, { u"curve"_s, QVariant::fromValue(pts) },
             { u"smooth"_s, st.smooth }, { u"src"_s, st.src }, { u"hyst"_s, st.hyst } };
}

VariantMapList FansApi::fanSettings() const
{
    VariantMapList out;
    // (no "id" here: clients send these back to SetFan as they are, and SetFan refuses fields it doesn't know)
    for (const FanSt &st : m_state.fanSt()) out.append(stMap(st));
    return out;
}

QVariantMap FansApi::global() const { return stMap(m_state.globalSt()); }
bool FansApi::globalOn() const { return m_state.globalOn(); }
bool FansApi::restored() const { return m_state.restored(); }

VariantMapList FansApi::profiles() const
{
    VariantMapList out;
    for (const FanState::ProfileEntry &p : m_state.allProfiles())
        out.append({ { u"name"_s, p.name }, { u"label"_s, m_state.displayName(p) }, { u"builtin"_s, p.builtin },
                     { u"icon"_s, p.builtin ? p.icon : u"tune"_s } });
    return out;
}

QString FansApi::activeProfile() const { return m_state.activeId(); }
QStringList FansApi::reservedNames() const { return m_state.reservedNames(); }
qlonglong FansApi::boostUntil() const { return m_control.boostUntil(); }
QString FansApi::boostBlocked() const { return m_control.boostBlocked(); }
double FansApi::safety() const { return m_control.safety(); }

QList<int> FansApi::safetyHeld() const
{
    QList<int> out;
    for (int i = 0; i < m_fan.fans().size(); ++i) if (m_control.hot(i)) out << i;
    return out;
}

bool FansApi::controlling() const { return m_control.controlling(); }
bool FansApi::holding() const { return m_fan.holding(); }
bool FansApi::adminBusy() const { return svc() && svc()->adminBusy(); }
QString FansApi::message() const { return svc() ? svc()->message() : QString(); }
bool FansApi::messageError() const { return svc() && svc()->messageError(); }

QVariantMap FansApi::sampleMap(qint64 t, double cpu, double gpu, double fan)
{
    return { { u"t"_s, t }, { u"cpu"_s, cpu }, { u"gpu"_s, gpu }, { u"fan"_s, fan } };
}

// ---------- checking what clients send ----------

std::optional<FanSt> FansApi::stFromClient(const QVariantMap &m, QString *why, const FanSt &from)
{
    auto fail = [&](const QString &w) { if (why) *why = w; return std::nullopt; };
    FanSt st = from;
    for (auto it = m.begin(); it != m.end(); ++it) {
        const QString &k = it.key();
        const QVariant &v = it.value();
        if (k == u"mode"_s) {
            const auto n = wholeNumber(v, 0, 2);
            if (!n) return fail(u"mode must be 0 (auto), 1 (fixed) or 2 (curve)"_s);
            st.mode = *n;
        } else if (k == u"fixed"_s) {
            const auto n = number(v);
            if (!n || !std::isfinite(*n) || *n < 0 || *n > 1) return fail(u"fixed must be a number from 0 to 1"_s);
            st.fixed = *n;
        } else if (k == u"curve"_s) {
            const auto pts = pointMaps(v);
            if (!pts) return fail(u"curve must be a list of {t, s}"_s);
            if (pts->size() < 2 || pts->size() > 12) return fail(u"a curve has 2 to 12 points"_s);
            QList<CurvePoint> curve;
            for (const QVariantMap &p : *pts) {
                if (p.size() != 2 || !p.contains(u"t"_s) || !p.contains(u"s"_s)) return fail(u"a curve point is {t, s}"_s);
                const auto t = wholeNumber(p.value(u"t"_s), 30, 100), s = wholeNumber(p.value(u"s"_s), 0, 100);
                if (!t) return fail(u"a curve point's t is a whole °C from 30 to 100"_s);
                if (!s) return fail(u"a curve point's s is a whole % from 0 to 100"_s);
                if (!curve.isEmpty() && *t <= curve.last().t) return fail(u"curve points rise in temperature, at least 1 °C apart"_s);
                curve.append({ *t, *s });
            }
            st.curve = curve;
        } else if (k == u"smooth"_s) {
            if (v.metaType().id() != QMetaType::Bool) return fail(u"smooth must be true or false"_s);
            st.smooth = v.toBool();
        } else if (k == u"src"_s) {
            const QString s = v.metaType().id() == QMetaType::QString ? v.toString() : QString();
            if (s != u"cpu"_s && s != u"gpu"_s && s != u"max"_s) return fail(u"src must be cpu, gpu or max"_s);
            st.src = s;
        } else if (k == u"hyst"_s) {
            const auto n = wholeNumber(v, 0, 10);
            if (!n) return fail(u"hyst must be a whole °C from 0 to 10"_s);
            st.hyst = *n;
        } else {
            return fail(u"unknown field: "_s + k);
        }
    }
    return st;
}

// Changes are refused once quitting has begun: nothing would be written any more, and a client must not be told it's
// done
bool FansApi::changeRefused()
{
    if (!m_control.quitting()) return false;
    refusedNow();                             // "quitting" (without a fan plugin: that, as WriteBlocked says)
    return true;
}
void FansApi::usage(const QString &msg) { if (calledFromDBus()) sendErrorReply(QString(DBusUtil::errUsage), msg); }
void FansApi::failed(const QString &msg, const QString &code) { m_clients.refuse(*this, msg, code); }

// ---------- methods ----------

bool FansApi::Recommend(QStringList &)
{
    // Answered when nbfc config -r has finished. It waits in the command queue behind the other nbfc commands (each
    // limited to 15 s), so a client should allow more than D-Bus's default 25 s.
    if (!calledFromDBus()) return false;
    setDelayedReply(true);
    const QDBusMessage msg = QDBusContext::message();
    QDBusConnection conn = connection();
    if (!svc()) { conn.send(msg.createReply(QVariantList{ false, QStringList() })); return false; }
    svc()->recommend([msg, conn](bool ok, const QStringList &found) mutable {
        conn.send(msg.createReply(QVariantList{ ok, found }));
    });
    return false;
}

VariantMapList FansApi::History() const
{
    VariantMapList out;
    for (const auto &s : m_history.samples()) out.append(sampleMap(s.t, s.cpu, s.gpu, s.fan));
    return out;
}

QString FansApi::StatusText() const { return m_state.statusText(); }
QString FansApi::ProfileList() const { return m_state.profileList(); }

// (the terminal's texts: solwind profile, solwind boost)
QString FansApi::CurrentProfile() const
{
    const QString n = m_state.activeName();
    return n.isEmpty() ? m_i18n.t(u"custom settings"_s) : n;
}

QString FansApi::BoostStatus() const
{
    const qint64 until = m_control.boostUntil();
    if (until == 0) return m_i18n.t(u"Max fan off"_s);
    if (until < 0) return m_i18n.t(u"Max fan on (until turned off)"_s);
    // Math.max(1, Math.ceil((boostUntil - Date.now()) / 60000))
    const double left = std::max(1.0, std::ceil(double(until - m_control.now()) / 60000));
    return m_i18n.t(u"Max fan on (%1 min)"_s).arg(qint64(left));
}

std::optional<FanSt> FansApi::accepted(const QVariantMap &raw, const FanSt &from)
{
    if (changeRefused() || writeRefused()) return std::nullopt;
    QString why;
    const auto st = stFromClient(raw, &why, from);
    if (!st) usage(why);
    else if (!speedsRefused(st->mode) && !refusedNow()) return st;
    return std::nullopt;
}

void FansApi::SetFan(int fan, const QVariantMap &raw)
{
    const auto st = accepted(raw);
    if (!st) return;
    if (fan < 0 || fan >= m_state.fanSt().size()) return usage(u"no fan %1"_s.arg(fan));
    m_state.setFan(fan, *st);
}

void FansApi::SetFanById(const QString &id, const QVariantMap &raw)
{
    const int fan = m_control.fanIndex(id);
    if (fan < 0) {
        if (changeRefused()) return;
        return usage(u"no fan %1"_s.arg(id));
    }
    SetFan(fan, raw);
}

void FansApi::ChangeFan(const QString &id, const QVariantMap &changes)
{
    const int fan = m_control.fanIndex(id);
    const bool known = fan >= 0 && fan < m_state.fanSt().size();
    const auto st = accepted(changes, known ? m_state.settingOf(fan) : FanState::autoSt());
    if (!st) return;
    if (!known) return usage(u"no fan %1"_s.arg(id));
    if (changes.isEmpty()) return usage(u"nothing to change was given"_s);
    m_state.changeFan(fan, *st);
}

void FansApi::ChangeAllFans(const QVariantMap &changes)
{
    const auto st = accepted(changes, m_state.globalSt());
    if (!st) return;
    if (changes.isEmpty()) return usage(u"nothing to change was given"_s);
    m_state.changeAll(*st);
}

void FansApi::SetGlobal(const QVariantMap &raw)
{
    if (const auto st = accepted(raw)) m_state.setGlobal(*st);
}

void FansApi::SetGlobalOn(bool on)
{
    if (changeRefused() || refusedNow()) return;
    m_state.setGlobalOn(on);
}

QString FansApi::ApplyProfile(const QString &name, bool notify)
{
    if (changeRefused() || writeRefused()) return QString();
    if (!m_state.isAutoProfile(name) && speedsRefused(1)) return QString();
    const FanState::Result r = m_state.applyByName(name, notify);
    if (r.usage) { usage(r.text); return QString(); }
    if (!r.ok) {
        // (applyByName refuses for what WriteBlocked says too: the fans not read yet, the driver's blockedReason)
        if (!refusedNow()) failed(r.text, QString(DBusUtil::codeBusy));
        return QString();
    }
    return r.text;
}

void FansApi::SaveProfile(const QString &name)
{
    if (changeRefused()) return;
    if (!m_state.restored()) return failed(m_state.notReadYet(), blocked().code);   // ("starting", or why it can't be read)
    if (const QString why = m_state.saveProfile(name); !why.isEmpty()) usage(why);
}

void FansApi::RemoveProfile(const QString &name)
{
    if (changeRefused()) return;
    if (const QString why = m_state.removeProfile(name); !why.isEmpty()) usage(why);
}

void FansApi::SetBoost(qlonglong minutes)
{
    if (changeRefused() || writeRefused()) return;
    // (at most a year: minutes * 60000 stays far inside a 64-bit time)
    if (minutes > 525600 || minutes < -525600) return usage(u"minutes: -525600..525600"_s);
    if (m_control.setBoost(minutes)) return;
    // (WriteBlocked has nothing against it: only a service action that is still running)
    const QString code = blocked().code;
    failed(m_control.boostBlocked(), code.isEmpty() ? QString(DBusUtil::codeBusy) : code);
}

void FansApi::SetSafety(int celsius)
{
    if (changeRefused()) return;
    if (celsius < Settings::safetyMin || celsius > Settings::safetyMax)
        return usage(u"the safety limit is %1..%2 °C"_s.arg(Settings::safetyMin).arg(Settings::safetyMax));
    m_control.setSafety(celsius);                          // used from the next status read on
    m_settings.setSafety(celsius);
}

void FansApi::StartService() { if (!changeRefused() && !noService()) svc()->startService(); }
void FansApi::StopService() { if (!changeRefused() && !noService()) svc()->stopService(); }
void FansApi::RestartService() { if (!changeRefused() && !noService()) svc()->restartService(m_fan.readOnly()); }
void FansApi::SetReadOnly(bool on) { if (!changeRefused() && !noService()) svc()->setReadOnly(on); }
void FansApi::SetBoot(bool on) { if (!changeRefused() && !noService()) svc()->setBoot(on); }

void FansApi::ApplyConfig(const QString &name)
{
    if (changeRefused() || noService()) return;
    if (name.isEmpty()) return usage(u"no config name"_s);
    if (name == m_fan.configId()) return;                 // already the one
    // Only one of the listed configs: `nbfc config -s` also takes a file path,
    // and a config decides what NBFC writes to the embedded controller
    if (!configs().contains(name)) return usage(u"not a known config: %1"_s.arg(name));
    svc()->applyConfig(name);
}
