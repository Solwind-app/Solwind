#include "FanController.h"

#include "FanId.h"
#include "I18n.h"
#include "fan/Clock.h"
#include "fan/Temperature.h"

#include <QDateTime>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace Qt::StringLiterals;

namespace {
constexpr double NaN = std::numeric_limits<double>::quiet_NaN();
}

FanController::FanController(FanPlugin &plugin, const I18n &i18n, QObject *parent)
    : QObject(parent), m_plugin(plugin), m_i18n(i18n)
{
    awake = &Clock::awakeMs;
    withSleep = &Clock::withSleepMs;
    now = [] { return QDateTime::currentMSecsSinceEpoch(); };
    cpuTemp = gpuTemp = [] { return NaN; };
    // The firmware, or the plugin, gave fans back on purpose (a power profile change, a fan that doesn't turn): max
    // fan ends, or the next round would write 100 % to them again and again. After the read that said so (not inside
    // it), each fan back to its own setting.
    connect(&m_plugin, &FanPlugin::handedBack, this, [this] {
        if (!boosting()) return;
        QTimer::singleShot(0, this, [this] {
            if (!boosting()) return;
            std::fprintf(stderr, "solwindd: max fan off: the fans were handed back\n");
            setBoost(0);
        });
    });
}

// Writing only through a plugin trusted to write; a ReadOnly / Untested plugin gets no command, but an Untested one
// being tested on this laptop does
bool FanController::trusted() const
{
    return m_plugin.trust() == FanPlugin::Trust::WriteTested || (m_testing && m_plugin.trust() == FanPlugin::Trust::Untested);
}

bool FanController::canWrite() const { return trusted() && idProblem().isEmpty(); }

QString FanController::idProblem() const
{
    QStringList ids;
    for (const FanPlugin::Fan &f : m_plugin.fans()) if (!f.id.isEmpty()) ids << f.id;
    if (ids.isEmpty()) return QString();
    if (ids.size() != m_plugin.fans().size()) return u"some fans have an id and some don't"_s;
    return FanId::checkAll(ids);
}

bool FanController::hasTargets() const
{
    return std::any_of(m_fans.cbegin(), m_fans.cend(), [](const FanRuntime &r) { return r.target.has_value(); });
}

QString FanController::keyOf(int fan) const
{
    // (a list whose ids can't be used is keyed by position as a whole, never half and half)
    const auto &f = m_plugin.fans();
    return fan >= 0 && fan < f.size() && !f[fan].id.isEmpty() && m_idProblem.isEmpty() ? f[fan].id : FanId::positional(fan);
}

// The ids became unusable while Solwind drove fans (one given twice, ...): the state kept by id has no fan to go with
// any more, and nothing could be written to the right fan, so every fan goes back to automatic at once. (When they
// are usable again, the settings kept by id apply again.)
void FanController::refreshIds()
{
    const QString why = idProblem();
    if (why == m_idProblem) return;
    const bool broke = m_idProblem.isEmpty();
    m_idProblem = why;
    if (!broke) {
        // (what was kept by position while they weren't goes: the state kept by id is what counts again)
        for (auto it = m_fans.begin(); it != m_fans.end();) it = FanId::position(it.key()) ? m_fans.erase(it) : std::next(it);
        std::fprintf(stderr, "solwindd: the fan plugin's fan ids are usable again\n");
        emit changed();
        return;
    }
    std::fprintf(stderr, "solwindd: the fan plugin's fan ids can't be used (%s): only reads, and the fans go back to "
                         "automatic\n", qPrintable(why));
    const bool owned = boosting() || std::any_of(m_fans.cbegin(), m_fans.cend(), [](const FanRuntime &r) {
        return r.target.has_value() || r.releasing.has_value();
    });
    if (boosting()) {                                     // (nothing would be written for it any more)
        // (not boostEnded: its notice says the fans went back to their settings; they go to automatic)
        std::fprintf(stderr, "solwindd: max fan off: the fan ids can't be used\n");
        m_boost.reset();
    }
    if (owned) handBackAll();
}

