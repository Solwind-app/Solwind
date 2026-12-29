// SAFETY: every speed goes to solwind-helper, which has its own rules for a measurement and hands the fans back when this
// process goes. Nothing is written but the user's own file, after a yes, and in it only the number of fan.minPercent.
#include "Measure.h"

#include "core/HelperClient.h"
#include "core/I18n.h"
#include "core/JsonPlugin.h"
#include "fan/FanDriver.h"
#include "fan/Temperature.h"
#include "plugins/Sysfs.h"

#include <QCryptographicHash>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSaveFile>
#include <QTextStream>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <memory>

using namespace Qt::StringLiterals;

namespace {
// In readings, one a second. Design values, not measured on a fan: enough for a speed to settle, and for one that is only
// just enough to show it at the lowest step
constexpr int settleS = 15, lastS = 60;
constexpr int standS = 60;                 // how long the fans may take to stop on automatic
// To start again at the speed found. The helper stops the measurement after 10 s without turning: what is left of them is
// for starting at 100 % where this speed wasn't enough
constexpr int startS = 5;
constexpr int startTries = 3;
constexpr int againS = 4;                  // turning again at 100 %: long enough for the helper to forget the standstill (3)
constexpr int staysS = 120;                // the result, once more: some fans stop only after a while
constexpr int withinS = 570;               // all of it: the helper ends a measurement after 10 minutes
constexpr int step = 10, lowest = 30;      // % (the helper's floor is the same 30)
constexpr double coolToBegin = 60;         // °C (the helper asks the same)
constexpr double slowerThan = 0.9;         // of the RPM at a much higher speed: a fan above that at the lowest step doesn't follow
constexpr int answerMs = 5000;             // an answer of the helper
constexpr int releaseMs = 2000;            // that the fans are back: before a sleep, which logind holds back for 5 s

using RpmList = QList<std::optional<qint64>>;    // per fan; nullopt: couldn't be read

class Measurement
{
public:
    Measurement(const measure::Options &o, const I18n &i18n, const JsonFanSpec &spec, QTextStream &out, QTextStream &err)
        : o(o), i18n(i18n), out(out), err(err), d(spec, o.paths)
    {
        QObject::connect(&client, &HelperClient::lost, &client, [this](const QString &why) { lostBy = why; });
    }

    const FanDriver &driver() const { return d; }
    double temperature() const
    {
        const QString &source = d.spec().temperature;
        return plausibleCelsius(sysfs::readMilliCelsius(source == u"cpu"_s ? sysfs::cpuTempFile(o.paths) : d.dir() + u'/' + source));
    }
    // The lease that may go lower; false: said why not
    bool begin(const QString &id, const QByteArray &sha256);
    // The lowest safe speed, %; nullopt: said why there is none. The fans are back on automatic, unless it was too hot and
    // the helper still holds them at 100 %: then this waits for it
    std::optional<int> lowestSpeed();

private:
    const measure::Options &o;
    const I18n &i18n;
    QTextStream &out, &err;
    FanDriver d;
    HelperClient client;
    QList<RpmList> seen;                   // the readings since the last speed()
    int waited = 0;                        // seconds since the start
    QString ended;                         // why the measurement can't go on (a code of the helper's, or "said")
    QString lostBy;                        // the lease is gone: "no-lease" (the helper ended it) or the connection's end