void FanController::handBackAll()
{
    // Every speed is written again afterwards (a fan with a setting gets it back on the next round), every fan without
    // one is checked as it goes back
    for (FanRuntime &r : m_fans) {
        r.lastSent.reset();
        r.inFlight = false;
    }
    for (int i = 0; i < m_plugin.fans().size(); ++i) {
        FanRuntime &r = m_fans[keyOf(i)];
        if (!r.target) r.releasing = Release{ awake(), m_plugin.pollSeq(), 0 };
    }
    if (m_plugin.running()) sendAuto(-1);
    emit changed();
}

// While the ids can't be used nothing is written by setting, but a fan the hand-back didn't take is still watched:
//  - manual while hot (or long without a temperature), as seen by a read started after the hand-back was asked: it is
//    held at 100 %, and the hand-back is not asked again meanwhile (an auto for the same fan could replace the waiting
//    100 % in the plugin's queue, and the fan would stay at its old speed). The 100 % is checked like any speed: a read
//    started after it that shows another speed (or a command that got no answer for a few reads) sends it again.
//  - cooled down (3 °C below the limit, as the safety limit lets go): asked back to automatic again, and checked.
// (The command goes by position: safe for whichever fan is there.)
void FanController::unkeyedFan(int i, qint64 t)
{
    const FanPlugin::Fan &f = m_plugin.fans()[i];
    FanRuntime &r = m_fans[keyOf(i)];
    const bool manual = !f.autoControl && !f.critical;    // (critical: the driver runs it at 100 % by itself)
    const double C = tempOf(i), H = hottest(i);
    if (manual) noteCpu(r, C, t);
    else r.noTempSince.reset();
    const quint64 seen = m_plugin.statusSeq();
    if (r.heldFull) {
        if (f.autoControl || (std::isfinite(C) && H < m_safety - safetyHyst)) {
            r.heldFull = false;                           // (the driver has it, or it cooled: handed back below)
        } else {
            if (f.critical) return;
            if (r.lastSent == 100 && seen > r.sentAt && std::fabs(f.target - 100) >= 1
                && (!r.inFlight || m_plugin.pollSeq() - r.sentAt >= resendReads))
                r.lastSent.reset();
            if (r.lastSent != 100) sendFull(i);
            return;
        }
    }
    if (manual && ((std::isfinite(H) && H >= m_safety) || noTempLong(r, t)) && (!r.releasing || seen > r.releasing->seq)) {
        r.heldFull = true;
        sendFull(i);
        return;
    }
    // Left manual by a 100 % of ours (cooled down, or it landed after the driver had the fan back): back to automatic,
    // checked as any hand-back
    if (manual && r.lastSent && !r.releasing) {
        r.lastSent.reset();
        r.inFlight = false;
        r.releasing = Release{ t, m_plugin.pollSeq(), 0 };
        sendAuto(i);
        return;
    }
    if (!manual && r.lastSent && !r.inFlight && seen > r.sentAt) r.lastSent.reset();   // (it can't land any more)
    checkRelease(i, t);
}

void FanController::sendFull(int i)
{
    const QString key = keyOf(i);
    FanRuntime &r = m_fans[key];
    r.lastSent = 100;
    r.inFlight = true;
    r.sentAt = m_plugin.pollSeq();
    // (r is not used after the call: a plugin answering at once could make a slot change m_fans)
    m_plugin.setPercent(i, 100, [this, key](bool ok, const QString &) {   // (trusted: checked by the caller)
        const auto it = m_fans.find(key);
        if (it == m_fans.end() || it->lastSent != 100) return;
        it->inFlight = false;
        // Sent again on the next round (an extra safeguard: a read showing another speed sends it again anyway)
        if (!ok) it->lastSent.reset();
    });
}

int FanController::indexOf(const QString &key) const
{
    if (const auto n = FanId::position(key)) return *n;
    const auto &f = m_plugin.fans();
    for (int i = 0; i < f.size(); ++i) if (f[i].id == key) return i;
    return -1;
}

std::optional<FanSt> FanController::target(int fan) const
{
    const auto it = m_fans.constFind(keyOf(fan));
    return it == m_fans.cend() ? std::nullopt : it->target;
}

bool FanController::hot(int fan) const
{
    const auto it = m_fans.constFind(keyOf(fan));
    return it != m_fans.cend() && it->hot;
}

double FanController::level(int fan) const
{
    const auto it = m_fans.constFind(keyOf(fan));
    return it == m_fans.cend() || !it->level ? NaN : *it->level;
}

QList<int> FanController::targetFans() const
{
    QList<int> out;
    for (auto it = m_fans.cbegin(); it != m_fans.cend(); ++it)
        if (it->target) if (const int i = indexOf(it.key()); i >= 0) out << i;
    std::sort(out.begin(), out.end());
    return out;
}

// ---------- temperatures ----------

double FanController::cpuNow() const
{
    // (a plugin isn't trusted to know which temperatures can't be: NBFC passes on what its sensor said)
    const double p = plausibleCelsius(m_plugin.temp());
    return std::isfinite(p) ? p : plausibleCelsius(cpuTemp());
}

// A fan's own temperature (the driver's for it), else the CPU's
double FanController::tempOf(int i) const
{
    const auto &f = m_plugin.fans();
    const double t = i >= 0 && i < f.size() ? plausibleCelsius(f[i].temp) : NaN;
    return std::isfinite(t) ? t : cpuNow();
}

double FanController::sourceTemp(int i, const QString &src) const
{
    const double c = tempOf(i), g = gpuTemp();
    if (src == u"gpu"_s) return std::isfinite(g) ? g : c;
    if (src == u"max"_s) return std::isfinite(g) ? (std::isfinite(c) ? std::max(c, g) : g) : c;
    return c;
}

QString FanController::follows(int i) const
{
    const auto it = m_fans.constFind(keyOf(i));
    if (it == m_fans.cend() || !it->target || it->target->mode != 2) return QString();
    const bool c = std::isfinite(tempOf(i)), g = std::isfinite(gpuTemp());
    const QString &src = it->target->src;
    if (src == u"gpu"_s) return g ? u"gpu"_s : c ? u"cpu"_s : u"none"_s;
    if (src == u"max"_s) return c && g ? u"max"_s : g ? u"gpu"_s : c ? u"cpu"_s : u"none"_s;
    return c ? u"cpu"_s : u"none"_s;
}

double FanController::followsTemp(int i) const
{
    const auto it = m_fans.constFind(keyOf(i));
    return it == m_fans.cend() || !it->target || it->target->mode != 2 ? NaN : sourceTemp(i, it->target->src);
}

// (the same order as control(): what it would write on this round)
FanController::Doing FanController::doing(int i) const
{
    const auto it = m_fans.constFind(keyOf(i));
    if (!active() || it == m_fans.cend()) return active() && boosting() ? Doing::Boost : Doing::Auto;
    if (!m_idProblem.isEmpty()) return it->heldFull ? Doing::Safety : Doing::Auto;
    if (boosting()) return Doing::Boost;
    if (!it->target) return Doing::Auto;
    if (it->hot || noTempLong(*it, awake())) return Doing::Safety;
    return it->target->mode == 2 ? Doing::Curve : Doing::Fixed;
}

bool FanController::active() const
{
    return m_plugin.running() && !m_plugin.readOnly() && !m_quitting && !m_plugin.holding() && trusted();
}

void FanController::noteCpu(FanRuntime &r, double cpu, qint64 t)
{
    if (std::isfinite(cpu)) r.noTempSince.reset();
    else if (!r.noTempSince || t < *r.noTempSince) r.noTempSince = t;
}

bool FanController::noTempLong(const FanRuntime &r, qint64 t)
{
    return r.noTempSince && t - *r.noTempSince >= noTempMs;
}

// ---------- curves ----------