    QString t(const QString &s) const { return i18n.tIn(o.lang, s); }
    // No result, and why
    bool no(const QString &why) { err << why << Qt::endl; ended = u"said"_s; return false; }
    QJsonObject answer(const std::function<void(HelperClient::Answer)> &ask, int ms = answerMs);
    void release();                        // the lease ends, and the fans are back (or the helper doesn't say so in time)
    bool took(const QJsonObject &a);
    bool speed(int percent);               // every fan
    bool automatic();
    bool second();                         // a second passes, one more reading; false: ended
    // Fan i in the last n readings. (One that couldn't be read is neither)
    bool turned(int i, int n) const;
    bool stood(int i, int n) const;
    bool allTurned(int n) const;
    int rpm(int i) const;                  // the mean of the last three that could be read
    QString rpms() const;
    enum class Held { Turning, Stopped, Ended };
    Held hold(int percent, int seconds);
    bool full();                           // 100 %, until every fan turns
    std::optional<int> steps(bool *stopped);
    std::optional<int> startsAgain(int percent);
    int whereSeen(int percent);            // for a start from a standstill that wasn't seen of every fan
    std::optional<int> staysOn(int percent);
    std::optional<int> result();
    void sayEnd();
};

QJsonObject Measurement::answer(const std::function<void(HelperClient::Answer)> &ask, int ms)
{
    // (an answer that comes too late finds nobody)
    const auto got = std::make_shared<std::optional<QJsonObject>>();
    QEventLoop loop;
    ask([got, waiting = QPointer<QEventLoop>(&loop)](const QJsonObject &a) {
        *got = a;
        if (waiting) waiting->quit();
    });
    if (!*got) {
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return got->value_or(QJsonObject{ { u"ok"_s, false }, { u"code"_s, u"no-answer"_s }, { u"error"_s, u"no answer"_s } });
}

void Measurement::release()
{
    // (one that didn't answer the last request won't answer this one)
    if (client.held()) answer([&](HelperClient::Answer got) { client.release(got); }, ended == u"no-answer"_s ? 0 : releaseMs);
}

bool Measurement::took(const QJsonObject &a)
{
    if (a.value(u"ok"_s).toBool()) return true;
    const QString code = a.value(u"code"_s).toString();
    if (code == u"write-failed"_s || code == u"nbfc-runs"_s) return no(t(u"The fan helper didn't take it: %1"_s).arg(a.value(u"error"_s).toString()));
    // (stopped between two readings: the next one says by which rule)
    if (code == u"measure-over"_s && client.held()) return second() && false;
    ended = code;
    return false;
}

bool Measurement::begin(const QString &id, const QByteArray &sha256)
{
    const QJsonObject a = answer([&](HelperClient::Answer got) { client.claimToMeasure(id, sha256, got); });
    if (a.value(u"ok"_s).toBool()) {
        if (a.value(u"measuring"_s).toBool()) return true;
        release();
        return no(t(u"The fan helper that runs is an older Solwind's and can't measure: sudo systemctl restart solwind-helper"_s));
    }
    const QString code = a.value(u"code"_s).toString();
    if (code == u"no-helper"_s) return no(t(u"Solwind's fan helper isn't running: sudo systemctl enable --now solwind-helper.socket"_s));
    if (code == u"not-allowed"_s) return no(t(u"Solwind may not write fan speeds yet. Allow it once: solwind helper allow"_s));
    if (code == u"no-session"_s) return no(t(u"Fan speeds are written only from an active login session"_s));
    if (code == u"busy"_s) return no(t(u"Another program drives the fans, most likely Solwind itself. Quit it first: solwind quit"_s));
    if (code == u"not-trusted"_s) return no(t(u"It isn't being tested. Allow it for 2 hours: solwind helper test %1"_s).arg(id));
    if (code == u"wait"_s)
        return no(t(u"The last measurement ended less than a minute ago. The fan helper allows the next one in %1 seconds"_s).arg(a.value(u"seconds"_s).toInt()));
    if (code == u"hot"_s) return no(t(u"Too warm to begin: wait until the CPU is below %1 °C"_s).arg(coolToBegin));
    if (code == u"protocol"_s) return no(t(u"The fan helper is another Solwind version's: sudo systemctl restart solwind-helper"_s));
    return no(t(u"The fan helper can't measure %1: %2"_s).arg(id, a.value(u"error"_s).toString()));
}

bool Measurement::speed(int percent)
{
    seen.clear();
    for (int i = 0; i < d.spec().fans.size(); ++i)
        if (!took(answer([&](HelperClient::Answer got) { client.set(i, d.spec().fans[i].pwm, percent, got); }))) return false;
    return true;
}

bool Measurement::automatic()
{
    seen.clear();
    return took(answer([&](HelperClient::Answer got) { client.setAuto(-1, QString(), got); }));
}

bool Measurement::second()
{
    o.wait(1000);
    ++waited;
    if (!client.held()) { ended = lostBy; return false; }
    // (asleep nothing watches them)
    if (o.sleeps && o.sleeps()) return no(t(u"The laptop goes to sleep: the measurement ends here, and the fans go back to automatic"_s));
    const QJsonObject a = answer([&](HelperClient::Answer got) { client.ping(got); });
    d.relocate();
    RpmList now;
    for (int i = 0; i < d.spec().fans.size(); ++i) now << d.rpm(i);
    seen << now;
    if (!took(a)) return false;
    ended = a.value(u"stopped"_s).toString();
    return ended.isEmpty();
}

bool Measurement::turned(int i, int n) const
{
    return seen.size() >= n && std::all_of(seen.end() - n, seen.end(), [i](const RpmList &r) { return r[i].value_or(0) > 0; });
}

bool Measurement::stood(int i, int n) const
{
    return seen.size() >= n && std::all_of(seen.end() - n, seen.end(), [i](const RpmList &r) { return r[i] && *r[i] <= 0; });
}

bool Measurement::allTurned(int n) const
{
    for (int i = 0; i < d.spec().fans.size(); ++i) if (!turned(i, n)) return false;
    return true;
}

int Measurement::rpm(int i) const
{
    // (0: none could be. Not where a speed was held: there two in a row that fail end it)
    qint64 sum = 0;
    int n = 0;
    for (auto r = seen.crbegin(); r != seen.crend() && n < 3; ++r) if ((*r)[i]) { sum += *(*r)[i]; ++n; }
    return n > 0 ? int(sum / n) : 0;
}

QString Measurement::rpms() const
{
    QStringList said;
    for (int i = 0; i < d.spec().fans.size(); ++i) said << u"%1 %2 RPM"_s.arg(d.spec().fans[i].name).arg(rpm(i));
    return said.join(u", "_s);
}

Measurement::Held Measurement::hold(int percent, int seconds)
{
    if (!speed(percent)) return Held::Ended;
    for (int s = 0; s < seconds; ++s) {
        if (!second()) return Held::Ended;
        for (int i = 0; i < d.spec().fans.size(); ++i) {
            // (one 0 is enough: a fan that turns by fits and starts has 0 now and then)
            if (stood(i, 1)) {
                out << t(u"  %1 %: %2 stopped"_s).arg(percent).arg(d.spec().fans[i].name) << Qt::endl;
                return Held::Stopped;
            }
            if (seen.size() < 2 || seen.last()[i] || seen.at(seen.size() - 2)[i]) continue;
            no(t(u"The speed (RPM) of %1 can't be read any more"_s).arg(d.spec().fans[i].name));
            return Held::Ended;
        }
    }
    // (then what turned wasn't the speed asked: a power profile's change does that on some laptops)
    const auto modes = d.modes();
    if (modes.contains(FanDriver::Mode::Automatic) || modes.contains(FanDriver::Mode::Other)) {
        no(t(u"Something else changed the fans' mode while they were measured (the firmware, another fan program)"_s));
        return Held::Ended;
    }
    out << t(u"  %1 %: %2"_s).arg(percent).arg(rpms()) << Qt::endl;
    return Held::Turning;
}

bool Measurement::full()
{
    if (!speed(100)) return false;
    // (the helper may stop the measurement meanwhile, for the same fan: 100 % stays, and whether it turns again still counts)
    QString stoppedBy;
    for (int s = 0; s < settleS && !allTurned(againS); ++s) {
        if (second()) continue;
        if (ended != u"standing"_s) return false;
        stoppedBy = ended;
    }
    ended = stoppedBy;
    if (allTurned(againS)) return ended.isEmpty();
    QStringList names;
    for (int i = 0; i < d.spec().fans.size(); ++i) if (!turned(i, againS)) names << d.spec().fans[i].name;
    return no(t(u"%1 stopped and doesn't turn again at 100 %. The fans go back to automatic now: if it stays still, turn the laptop off."_s).arg(names.join(u", "_s)));
}

// From full speed down, until a fan stops or the lowest step. The lowest speed at which all of them turned
std::optional<int> Measurement::steps(bool *stopped)
{
    if (!speed(100)) return std::nullopt;
    // (a few more where one of the last readings failed: that says nothing about the fan)
    for (int s = 0; s < settleS || (s < settleS + 5 && !allTurned(3)); ++s) if (!second()) return std::nullopt;
    for (int i = 0; i < d.spec().fans.size(); ++i) {
        if (turned(i, 3)) continue;
        no((seen.last()[i] ? t(u"%1 doesn't turn at 100 %: this plugin doesn't drive it, or its \"rpm\" is another fan's"_s)
                           : t(u"The speed (RPM) of %1 can't be read"_s)).arg(d.spec().fans[i].name));
        return std::nullopt;
    }
    out << t(u"  %1 %: %2"_s).arg(100).arg(rpms()) << Qt::endl;
    const auto all = [this] { QList<int> r; for (int i = 0; i < d.spec().fans.size(); ++i) r << rpm(i); return r; };
    QList<QList<int>> at{ all() };         // the RPMs at 100 %, 90 % ... as long as all of them turned
    QList<bool> stops(d.spec().fans.size(), false);
    for (int p = 100 - step; p >= lowest && !*stopped; p -= step) {
        switch (hold(p, p == lowest ? lastS : settleS)) {
        case Held::Ended: return std::nullopt;
        case Held::Stopped:
            *stopped = true;
            for (int i = 0; i < stops.size(); ++i) stops[i] = stood(i, 1);
            break;
        case Held::Turning: at << all();
        }
    }
    const int turning = 100 - step * int(at.size() - 1);
    // Against 100 %, and against 90 %: a driver may know full speed and only one other. That one 40 % apart at least: near full
    // speed some fans hardly get faster. (A fan that stopped did follow)
    for (const auto &[from, apart] : { std::pair(0, 2), std::pair(1, 4) })
        for (int i = 0; i < stops.size() && at.size() > from + apart; ++i) {
            if (stops[i] || at.last()[i] < at[from][i] * slowerThan) continue;
            no(t(u"%1 is as fast at %2 % as at %3 %: the driver doesn't follow the speeds, so nothing can be said about a lowest one"_s)
                   .arg(d.spec().fans[i].name).arg(turning).arg(100 - step * from));
            return std::nullopt;
        }
    return turning;
}

// The speed itself, or a higher one, at which the fans also start from a standstill, where automatic stops them
std::optional<int> Measurement::startsAgain(int percent)
{
    for (int tries = 0; tries < startTries && percent < 100; ++tries, percent += step) {
        // (turning again first: only that starts the helper's count from 0)
        if (tries > 0 && !full()) return std::nullopt;
        out << t(u"  Trying: automatic until they stop, then a start at %1 %"_s).arg(percent) << Qt::endl;
        if (!automatic()) return std::nullopt;
        const int n = int(d.spec().fans.size());
        const auto standing = [&] { int c = 0; for (int i = 0; i < n; ++i) c += stood(i, 2); return c; };
        for (int s = 0; s < standS && standing() < n; ++s) if (!second()) return std::nullopt;
        const int stand = standing();
        if (stand == 0) {
            out << t(u"  They keep turning on automatic: whether they start from a standstill at %1 % wasn't tried"_s).arg(percent) << Qt::endl;
            return whereSeen(percent);
        }
        if (!speed(percent)) return std::nullopt;
        for (int s = 0; s < startS && !allTurned(2); ++s) if (!second()) return std::nullopt;
        if (allTurned(2)) {
            if (stand == n) {
                out << t(u"  %1 %: they start from a standstill"_s).arg(percent) << Qt::endl;
                return percent;
            }
            out << t(u"  Not every fan stopped on automatic: whether all of them start from a standstill at %1 % wasn't seen"_s).arg(percent) << Qt::endl;
            return whereSeen(percent);
        }
        out << t(u"  %1 %: they don't start from a standstill"_s).arg(percent) << Qt::endl;
    }
    no(t(u"The fans don't start reliably below full speed"_s));
    return std::nullopt;
}

int Measurement::whereSeen(int percent)
{
    if (percent >= FanDriver::mustTurnFrom) return percent;
    out << t(u"  So not less than %1 %: from there on Solwind notices a fan that stands still, below it nobody would"_s).arg(FanDriver::mustTurnFrom) << Qt::endl;
    return FanDriver::mustTurnFrom;
}

// The result itself held for long, whatever led to it: for a fan that stops late, one that only twitched when it had to
// start, a mode the firmware took back. A step more where they don't stay on. (Not started from a standstill again there:
// a step more than any result is mustTurnFrom at least)
std::optional<int> Measurement::staysOn(int percent)
{
    for (; percent < 100; percent += step) {
        if (waited + staysS > withinS) {
            no(t(u"A fan stops after a while, and no time is left to try %1 %"_s).arg(percent));
            return std::nullopt;
        }
        out << t(u"  Trying: %1 % once more, for %2 seconds"_s).arg(percent).arg(staysS) << Qt::endl;
        const Held held = hold(percent, staysS);
        if (held == Held::Turning) return percent;
        if (held == Held::Ended || !full()) return std::nullopt;
    }
    no(t(u"The fans don't turn reliably below full speed"_s));
    return std::nullopt;
}

std::optional<int> Measurement::result()
{
    bool stopped = false;
    const auto turning = steps(&stopped);
    if (!turning) return std::nullopt;
    if (stopped && !full()) return std::nullopt;
    const int percent = *turning + step;
    if (percent >= 100) {
        no(t(u"A fan stops just below full speed: \"minPercent\" has to stay 100"_s));
        return std::nullopt;
    }
    const auto starts = startsAgain(percent);
    return starts ? staysOn(*starts) : std::nullopt;
}

std::optional<int> Measurement::lowestSpeed()
{
    const auto percent = result();
    if (!percent) sayEnd();
    release();
    return percent;
}

void Measurement::sayEnd()
{
    if (ended == u"hot"_s || ended == u"no-temperature"_s) {
        err << (ended == u"hot"_s ? t(u"It got too warm: the fans run at 100 % until it is cooler, then they go back to automatic. Wait, or press Ctrl+C to give them back now."_s)
                                  : t(u"The temperature can't be read any more: the fans run at 100 % until it can be read and is low, then they go back to automatic. Wait, or press Ctrl+C to give them back now."_s)) << Qt::endl;
        while (client.held() && !(o.sleeps && o.sleeps())) second();
    } else if (ended == u"standing"_s) {
        err << t(u"A fan stood still for too long: the fan helper stopped the measurement"_s) << Qt::endl;
    } else if (ended == u"no-answer"_s) {
        err << t(u"The fan helper doesn't answer. It is stopped by systemd then, and the fans go back to automatic"_s) << Qt::endl;
    } else if (ended == u"no-lease"_s) {
        err << t(u"The fan helper ended the measurement and gives the fans back to automatic: it took too long, the laptop slept, the test's 2 hours are over, or 100 % couldn't be written (NBFC?)"_s) << Qt::endl;
    } else if (ended != u"said"_s) {
        err << t(u"The connection to the fan helper is gone, so this can't tell what the fans do now. systemd should give them back to automatic. Look (sensors); if they aren't: sudo systemctl restart solwind-helper"_s) << Qt::endl;
    }
}
} // namespace

std::optional<QByteArray> measure::withMinPercent(const QByteArray &json, int percent)
{
    // The number after "minPercent": in the object after "fan": of the outermost one. A string with a ':' after it is a
    // key; everything between quotes is skipped, whatever it says
    const auto space = [&](qsizetype i) { while (i < json.size() && QByteArrayView(" \t\r\n").contains(json[i])) ++i; return i; };
    int depth = 0, found = 0;
    bool inFan = false;
    qsizetype from = 0, to = 0;
    for (qsizetype i = 0; i < json.size(); ++i) {
        if (json[i] == '{' || json[i] == '[') { ++depth; continue; }
        if (json[i] == '}' || json[i] == ']') { --depth; continue; }
        if (json[i] != '"') continue;
        const qsizetype start = ++i;
        while (i < json.size() && json[i] != '"') i += json[i] == '\\' ? 2 : 1;
        const qsizetype colon = space(i + 1);
        if (colon >= json.size() || json[colon] != ':') continue;
        const QByteArray key = json.mid(start, i - start);
        if (depth == 1) inFan = key == "fan";
        if (depth != 2 || !inFan || key != "minPercent") continue;
        ++found;
        from = to = space(colon + 1);
        while (to < json.size() && QByteArrayView("+-.eE0123456789").contains(json[to])) ++to;
    }
    if (found != 1 || to == from) return std::nullopt;
    const QByteArray out = json.left(from) + QByteArray::number(percent) + json.mid(to);
    // (read as JSON nothing else changed either)
    QJsonObject before = QJsonDocument::fromJson(json).object(), fan = before.value(u"fan"_s).toObject();
    fan.insert(u"minPercent"_s, percent);
    before.insert(u"fan"_s, fan);
    if (QJsonDocument::fromJson(out).object() != before) return std::nullopt;
    return out;
}

int measure::run(const Options &o, const I18n &i18n, QTextStream &out, QTextStream &err)
{
    const auto t = [&](const QString &s) { return i18n.tIn(o.lang, s); };
    const auto fail = [&](const QString &why) { err << why << Qt::endl; return 1; };
    QString why;
    const auto text = JsonPluginFile::read(o.file, &why);
    if (!text) return fail(t(u"Can't read %1"_s).arg(o.file) + u": "_s + why);
    const QString id = QJsonDocument::fromJson(*text).object().value(u"id"_s).toString();
    if (!validPluginId(id)) return fail(t(u"Not valid: its \"id\" must be <Brand>/<name>"_s));
    const auto j = JsonPlugin::parse(*text, id, &why);
    if (!j) return fail(t(u"Not valid: %1"_s).arg(why));
    if (j->meta().kind != u"fan"_s || !j->service().isEmpty()) return fail(t(u"%1 has no fan speeds to measure"_s).arg(id));
    // The user's own file, not root's copy of it
    const QString real = QFileInfo(o.file).canonicalFilePath(), roots = QFileInfo(o.helperDir).canonicalFilePath();
    if (!roots.isEmpty() && real.startsWith(roots + u'/'))
        return fail(t(u"%1 is the fan helper's copy: give your own file"_s).arg(o.file));
    if (!QFileInfo(real).isWritable()) return fail(t(u"You can't change %1"_s).arg(o.file));

    const JsonFanSpec &spec = j->fanSpec();
    if (spec.trust != JsonFanSpec::Trust::Untested) return fail(t(u"Only an untested plugin is measured (\"trust\": \"untested\")"_s));
    if (spec.speed == JsonFanSpec::Speed::Clevo)
        return fail(t(u"This driver tells no RPM: nobody would see that a fan stands still, so nothing is measured. \"minPercent\" stays as it is"_s));
    if (spec.unsafeHere(o.paths)) return fail(t(u"On this board the driver's automatic mode can stop the fans (\"unsafeBoards\"): nothing is measured here"_s));
    if (spec.speed != JsonFanSpec::Speed::Pwm) return fail(t(u"Only the speeds of pwm<N> files are measured"_s));
    Measurement m(o, i18n, spec, out, err);
    if (m.driver().dir().isEmpty()) return fail(t(u"Its driver isn't on this laptop: Solwind wouldn't use it here."_s));
    if (!m.driver().spec().everyFanShowsItsRpm())
        return fail(t(u"Every fan needs an \"rpm\" file of its own: without it nobody sees that a fan stands still. \"minPercent\" stays as it is"_s));
    const auto theirs = JsonPluginFile::read(o.helperDir + u'/' + id + u".plugin.json"_s, &why);
    if (theirs != text)
        return fail(t(u"The fan helper doesn't have this file yet: solwind helper install %1, then solwind helper test %2"_s).arg(o.file, id));
    const double now = m.temperature();
    if (!std::isfinite(now)) return fail(t(u"The temperature can't be read: nothing is measured without it"_s));
    if (now >= coolToBegin) return fail(t(u"Too warm to begin: wait until the CPU is below %1 °C"_s).arg(coolToBegin));

    out << t(u"This finds the lowest speed the fans of %1 really run at. They run at 100 % first, then 10 % slower every 15 seconds, down to 30 % at most. A fan can stop on the way; then all of them go to 100 % at once."_s).arg(id) << Qt::endl
        << t(u"It takes about 3 to 10 minutes. Plug the laptop in, leave it idle and awake, and listen to the fans. At 75 °C the fans go to 100 %. Ctrl+C ends it at any time: the fans go back to automatic."_s) << Qt::endl;
    if (!o.yes(t(u"Measure now? Type yes:"_s))) { out << t(u"Nothing changed."_s) << Qt::endl; return 1; }
    if (!m.begin(id, QCryptographicHash::hash(*text, QCryptographicHash::Sha256).toHex())) return 1;
    const auto percent = m.lowestSpeed();
    if (!percent) return fail(t(u"No result: %1 is as it was"_s).arg(o.file));

    out << t(u"The lowest safe speed here: %1 %"_s).arg(*percent) << Qt::endl;
    if (*percent == spec.minPercent) { out << t(u"\"minPercent\" is %1 already"_s).arg(*percent) << Qt::endl; return 0; }
    if (!o.yes(t(u"Change \"minPercent\" in %1 from %2 to %3? Type yes:"_s).arg(o.file).arg(spec.minPercent).arg(*percent))) {
        out << t(u"Nothing changed."_s) << Qt::endl;
        return 0;
    }
    const auto changed = withMinPercent(*text, *percent);
    // (an editor may have saved it while the fans were measured)
    if (!changed || JsonPluginFile::read(real, &why) != text)
        return fail(t(u"%1 isn't changed: it is written in an unusual way, or changed meanwhile. Set \"minPercent\" to %2 yourself"_s).arg(o.file).arg(*percent));
    QSaveFile f(real);                                    // (whole or not at all; it keeps the file's permissions)
    if (!f.open(QIODevice::WriteOnly) || f.write(*changed) != changed->size() || !f.commit())
        return fail(t(u"Can't write %1"_s).arg(o.file) + u": "_s + f.errorString());
    out << t(u"Written. The plugin stays untested. For the fan helper to use it: solwind helper install %1"_s).arg(o.file) << Qt::endl;
    return 0;
}