double FanController::curveAt(const FanSt &st, double t)
{
    const auto &p = st.curve;
    if (p.isEmpty()) return NaN;
    if (t <= p[0].t) return p[0].s;
    for (qsizetype i = 1; i < p.size(); ++i) {
        if (t < p[i].t) {
            if (!st.smooth) return p[i - 1].s;
            return p[i - 1].s + double(p[i].s - p[i - 1].s) * (t - p[i - 1].t) / (p[i].t - p[i - 1].t);
        }
    }
    return p.last().s;
}

double FanController::curveLevel(int i, const FanSt &st, double t) const
{
    const double up = curveAt(st, t);
    const double prev = level(i);
    if (!std::isfinite(up) || !std::isfinite(prev) || up >= prev) return up;
    const double down = curveAt(st, t + st.hyst);
    const double target = std::min(prev, std::max(up, down));
    return std::max(target, prev - rampDown);
}

// ---------- targets ----------

void FanController::applyTarget(int idx, const FanSt &asked)
{
    refreshIds();
    // Full speed only: a setting saved with a plugin that had speeds (a profile, the same laptop before) isn't one here
    FanSt st = asked;
    if (!m_plugin.canSetSpeeds()) st.mode = 0;
    QList<int> ids;
    if (idx < 0) for (int i = 0; i < m_plugin.fans().size(); ++i) ids << i;
    else ids << idx;
    for (int i : ids) {
        FanRuntime &r = m_fans[keyOf(i)];
        r.lastSent.reset();
        r.inFlight = false;
        r.takenAt = 0;
        r.level.reset();                                  // the new setting applies immediately
        r.noTempSince.reset();
        if (st.mode == 0) { r.target.reset(); r.hot = false; markReleasing(i); }
        else { r.target = st; r.releasing.reset(); }
    }
    emit changed();
    if (boosting()) return;                               // while max fan runs, each fan gets its own setting at the end
    if (st.mode == 0) sendAuto(idx);
    else control();
}

// A fan handed back to automatic: confirmed by a read started after it was asked, otherwise asked again (every 4 s,
// at most 5 times, then reported)
void FanController::markReleasing(int i) { m_fans[keyOf(i)].releasing = Release{ awake(), m_plugin.pollSeq(), 0 }; }

void FanController::checkRelease(int i, qint64 t)
{
    const auto it = m_fans.find(keyOf(i));
    if (it == m_fans.end() || !it->releasing) return;
    Release *r = &*it->releasing;
    if (m_plugin.fans()[i].autoControl && m_plugin.statusSeq() > r->seq) { it->releasing.reset(); return; }
    const qint64 age = t - r->at;
    if (age >= 0 && age < 4000) return;                   // (a clock jump back counts as time up)
    if (r->tries >= 5) {
        if (m_plugin.quiet()) return;                     // an admin action may explain it: wait until it's over
        it->releasing.reset();
        const QString name = m_plugin.driverName();
        emit releaseFailed(name.isEmpty() ? m_i18n.t(u"Fan %1 could not be handed back to automatic control"_s).arg(i + 1)
                                          : m_i18n.t(u"Fan %1 could not be handed back to automatic control (%2)"_s).arg(i + 1).arg(name));
        return;
    }
    r->at = t;
    r->seq = m_plugin.pollSeq();
    r->tries++;
    sendAuto(i);
}

// ---------- the loop ----------

void FanController::control()
{
    refreshIds();
    if (!active()) return;
    const qint64 t = awake();
    // Ids that can't be used: no speed by setting, but every fan is still watched (unkeyedFan)
    if (!m_idProblem.isEmpty()) {
        for (int i = 0; i < m_plugin.fans().size(); ++i) {
            unkeyedFan(i, t);
        }
        return;
    }
    // A fan Solwind drives (or sent a speed) that has gone from the list for a few reads may still be manual, with
    // nothing watching it: every fan goes back to automatic (the others get their settings again on the next round)
    {
        bool gone = false;
        for (auto it = m_fans.begin(); it != m_fans.end(); ++it) {
            if (indexOf(it.key()) >= 0) { it->missingReads = 0; continue; }
            // (once for a fan that went, not every few reads after it)
            if ((it->target || it->lastSent) && ++it->missingReads == missingReadsMax) gone = true;
        }
        if (gone) {
            std::fprintf(stderr, "solwindd: a fan Solwind drove is gone from the fan plugin's list: every fan back to automatic\n");
            handBackAll();
            return;
        }
    }
    const auto &fans = m_plugin.fans();
    bool hotChanged = false;
    for (int i = 0; i < fans.size(); ++i) {
        const FanPlugin::Fan &f = fans[i];
        // (r is not used after send() / checkRelease() in a round: a plugin answering at once could make a slot clear
        // m_fans - another config - and leave r dangling)
        FanRuntime &r = m_fans[keyOf(i)];
        // The driver went back to auto or holds another speed than the one sent (changed outside Solwind, an old one
        // restored): write it again. Judged only from a read started after the driver took the command; not in
        // critical mode, where the driver runs the fan at 100% by itself.
        if (r.lastSent && !r.inFlight && m_plugin.statusSeq() > r.takenAt
            && (f.autoControl || (!f.critical && std::fabs(f.target - *r.lastSent) >= 1)))
            r.lastSent.reset();
        if (boosting()) {                                 // max fan: every fan at 100%
            if (r.lastSent != 100) { r.lastSent = 100; send(i, 100); }
            continue;
        }
        if (!r.target) { checkRelease(i, t); continue; }
        const FanSt st = *r.target;                       // (a copy, for the same reason as r above)
        const double T = sourceTemp(i, st.src);
        const double C = tempOf(i), H = hottest(i);
        double pct;
        // Safety first. It lets go only 3 °C below the limit, so a fan doesn't flip between 100% and its setting every
        // round while the temperature hovers at the limit, and only by a CPU temperature: the GPU may set it, but a cool
        // one doesn't show that the CPU cooled
        const bool wasHot = r.hot;
        if (std::isfinite(H) && H >= m_safety) r.hot = true;
        else if (std::isfinite(C) && H < m_safety - safetyHyst) r.hot = false;
        if (r.hot != wasHot) hotChanged = true;
        // No CPU temperature: a moment is normal (a read in between); for longer the safety limit can't act for the CPU,
        // so the fan runs at full speed whatever it follows (a Fixed fan too: nothing would notice it overheat)
        noteCpu(r, C, t);
        if (r.hot || noTempLong(r, t)) { pct = 100; r.level = 100; }
        else if (st.mode == 1) { pct = st.fixed * 100; r.level.reset(); }
        else if (std::isfinite(T)) {
            pct = curveLevel(i, st, T);
            // (following both, for that moment the GPU alone may only speed it up)
            if (!std::isfinite(C) && st.src == u"max"_s && r.level) pct = std::max(pct, *r.level);
            r.level = pct;
        }
        else continue;                                    // (a curve keeps its last level for that moment)
        if (!std::isfinite(pct)) continue;
        const int p = int(std::clamp(std::floor(pct + 0.5), 0.0, 100.0));   // (half up)
        if (!r.lastSent || std::abs(p - *r.lastSent) >= 2 || (p != *r.lastSent && (p == 0 || p == 100))) {
            r.lastSent = p;
            send(i, p);
        }
    }
    if (hotChanged) emit changed();
}

void FanController::send(int i, int pct)
{
    if (!canWrite()) return;
    const QString key = keyOf(i);
    m_fans[key].inFlight = true;
    m_plugin.setPercent(i, pct, [this, i, key, pct](bool ok, const QString &err) {
        const auto it = m_fans.find(key);
        // Forgotten meanwhile (another config): the fan isn't ours any more, its answer doesn't count (a fan that was
        // ours is marked for handing back again by forgetFans, so its entry is there)
        if (it == m_fans.end()) return;
        if (ok) {
            // (a newer speed may already be on the way: then that one's answer counts)
            if (it->lastSent == pct) { it->inFlight = false; it->takenAt = m_plugin.pollSeq(); }
            return;
        }
        it->lastSent.reset();                             // written again on the next round
        it->inFlight = false;
        it->takenAt = 0;
        if (!m_plugin.quiet())
            emit commandFailed(m_i18n.t(u"Could not set the speed of fan %1: %2"_s).arg(i + 1).arg(err));
    });
}

void FanController::sendAuto(int fan)
{
    if (trusted()) m_plugin.setAuto(fan, nullptr);
}

// ---------- max fan ----------

QString FanController::boostBlocked() const
{
    if (m_plugin.id().isEmpty()) return m_plugin.blockedReason(true);   // (no fan plugin installed: it says so)
    if (!canWrite()) return m_i18n.t(u"This fan driver isn't trusted to write fan speeds yet"_s);
    return m_plugin.blockedReason(true);                  // nothing would be written while it isn't running etc.
}

bool FanController::setBoost(qint64 minutes)
{
    refreshIds();
    if (minutes != 0 && !boostBlocked().isEmpty()) return false;
    if (minutes > 0) m_boost = Boost{ withSleep() + minutes * 60000, now() + minutes * 60000 };
    else if (minutes < 0) m_boost = Boost{};
    else if (boosting()) {
        m_boost.reset();
        // Each fan back to its own setting: fans without one go to automatic, Fixed/Curve ones are worked out again
        for (int i = 0; i < m_plugin.fans().size(); ++i) {
            FanRuntime &r = m_fans[keyOf(i)];
            r.lastSent.reset();
            r.level.reset();
            if (!r.target) {
                markReleasing(i);
                sendAuto(i);
            }
        }
    }
    emit changed();
    control();
    return true;
}

void FanController::checkBoost()
{
    if (!m_boost || !m_boost->end) return;
    const qint64 left = *m_boost->end - withSleep();
    if (left <= 0) {
        setBoost(0);
        emit boostEnded();
        return;
    }
    // The time of day was set meanwhile: the end clients see moves with it (less than a second is no such jump)
    if (const qint64 shown = now() + left; std::abs(shown - m_boost->shown) >= 1000) {
        m_boost->shown = shown;
        emit changed();
    }
}

// ---------- another config ----------

void FanController::forgetFans()
{
    // Another config: every fan back to automatic in one command, each checked as it goes back. Not fan by fan: when
    // this is called the plugin's list may still be the old config's or already the new one's (NBFC: the old one;
    // the order isn't part of the contract), and ids hold the config.
    refreshIds();
    const bool owned = std::any_of(m_fans.cbegin(), m_fans.cend(), [](const FanRuntime &r) {
        return r.target.has_value() || r.releasing.has_value();
    });
    m_fans.clear();
    if (!owned) { emit changed(); return; }
    if (boosting()) {
        for (int i = 0; i < m_plugin.fans().size(); ++i) markReleasing(i);
        emit changed();
        return;
    }
    handBackAll();
}

// ---------- quitting ----------

void FanController::quit(std::function<void(const QuitResult &)> done)
{
    if (m_quitting) return;
    m_quitting = true;
    // A fan still being handed back counts too: one whose "auto" hasn't taken yet would otherwise stay at its last speed
    const bool own = owned() || std::any_of(m_fans.cbegin(), m_fans.cend(), [](const FanRuntime &r) { return r.releasing.has_value(); });
    for (FanRuntime &r : m_fans) r.target.reset();
    m_boost.reset();
    emit changed();
    if (own && m_plugin.running() && trusted()) {
        m_plugin.releaseAll([done](bool ok, const QString &err) {
            QuitResult r;
            r.handBackFailed = !ok;
            r.error = err;
            done(r);
        });
    } else if (own && trusted()) {
        // Not running, so the fans can't be handed back now: say so if the driver will set fixed speeds again
        m_plugin.willRestoreFixedSpeeds([done](bool fixed) {
            QuitResult r;
            r.fixedSpeedsSaved = fixed;
            done(r);
        });
    } else {
        QTimer::singleShot(0, this, [done] { done(QuitResult()); });
    }
}
