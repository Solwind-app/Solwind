// SAFETY: this runs as root. It writes only through FanDriver (the plugin's plain file names in its hwmon folder,
// whole numbers by the plugin's rules), only for a client whose uid the root-owned config allows, only from plugin files
// root owns and nobody else can change. Anything it can't check (a broken config, a changed or unsafe plugin file) means
// no writing and the fans back to automatic, never "go on with the defaults". One exception, towards the safe side: fans it
// gave back that stand still in the heat get 100 % for a while, without a client (rest(), watchResting()). And one towards
// the other side, only for an untested plugin while its user tests it: a client that measures may go below the plugin's
// minPercent, not below helper::measureFloor, under rules of its own (measureRule()).
#include "HelperServer.h"

#include "fan/ClevoFans.h"
#include "fan/JsonFanSpec.h"
#include "fan/PluginFiles.h"
#include "fan/RootFiles.h"
#include "fan/Temperature.h"
#include "plugins/Sysfs.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSaveFile>
#include <QSocketNotifier>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <systemd/sd-login.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {
void log(const QString &what) { std::fprintf(stderr, "solwind-helper: %s\n", qPrintable(what)); }

QJsonObject ok(QJsonObject o = {}) { o.insert(u"ok"_s, true); return o; }
QJsonObject fail(const QString &code, const QString &error)
{
    return { { u"ok"_s, false }, { u"code"_s, code }, { u"error"_s, error } };
}

QList<bool> notAutomatic(const QList<FanDriver::Mode> &modes)
{
    QList<bool> out;
    for (const FanDriver::Mode m : modes) out << (m != FanDriver::Mode::Automatic);
    return out;
}
}

// ---------- the files it relies on ----------

HelperOptions HelperOptions::fromEnvironment()
{
    HelperOptions o;
    // As root the real places only: an environment kept by sudo -E must not point root at other files
    const bool root = ::geteuid() == 0;
    o.paths.sysRoot = root ? QString() : qEnvironmentVariable("SOLWIND_SYS");
    o.paths.nbfcRoot = root ? QString() : qEnvironmentVariable("SOLWIND_NBFC_ROOT");
    const auto env = [root](const char *name, const QString &fallback) {
        const QString v = root ? QString() : qEnvironmentVariable(name);
        return v.isEmpty() ? fallback : v;
    };
    o.pluginDir = env("SOLWIND_HELPER_PLUGINS", u"/etc/solwind/plugins"_s);
    o.configFile = env("SOLWIND_HELPER_CONFIG", u"/etc/solwind/helper.conf"_s);
    o.testingDir = env("SOLWIND_HELPER_TESTING", u"/run/solwind/testing"_s);
    o.heldDir = env("SOLWIND_HELPER_HELD", u"/run/solwind/held"_s);
    o.owner = ::geteuid();
    return o;
}

std::optional<HelperConfig> HelperConfig::load(const QString &path, uid_t owner, QString *error, QString *note)
{
    if (const QString why = rootfiles::unsafeFile(path, owner, QFileInfo(path).absolutePath()); !why.isEmpty()) {
        *error = why;
        return std::nullopt;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { *error = u"%1: %2"_s.arg(path, f.errorString()); return std::nullopt; }
    const QByteArray text = f.read(64 * 1024 + 1);
    if (text.size() > 64 * 1024) { *error = u"%1 is too big"_s.arg(path); return std::nullopt; }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(text, &pe);
    if (!doc.isObject()) { *error = u"%1 isn't a JSON object"_s.arg(path); return std::nullopt; }
    const QJsonObject o = doc.object();
    for (auto it = o.begin(); it != o.end(); ++it)
        if (it.key() != u"allow"_s && it.key() != u"limit"_s) { *error = u"%1: unknown field \"%2\""_s.arg(path, it.key()); return std::nullopt; }
    HelperConfig c;
    const QJsonValue allow = o.value(u"allow"_s);
    if (!allow.isUndefined()) {
        if (!allow.isArray()) { *error = u"%1: \"allow\" must be a list of user ids"_s.arg(path); return std::nullopt; }
        for (const QJsonValue &v : allow.toArray()) {
            const double d = v.toDouble(-1);
            if (!v.isDouble() || d != std::floor(d) || d < 1 || d > 4294967294.0) {
                *error = u"%1: \"allow\" must be a list of user ids (not root)"_s.arg(path);
                return std::nullopt;
            }
            c.allow << uint(d);
        }
    }
    const QJsonValue limit = o.value(u"limit"_s);
    if (!limit.isUndefined()) {
        const double d = limit.toDouble(std::numeric_limits<double>::quiet_NaN());
        if (!limit.isDouble() || !std::isfinite(d) || d < 40) {
            *error = u"%1: \"limit\" must be a temperature from 40 °C"_s.arg(path);
            return std::nullopt;
        }
        c.limit = d;
        if (d > helper::maxLimit) {
            c.limit = helper::maxLimit;
            *note = u"%1: \"limit\" %2 is above %3 °C: %3 is used"_s.arg(path).arg(d).arg(helper::maxLimit);
        }
    }
    return c;
}

// ---------- state ----------

struct HelperServer::Client {
    QLocalSocket *socket = nullptr;
    QByteArray buffer;
    bool greeted = false;
    uid_t uid = uid_t(-1);
    pid_t pid = 0;
    qint64 lastSeen = 0;
};

struct HelperServer::Lease {
    Client *client = nullptr;
    QString plugin;
    QByteArray json, sha256;       // its text
    std::unique_ptr<FanDriver> drv;
    QList<int> pct;                // per fan, what is written: -1 automatic (100 at the hard limit)
    QList<int> asked;              // per fan, what the client asked (written again once the hard limit lets go)
    QList<bool> stuck;             // per fan: to be on automatic, and that write failed: it may still run as before (tried each second)
    bool restore = false;          // the limit let go and the speeds asked aren't written yet (tried each second)
    QList<int> written;            // the pwm value written last per fan (-1: none)
    QString lastError;             // the last write's failure ("" = it worked)
    qint64 lastPing = 0;
    qint64 lastApply = -1;         // when speeds were written last (-1: never)
    bool dirty = false;            // speeds asked that wait for the next write
    Heat heat;                     // at the limit: 100 %
    Standstill still;              // while every fan is on automatic
    bool rescue = false;           // hot because they stood still there: until it is cool, not only below the limit
    // The client measures the lowest speed. It lives and ends with the lease, like the lower floor in drv's spec: the next
    // claim reads the plugin's file again
    struct Measure {
        qint64 began, checked;     // ms of CLOCK_BOOTTIME (checked: the last look, measureRule)
        int minPercent;            // the plugin's own
        struct Fan {
            qint64 stillMs = 0;    // how long it has had a speed without turning
            int turned = 0;        // checks in a row that saw it turn
            bool given = false;    // it had a speed at some moment since the last check, whatever it has now
        };
        QList<Fan> fans;
        bool low = false;          // every fan was seen turning at 100 %: from then on speeds below minPercent, down to the floor
        std::optional<qint64> noTempSince;
        QString stopped;           // the rule that stopped it ("standing", "hot", "no-temperature"): only 100 % and automatic then
        // A speed (runsAt) at which a fan has to turn. (At 100 % from the start it can't be helped, and nothing below
        // minPercent is written before it turns)
        bool mustTurn(int runs) const { return runs >= 0 && (low || runs < 100); }
    };
    std::optional<Measure> measure;
};

HelperServer::HelperServer(HelperOptions options, QObject *parent) : QObject(parent), m_opt(std::move(options))
{
    leave = [] { QCoreApplication::exit(1); };
    now = [] {
        static QElapsedTimer t;
        if (!t.isValid()) t.start();
        return t.elapsed();
    };
    boottime = &rootfiles::boottimeNs;
    sessionActive = [](uid_t uid) {
        char *state = nullptr;
        const bool active = ::sd_uid_get_state(uid, &state) >= 0 && state && qstrcmp(state, "active") == 0;
        ::free(state);
        return active;
    };
    sessionOpen = [](uid_t uid) {
        char *state = nullptr;
        const bool open = ::sd_uid_get_state(uid, &state) >= 0 && state && (qstrcmp(state, "active") == 0 || qstrcmp(state, "online") == 0);
        ::free(state);
        return open;
    };
    m_timer.setSingleShot(true);
    m_timer.setTimerType(Qt::PreciseTimer);               // (a coarse one may end 5 % early, and would be started again)
    connect(&m_timer, &QTimer::timeout, this, [this] { tick(); schedule(); });
}

HelperServer::~HelperServer()
{
    if (m_lease) endLease(u"the helper stops"_s);
    for (const Resting &r : m_resting) if (r.full && handBackAll(*r.held.drv)) onlyWatched(r.held.plugin);
    // (the sockets go with the server, their children; their signals must not reach this half-destroyed object)
    for (Client *c : std::as_const(m_clients)) {
        c->socket->disconnect(this);
        delete c;
    }
    m_clients.clear();
    // (our copy of systemd's socket: closing it removes nothing, systemd keeps listening)
    if (m_listenFd >= 0) ::close(m_listenFd);
}

bool HelperServer::listenFd(int fd)
{
    if (fd < 0) return false;
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) return false;
    m_listenFd = fd;
    m_notifier = new QSocketNotifier(qintptr(fd), QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, &HelperServer::acceptActivated);
    return true;
}

void HelperServer::acceptActivated()
{
    while (true) {
        const int c = ::accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (c < 0) return;                                // (EAGAIN: nothing more waiting)
        auto *s = new QLocalSocket(this);
        if (!s->setSocketDescriptor(qintptr(c), QLocalSocket::ConnectedState, QIODevice::ReadWrite)) {
            ::close(c);
            delete s;
            continue;
        }
        adopt(s);
    }
}

bool HelperServer::listenPath(const QString &path)
{
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::WorldAccessOption);
    m_server->setMaxPendingConnections(helper::maxClients);
    connect(m_server, &QLocalServer::newConnection, this, &HelperServer::accept);
    QLocalServer::removeServer(path);
    return m_server->listen(path);
}

void HelperServer::accept()
{
    while (QLocalSocket *s = m_server->nextPendingConnection()) adopt(s);
}

void HelperServer::adopt(QLocalSocket *s)
{
    {
        ucred cr{};
        socklen_t len = sizeof cr;
        const bool known = ::getsockopt(int(s->socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &cr, &len) == 0;
        // A few connections per user: one user can't fill the helper and keep another's solwindd out
        const auto ofUid = std::count_if(m_clients.cbegin(), m_clients.cend(), [&](const Client *x) { return x->uid == cr.uid; });
        if (!known || m_clients.size() >= helper::maxClients || ofUid >= helper::maxPerUid) { s->abort(); s->deleteLater(); return; }
        auto *c = new Client;
        c->socket = s;
        c->lastSeen = now();
        c->uid = cr.uid;
        c->pid = cr.pid;
        m_clients << c;
        connect(s, &QLocalSocket::readyRead, this, [this, c] { read(c); schedule(); });
        connect(s, &QLocalSocket::disconnected, this, [this, c] { drop(c); schedule(); });
        schedule();
    }
}

void HelperServer::drop(Client *c)
{
    if (!m_clients.removeOne(c)) return;
    if (m_lease && m_lease->client == c) endLease(u"the client's connection closed"_s);
    c->socket->disconnect(this);                          // (no signal of it reaches the deleted Client)
    c->socket->deleteLater();
    delete c;
}

void HelperServer::read(Client *c)
{
    c->buffer += c->socket->readAll();
    c->lastSeen = now();
    while (true) {
        const qsizetype nl = c->buffer.indexOf('\n');
        if (nl < 0) break;
        const QByteArray line = c->buffer.left(nl);
        c->buffer.remove(0, nl + 1);
        if (line.size() > helper::maxLine) { c->socket->abort(); return; }
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &pe);
        QJsonObject answer = doc.isObject() ? handle(c, doc.object()) : fail(u"bad-request"_s, u"not a JSON object"_s);
        if (!m_clients.contains(c)) return;                   // (closed while handling)
        c->socket->write(QJsonDocument(answer).toJson(QJsonDocument::Compact) + '\n');
        // A client that doesn't read its answers would make them pile up here: closed
        if (c->socket->bytesToWrite() > helper::maxOutput) { c->socket->abort(); return; }
        if (!c->greeted) { c->socket->disconnectFromServer(); return; }
    }
    if (c->buffer.size() > helper::maxLine) c->socket->abort();   // a line longer than allowed: closed
}

QJsonObject HelperServer::handle(Client *c, const QJsonObject &req)
{
    const QString op = req.value(u"op"_s).toString();
    if (!c->greeted) {
        if (op != u"hello"_s) return fail(u"protocol"_s, u"the first request must be hello"_s);
        if (req.value(u"protocol"_s).toInt(-1) != helper::protocol)
            return fail(u"protocol"_s, u"this helper speaks protocol %1"_s.arg(helper::protocol));
        c->greeted = true;
        return ok({ { u"protocol"_s, helper::protocol } });
    }
    measureGap();                                         // (awake again, a request can come before the next tick)
    if (op == u"claim"_s) return claim(c, req);
    if (op == u"set"_s) return set(c, req, false);
    if (op == u"auto"_s) return set(c, req, true);
    if (op == u"status"_s || op == u"read"_s) {
        // Who holds the fans (uid, pid, program) only for an allowed user or the holder itself; others learn whether
        // they are held
        QString error;
        const auto conf = config(&error);
        const bool allowed = (m_lease && m_lease->client == c) || (conf && conf->allow.contains(uint(c->uid)));
        if (op == u"read"_s) return allowed ? readFans(req.value(u"plugin"_s).toString()) : fail(u"not-allowed"_s, u"uid %1 may not use the fans"_s.arg(c->uid));
        return ok(allowed ? status() : QJsonObject{ { u"lease"_s, m_lease != nullptr } });
    }
    const bool holder = m_lease && m_lease->client == c;
    if (op == u"ping"_s) {
        // (a client whose lease the helper ended learns it here, not only at its next speed)
        if (!holder) return fail(u"no-lease"_s, u"this connection holds no lease"_s);
        m_lease->lastPing = now();
        QJsonObject a{ { u"hot"_s, m_lease->heat.hot } };
        if (m_lease->measure) {
            a.insert(u"measuring"_s, m_lease->measure->stopped.isEmpty());
            if (!m_lease->measure->stopped.isEmpty()) a.insert(u"stopped"_s, m_lease->measure->stopped);
        }
        return ok(a);
    }
    if (op == u"release"_s) {
        if (!holder) return fail(u"no-lease"_s, u"this connection holds no lease"_s);
        return ok({ { u"automatic"_s, endLease(u"released"_s) } });
    }
    return fail(u"bad-request"_s, u"unknown op"_s);
}

std::optional<HelperConfig> HelperServer::config(QString *error) const
{
    QString note;
    auto c = HelperConfig::load(m_opt.configFile, m_opt.owner, error, &note);
    if (!note.isEmpty()) log(note);
    return c;
}

bool HelperServer::testingMark(const QString &id, qint64 *endsInMs) const
{
    return rootfiles::markValid(m_opt.testingDir + u'/' + id, m_opt.owner, m_opt.testingDir, boottime(), endsInMs);
}

std::optional<JsonFanSpec> HelperServer::loadPlugin(const QString &folder, const QString &id, QByteArray *json, QString *code, QString *error) const
{
    if (!validPluginId(id)) { *code = u"not-found"_s; *error = u"no such plugin"_s; return std::nullopt; }
    const QString path = folder + u'/' + id + u".plugin.json"_s;
    if (!QFileInfo::exists(path)) { *code = u"not-found"_s; *error = u"%1 isn't installed for the helper"_s.arg(id); return std::nullopt; }
    if (const QString why = rootfiles::unsafeFile(path, m_opt.owner, folder); !why.isEmpty()) {
        *code = u"bad-config"_s;
        *error = why;
        return std::nullopt;
    }
    const auto text = JsonPluginFile::read(path, error);
    if (!text) { *code = u"bad-config"_s; return std::nullopt; }
    if (json) *json = *text;
    QString why;
    const auto file = JsonPluginFile::parse(*text, id, &why);
    if (!file || file->kind != u"fan"_s) {
        *code = u"bad-config"_s;
        *error = file ? u"not a fan plugin"_s : why;
        return std::nullopt;
    }
    auto spec = JsonFanSpec::parse(file->part, id, &why);
    if (!spec) { *code = u"bad-config"_s; *error = why; return std::nullopt; }
    spec->testing = testingMark(id);
    return spec;
}

// ---------- the lease ----------

QJsonObject HelperServer::claim(Client *c, const QJsonObject &req)
{
    QString error;
    const auto conf = config(&error);
    if (!conf) {
        log(u"no writing: "_s + error);
        return fail(u"bad-config"_s, error);
    }
    if (!conf->allow.contains(uint(c->uid))) return fail(u"not-allowed"_s, u"uid %1 may not write fan speeds"_s.arg(c->uid));
    if (!sessionActive(c->uid)) return fail(u"no-session"_s, u"uid %1 has no active login session"_s.arg(c->uid));
    if (m_lease && m_lease->client != c) return fail(u"busy"_s, u"another client holds the fans"_s);
    const QString id = req.value(u"plugin"_s).toString();
    QByteArray json;
    QString code;
    auto spec = loadPlugin(m_opt.pluginDir, id, &json, &code, &error);
    if (!spec) return fail(code, error);
    const QByteArray sha = QCryptographicHash::hash(json, QCryptographicHash::Sha256).toHex();
    if (req.value(u"sha256"_s).toString().toLatin1() != sha)
        return fail(u"stale-plugin"_s, u"the helper's copy of %1 differs from the client's: restart the client"_s.arg(id));
    if (!spec->mayWrite(m_opt.paths)) return fail(u"not-trusted"_s, u"%1 isn't tested on this laptop"_s.arg(id));
    auto drv = std::make_unique<FanDriver>(*spec, m_opt.paths);
    if (drv->dir().isEmpty()) return fail(u"not-found"_s, u"the driver of %1 isn't there"_s.arg(id));
    if (spec->conflictsNbfc && sysfs::nbfcRuns(m_opt.paths)) return fail(u"nbfc-runs"_s, u"the NBFC service runs"_s);
    const bool measure = req.value(u"measure"_s).toBool();
    if (measure)
        if (const QJsonObject refused = cannotMeasure(*drv, conf->limit); !refused.isEmpty()) return refused;
    if (m_lease) {                                        // (the same client claims again: a fresh lease)
        if (m_lease->plugin == id && m_lease->sha256 == sha && !measure && !m_lease->measure) { m_lease->lastPing = now(); return ok(); }
        endLease(u"claimed again"_s);
    }
    auto l = std::make_unique<Lease>();
    l->client = c;
    l->plugin = id;
    l->json = json;
    l->sha256 = sha;
    const int n = int(drv->spec().fans.size());
    l->pct = QList<int>(n, -1);
    l->asked = QList<int>(n, -1);
    l->written = QList<int>(n, -1);
    l->stuck = QList<bool>(n, false);
    // A hand-back of these fans still being tried goes on under this lease (tick). Not beside it: it would undo the lease's
    // speeds. Not dropped: a client whose fans are on Auto writes nothing. Not tried right here: at the limit it is 100 %
    // first. (One of another plugin with mode files this one doesn't have stays: the client writes its speeds again after it)
    const QStringList files = drv->modeFiles();
    const auto ours = [&](const Held &b) {
        const QStringList theirs = b.drv->modeFiles();
        const bool all = b.drv->dir() == drv->dir() && std::all_of(theirs.begin(), theirs.end(), [&](const QString &f) { return files.contains(f); });
        if (!all) return false;
        if (b.plugin != id) forget(b.plugin);             // (this lease's plugin covers them)
        drv->distrust(b.drv->distrusted());
        return true;
    };
    if (std::erase_if(m_handBacks, [&](const HandingBack &b) { return ours(b.held); }) > 0) l->stuck = notAutomatic(drv->modes());
    // Fans still being watched, or at 100 % because they stood still: that goes on under this lease
    std::erase_if(m_resting, [&](const Resting &r) {
        if (!ours(r.held)) return false;
        l->still = r.still;
        if (r.full) { l->heat.hot = l->rescue = true; l->pct.fill(100); }
        if (r.again) l->lastError = u"not every fan is at 100 % yet"_s;
        return true;
    });
    if (measure) {
        const qint64 at = boottime() / 1000000;
        l->measure = Lease::Measure{ .began = at, .checked = at, .minPercent = spec->minPercent, .fans = QList<Lease::Measure::Fan>(n),
                                     .noTempSince = {}, .stopped = {} };
    }
    Held held{ id, json, std::move(drv) };
    remember(held);
    l->drv = std::move(held.drv);
    l->lastPing = now();
    m_lease = std::move(l);
    log(u"uid %1 (pid %2) holds the fans of %3%4"_s.arg(c->uid).arg(c->pid).arg(id, measure ? u" to measure their lowest speed"_s : QString()));
    return ok(measure ? QJsonObject{ { u"measuring"_s, true } } : QJsonObject{});
}

bool HelperServer::mayWriteNow() const
{
    if (!m_lease) return false;
    JsonFanSpec spec = m_lease->drv->spec();
    spec.testing = testingMark(m_lease->plugin);
    return spec.mayWrite(m_opt.paths);
}

QJsonObject HelperServer::set(Client *c, const QJsonObject &req, bool toAuto)
{
    if (!m_lease || m_lease->client != c) return fail(u"no-lease"_s, u"this connection holds no lease"_s);
    Lease &l = *m_lease;
    const JsonFanSpec &spec = l.drv->spec();
    const QJsonValue fanV = req.value(u"fan"_s);
    const int fan = fanV.toInt(-2);
    if (!fanV.isDouble() || fan < (toAuto ? -1 : 0) || fan >= spec.fans.size())
        return fail(u"bad-fan"_s, u"no such fan"_s);
    if (fan >= 0 && req.value(u"pwm"_s).toString() != spec.fans[fan].pwm)
        return fail(u"bad-fan"_s, u"fan %1 is %2"_s.arg(fan).arg(spec.fans[fan].pwm));
    if (!mayWriteNow()) {
        endLease(u"the plugin may not write any more (its test mode ended)"_s);
        return fail(u"not-trusted"_s, u"the plugin isn't tested on this laptop any more"_s);
    }
    if (toAuto) {
        if (l.rescue) return fail(u"hot"_s, u"the fans stood still on automatic in the heat: 100 % until it is cooler"_s);
        if (fan < 0) { l.pct.fill(-1); l.asked.fill(-1); }
        else l.pct[fan] = l.asked[fan] = -1;
        // (automatic goes at once: never held back)
        if (const QString e = apply(); !e.isEmpty()) return fail(u"write-failed"_s, e);
        return ok();
    }
    const QJsonValue pv = req.value(u"percent"_s);
    const double p = pv.toDouble(-1);
    if (!pv.isDouble() || p != std::floor(p) || p < 0 || p > 100) return fail(u"bad-request"_s, u"percent must be 0-100"_s);
    // (100 % is never refused for the measurement, nor automatic above)
    if (l.measure && p < 100) {
        if (!l.measure->stopped.isEmpty()) return fail(u"measure-over"_s, u"the measurement was stopped (%1): only 100 % or automatic"_s.arg(l.measure->stopped));
        if (!l.measure->low && p < l.measure->minPercent)
            return fail(u"not-yet"_s, u"below %1 % only once every fan was seen turning at 100 %"_s.arg(l.measure->minPercent));
    }
    if (l.heat.hot && p < 100) return fail(u"hot"_s, u"at the temperature limit only 100 % is written"_s);
    if (spec.conflictsNbfc && sysfs::nbfcRuns(m_opt.paths)) return fail(u"nbfc-runs"_s, u"the NBFC service runs"_s);
    l.drv->relocate();                                    // (an RPM target's range is read from the driver's folder)
    const auto value = l.drv->valueOf(fan, int(p));
    if (!value) return fail(u"write-failed"_s, u"the driver doesn't say which speeds this fan takes"_s);
    const int pwm = *value;
    l.pct[fan] = l.asked[fan] = int(p);
    // At most one write a second: a newer speed waits and replaces this one (100 % goes at once)
    if (p < 100 && l.lastApply >= 0 && now() - l.lastApply < helper::applyEveryMs) {
        l.dirty = true;
        return ok({ { u"pwm"_s, pwm }, { u"pending"_s, true } });
    }
    if (const QString e = apply(); !e.isEmpty()) return fail(u"write-failed"_s, e);
    return ok({ { u"pwm"_s, pwm } });
}

QString HelperServer::apply()
{
    Lease &l = *m_lease;
    l.dirty = false;
    l.lastApply = now();
    FanDriver &d = *l.drv;
    d.relocate();
    // (what the mode files say now, not what was written last: another program or the firmware may have changed one)
    QList<FanDriver::Mode> modes = d.modes();
    const bool writable = sysfs::allWritable(d.dir(), d.writeFiles());
    QString error;
    FanDriver::Problem problem = d.apply(l.pct, modes, writable, nbfcBeside(d), &error);
    const QList<int> run = d.runsAt(l.pct);
    // Nothing was written at all: at the limit no fan stays at the speed it had, and automatic needs only the mode files.
    // (Where one fan's write failed, the driver put that one on automatic)
    const bool back = std::all_of(run.begin(), run.end(), [](int p) { return p < 0; });
    if ((l.heat.hot || back) && problem != FanDriver::Problem::None && problem != FanDriver::Problem::WriteFailed && handBackAll(d) && back) {
        problem = FanDriver::Problem::None;
        modes.fill(FanDriver::Mode::Automatic);
    }
    switch (problem) {
    case FanDriver::Problem::None: break;
    case FanDriver::Problem::NotThere: error = u"the driver isn't there"_s; break;
    case FanDriver::Problem::Nbfc: error = u"the NBFC service runs"_s; break;
    case FanDriver::Problem::NotWritable: error = u"the driver's files can't be written"_s; break;
    case FanDriver::Problem::WriteFailed: break;
    }
    if (l.measure)
        for (int i = 0; i < run.size(); ++i) if (l.measure->mustTurn(run[i])) l.measure->fans[i].given = true;
    for (int i = 0; i < run.size(); ++i) l.written[i] = error.isEmpty() && run[i] >= 0 ? d.valueOf(i, run[i]).value_or(-1) : -1;
    const bool wasStuck = l.stuck.contains(true);
    l.stuck = notAutomatic(modes);
    for (int i = 0; i < run.size(); ++i) if (run[i] >= 0) l.stuck[i] = false;
    if (wasStuck && !l.stuck.contains(true)) log(u"the fans of %1 are back to automatic now"_s.arg(l.plugin));
    if (!error.isEmpty()) log(u"writing %1 failed: %2"_s.arg(l.plugin, error));
    else if (back) l.still.watch(now());
    l.lastError = error;
    return error;
}

// Text of a file only root can change, checked again when it is read. What can't be noted is said and no more: a plugin that
// may still write is handed back without it
void HelperServer::remember(const Held &held)
{
    QFile::remove(watchedMark(held.plugin));
    const QString path = m_opt.heldDir + u'/' + held.plugin + u".plugin.json"_s;
    QSaveFile f(path);
    if (QDir().mkpath(QFileInfo(path).path()) && f.open(QIODevice::WriteOnly) && f.write(held.json) == held.json.size()
        && f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther) && f.commit()) return;
    log(u"%1 can't be written (%2): if this helper dies once %3 may not write any more, its fans stay as they are"_s.arg(path, f.errorString(), held.plugin));
}

// (without its mark the copy would say that they are still taken: then rather no copy)
void HelperServer::onlyWatched(const QString &plugin)
{
    if (m_lease && m_lease->plugin == plugin) return;     // (taken again meanwhile)
    if (!QFileInfo::exists(m_opt.heldDir + u'/' + plugin + u".plugin.json"_s)) return;
    const QByteArray mark = rootfiles::markAt(boottime());
    QSaveFile f(watchedMark(plugin));
    if (!f.open(QIODevice::WriteOnly) || f.write(mark) != mark.size()
        || !f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther) || !f.commit()) forget(plugin);
}

void HelperServer::forget(const QString &plugin)
{
    if (m_lease && m_lease->plugin == plugin) return;     // (taken again meanwhile)
    QFile::remove(m_opt.heldDir + u'/' + plugin + u".plugin.json"_s);
    QFile::remove(watchedMark(plugin));
}

bool HelperServer::handBackAll(FanDriver &d)
{
    d.relocate();
    if (!d.sameDriver()) return false;                    // (gone: tried again, it may come back)
    // Every fan, whatever it was last: it may have been set by a write that was answered late
    const QStringList failed = d.handBack();
    for (const QString &f : failed) log(u"handing back failed: "_s + f);
    return failed.isEmpty();
}

bool HelperServer::endLease(const QString &why)
{
    if (!m_lease) return true;
    std::unique_ptr<Lease> l = std::move(m_lease);
    if (l->measure) m_measured = boottime() / 1000000;
    Held held{ l->plugin, l->json, std::move(l->drv) };
    if (l->rescue) {
        log(u"the fans of %1 stay at 100 % until it is cooler: %2"_s.arg(l->plugin, why));
        m_resting.push_back({ std::move(held), {}, true, !l->lastError.isEmpty() });
        return false;
    }
    if (handBackAll(*held.drv)) {
        log(u"the fans of %1 are back to automatic: %2"_s.arg(l->plugin, why));
        rest(std::move(held), l->still);
        return true;
    }
    // Not given back: nothing else would ever try again (the helper doesn't stop, so ExecStopPost doesn't run)
    log(u"the fans of %1 could not all be handed back (%2): tried again every second"_s.arg(l->plugin, why));
    m_handBacks.push_back({ std::move(held), {} });
    return false;
}

// Below the limit: automatic, each second until it takes. At the limit: 100 %, and automatic waits until it is cooler
// (watchResting(), as for fans that stood still), because on some HP boards it stops the fans for up to two minutes. A fan whose
// 100 % can't be written is still tried on automatic, right after it (FanDriver::drive()), and both again each second; once none
// has a speed any more they are given back. Beside NBFC only automatic, in the heat too
void HelperServer::retryHandBacks()
{
    if (m_handBacks.empty()) return;
    QString ignored;
    const auto conf = config(&ignored);
    std::erase_if(m_handBacks, [&](HandingBack &b) {
        const double limit = conf ? conf->limit : helper::maxLimit, cooled = std::min(helper::cooled, limit - helper::hyst);
        leaveIfHidden(b.held);
        b.held.drv->relocate();
        b.heat.look(temperature(*b.held.drv), now(), limit, cooled);
        if (b.heat.hot && !nbfcBeside(*b.held.drv)) {
            Resting r{ .held = std::move(b.held), .still = {}, .cooled = cooled };
            writeFull(r);
            if (!r.again) {
                log(u"%1: at the temperature limit, and not back to automatic yet: 100 % until it is cooler"_s.arg(r.held.plugin));
                m_resting.push_back(std::move(r));
                return true;
            }
            b.held = std::move(r.held);
            if (notAutomatic(b.held.drv->modes()).contains(true)) return false;
        }
        if (!handBackAll(*b.held.drv)) return false;
        log(u"the fans of %1 are back to automatic now"_s.arg(b.held.plugin));
        rest(std::move(b.held));
        return true;
    });
}

// Once a second, whatever the temperature is. (Its /dev is made when it starts. More than 10 s: that many starts are never too
// many for systemd)
void HelperServer::leaveIfHidden(Held &held)
{
    if (held.drv->spec().speed != JsonFanSpec::Speed::Clevo || !clevo::hidden(m_opt.paths)) held.hidden = 0;
    else if (++held.hidden > 10 && !m_lease) {
        log(u"the driver of %1 was loaded again: this helper ends, the next one sees its device"_s.arg(held.plugin));
        leave();
    }
}

void HelperServer::Heat::look(double temp, qint64 at, double limit, double coolAt)
{
    if (std::isfinite(temp)) {
        noTempSince.reset();
        if (temp >= limit) hot = true;
        else if (temp < coolAt) hot = false;
        return;
    }
    if (!noTempSince) noTempSince = at;
    if (at - *noTempSince >= helper::noTempMs) hot = true;
}

bool HelperServer::nbfcBeside(const FanDriver &d) const
{
    return d.spec().conflictsNbfc && sysfs::nbfcRuns(m_opt.paths);
}

QStringList HelperServer::handBackLeftManual()
{
    QStringList done, seen;
    QString why;
    const auto conf = config(&why);
    const bool someoneMayWrite = conf && !conf->allow.isEmpty();
    // The ones it had first: they go back whatever may write now. (On one of a plugin's unsafeBoards too: its automatic may
    // stop the fans there, but they are watched, and at the last speed nobody would do anything)
    std::vector<std::pair<Held, qint64>> watched;         // given back already: and for how many ms still
    for (const QString &folder : { m_opt.heldDir, m_opt.pluginDir }) {
        if (!QFileInfo(folder).isDir()) continue;
        const bool had = folder == m_opt.heldDir;
        for (const PluginPath &p : pluginFiles(folder)) {
            if (!p.json || seen.contains(p.id)) continue;
            QString code, error;
            QByteArray json;
            qint64 endsInMs = 0;
            const bool given = had && QFileInfo::exists(watchedMark(p.id));
            if (given && !rootfiles::markValid(watchedMark(p.id), m_opt.owner, m_opt.heldDir, boottime(), &endsInMs, helper::watchMs * 1000000)) {
                forget(p.id);
                continue;
            }
            const auto spec = loadPlugin(folder, p.id, &json, &code, &error);
            if (!spec) { if (code != u"not-found"_s) log(u"%1: %2"_s.arg(p.id, error)); continue; }
            // (another plugin that may not write never took the fans: a manual mode is another program's)
            if (!had && !spec->mayWrite(m_opt.paths)) continue;
            Held held{ p.id, json, std::make_unique<FanDriver>(*spec, m_opt.paths) };
            if (given) { watched.emplace_back(std::move(held), endsInMs); continue; }
            seen << p.id;
            FanDriver &d = *held.drv;
            // (not given back as far as anyone noted: the helper that died may have been refused, and the file not say so)
            if (had) d.distrust(d.modeFiles());
            const FanDriver::LeftManual left = d.handBackLeftManual();
            for (const QString &m : left.done) done << d.dir() + u'/' + m;
            for (const QString &f : left.failed) log(u"handing back failed, tried again every second: %1/%2"_s.arg(d.dir(), f));
            // (watched whatever they read: a helper that died may have given them back a moment ago, by ExecStopPost. Where
            // nobody may write, it had set none)
            if (!left.failed.isEmpty() || (had && !d.sameDriver())) { m_handBacks.push_back({ std::move(held), {} }); continue; }
            if ((had || someoneMayWrite) && d.sameDriver()) rest(std::move(held));
        }
    }
    for (auto &[held, left] : watched) {
        const QString &id = held.plugin;
        if (std::none_of(m_resting.begin(), m_resting.end(), [&](const Resting &r) { return r.held.plugin == id; })
            && std::none_of(m_handBacks.begin(), m_handBacks.end(), [&](const HandingBack &b) { return b.held.plugin == id; }))
            rest(std::move(held), {}, left);
    }
    for (const QString &f : done) log(u"left by a helper that died, back to automatic: "_s + f);
    schedule();
    return done;
}

// ---------- fans that are the firmware's again ----------

double HelperServer::temperature(const FanDriver &d) const
{
    const QString file = d.spec().temperature == u"cpu"_s ? sysfs::cpuTempFile(m_opt.paths)
                       : d.dir().isEmpty() ? QString() : d.dir() + u'/' + d.spec().temperature;
    return plausibleCelsius(sysfs::readMilliCelsius(file));
}

bool HelperServer::Standstill::seen(const FanDriver &d, double temp, qint64 at)
{
    if (!until) return false;
    if (at >= *until) { until.reset(); since.reset(); return false; }
    if (!(temp >= helper::stillHot) || !d.standsStill()) { since.reset(); return false; }
    if (!since) since = at;
    return at - *since >= helper::stillMs;
}

void HelperServer::rest(Held held, Standstill still, std::optional<qint64> ms)
{
    const auto &fans = held.drv->spec().fans;
    if (std::none_of(fans.begin(), fans.end(), [](const JsonFanSpec::Fan &f) { return !f.rpm.isEmpty(); })) {   // (nothing would show it)
        forget(held.plugin);
        return;
    }
    if (!ms) onlyWatched(held.plugin);
    Resting r{ std::move(held), still, false };
    r.still.watch(now() + ms.value_or(helper::watchMs) - helper::watchMs);
    m_resting.push_back(std::move(r));
}

void HelperServer::watchResting()
{
    const qint64 at = now();
    std::erase_if(m_resting, [&](Resting &r) {
        FanDriver &d = *r.held.drv;
        d.relocate();
        const double t = temperature(d);
        const bool nbfc = nbfcBeside(d);
        if (r.full) {
            leaveIfHidden(r.held);
            const bool cool = t < r.cooled;
            if (!cool && !(r.again && nbfc)) {            // (not all at 100 %, and it can't be written any more: NBFC's)
                if (r.again) writeFull(r);
                return false;
            }
            // (one that failed may have changed something: 100 % is written again should it get hotter)
            if (!handBackAll(d)) { r.again = true; return false; }
            onlyWatched(r.held.plugin);
            log(cool ? u"it is cooler (%1 °C): the fans are back to automatic"_s.arg(t) : u"the NBFC service runs: the fans are back to automatic"_s);
            r.full = false;
            r.still.watch(at);
            return false;
        }
        const bool act = !nbfc && r.still.seen(d, t, at);
        if (nbfc || !r.still.until) { forget(r.held.plugin); return true; }     // (NBFC has them now, or it is over)
        if (!act) return false;
        log(u"the fans stand still on automatic at %1 °C: 100 % until it is cooler"_s.arg(t));
        remember(r.held);
        writeFull(r);
        return false;
    });
}

// (a fan whose write fails is on automatic, the others at 100 %)
void HelperServer::writeFull(Resting &r)
{
    const FanDriver &d = *r.held.drv;
    QList<FanDriver::Mode> modes = d.modes();
    QString error;
    r.full = true;
    r.again = r.held.drv->apply(QList<int>(d.spec().fans.size(), 100), modes, true, false, &error) != FanDriver::Problem::None;
    if (r.again) log(u"writing 100 % failed, tried again every second: "_s + error);
}

// ---------- measuring the lowest speed ----------

QJsonObject HelperServer::cannotMeasure(const FanDriver &d, double limit) const
{
    const auto no = [](const QString &why) { return fail(u"cannot-measure"_s, why); };
    const JsonFanSpec &s = d.spec();
    // (that it is being tested, and not on one of its unsafeBoards, is mayWrite()'s, asked before)
    if (s.trust != JsonFanSpec::Trust::Untested) return no(u"only an untested plugin is measured"_s);
    if (s.speed == JsonFanSpec::Speed::Clevo) return no(u"this driver tells no RPM: nothing shows that a fan stands still"_s);
    if (s.speed != JsonFanSpec::Speed::Pwm) return no(u"only the speed of pwm<N> files is measured"_s);
    if (!s.everyFanShowsItsRpm()) return no(u"every fan needs an \"rpm\" file of its own: nothing else shows that one stands still"_s);
    if (m_lease && m_lease->measure) return fail(u"busy"_s, u"a measurement is going on"_s);
    if (const qint64 left = m_measured ? *m_measured + helper::measurePauseMs - boottime() / 1000000 : 0; left > 0) {
        QJsonObject a = fail(u"wait"_s, u"the last measurement ended less than a minute ago"_s);
        a.insert(u"seconds"_s, (left + 999) / 1000);
        return a;
    }
    const double t = temperature(d);
    if (!std::isfinite(t)) return no(u"the temperature can't be read"_s);
    if (t >= std::min(helper::cooled, limit - helper::hyst)) return fail(u"hot"_s, u"too warm to begin (%1 °C)"_s.arg(t));
    return {};
}

bool HelperServer::measureGap()
{
    if (!m_lease || !m_lease->measure || boottime() / 1000000 - m_lease->measure->checked <= helper::measureGapMs) return false;
    endLease(u"no check for more than 5 s while measuring (a sleep?)"_s);
    return true;
}

void HelperServer::stopMeasuring(const QString &code, const QString &why)
{
    Lease &l = *m_lease;
    log(u"%1: measuring stopped, 100 %: %2"_s.arg(l.plugin, why));
    l.measure->stopped = code;
    l.drv->spec().minPercent = l.measure->minPercent;
    l.pct.fill(100);
    l.asked.fill(100);
    applyOrEnd();
}

void HelperServer::applyOrEnd()
{
    const QString error = apply();
    if (error.isEmpty()) return;
    m_lease->rescue = false;                              // (they don't run at 100 %: nothing to stay at)
    endLease(u"measuring: "_s + error);                   // (automatic, and that again each second until it took)
}

void HelperServer::measureRule()
{
    Lease &l = *m_lease;
    Lease::Measure &m = *l.measure;
    FanDriver &d = *l.drv;
    const qint64 at = boottime() / 1000000, passed = at - std::exchange(m.checked, at);
    QString error;
    const auto conf = config(&error);
    if (!conf) { endLease(u"the config can't be used: "_s + error); return; }
    d.relocate();
    const double t = temperature(d);
    if (!m.stopped.isEmpty()) {
        // For the heat: until it is cool, like fans that stood still on automatic. For a fan that doesn't turn: until the
        // client lets go or the time is over
        if (m.stopped != u"standing"_s ? t < std::min(helper::cooled, conf->limit - helper::hyst) : at - m.began >= helper::measureMs)
            endLease(u"the measurement is over"_s);
        else if (!l.lastError.isEmpty()) applyOrEnd();
        return;
    }
    if (at - m.began >= helper::measureMs) { endLease(u"the measurement took 10 minutes"_s); return; }
    // (on automatic too: a client that goes there just before each check would never be seen in the heat)
    if (t >= std::min(helper::stillHot, conf->limit)) { stopMeasuring(u"hot"_s, u"%1 °C"_s.arg(t)); return; }
    if (std::isfinite(t)) m.noTempSince.reset();
    else if (at - *(m.noTempSince = m.noTempSince.value_or(at)) >= helper::measureNoTempMs) {
        stopMeasuring(u"no-temperature"_s, u"the temperature can't be read"_s);
        return;
    }
    // (an RPM that can't be read counts as a fan that doesn't turn. On automatic that is normal: its time doesn't go on, but
    // only turning sets it back, or a client could keep a fan still by going to automatic for a moment)
    const QList<int> run = d.runsAt(l.pct);
    bool all = true;
    for (int i = 0; i < run.size(); ++i) {
        Lease::Measure::Fan &f = m.fans[i];
        const bool turns = d.rpm(i).value_or(0) > 0, now = m.mustTurn(run[i]), given = std::exchange(f.given, now) || now;
        all = all && turns;
        f.turned = turns ? f.turned + 1 : 0;
        if (f.turned >= helper::measureTurns) f.stillMs = 0;
        else if (!turns && given) f.stillMs += passed;
    }
    if (!m.low && all && l.lastError.isEmpty() && std::all_of(run.begin(), run.end(), [](int p) { return p == 100; })) {
        m.low = true;
        m.fans.fill({ .given = true });
        d.spec().minPercent = std::min(m.minPercent, helper::measureFloor);
        return;
    }
    const auto still = std::find_if(m.fans.begin(), m.fans.end(), [](const auto &f) { return f.stillMs >= helper::measureStillMs; });
    if (still != m.fans.end()) stopMeasuring(u"standing"_s, u"%1 doesn't turn"_s.arg(d.spec().fans[still - m.fans.begin()].name));
}

// ---------- the timers ----------

// NBFC was started meanwhile: no speed is written next to it any more, not even the limit's 100 %, so the fans don't stay at
// the last one. (Those at 100 % for the heat do, until it is cooler: on automatic they may stand still. Not if some aren't
// there: that would have to be written now. Nor those at 100 % because one doesn't turn: NBFC may do better)
bool HelperServer::nbfcRule()
{
    Lease &l = *m_lease;
    const bool forTheHeat = l.heat.hot || (l.measure && !l.measure->stopped.isEmpty() && l.measure->stopped != u"standing"_s);
    if ((forTheHeat && l.lastError.isEmpty()) || std::all_of(l.pct.begin(), l.pct.end(), [](int p) { return p < 0; })
        || !nbfcBeside(*l.drv)) return false;
    l.rescue = false;                                     // (given back all the same)
    endLease(u"the NBFC service runs"_s);
    return true;
}

void HelperServer::hotRule()
{
    Lease &l = *m_lease;
    FanDriver &d = *l.drv;
    d.relocate();                                         // (loaded again, the driver can be another hwmon<n>)
    const double t = temperature(d);
    const qint64 at = now();
    // A fan that should be on automatic and isn't may run at the speed it had: looked after like one with a speed
    const bool stuck = l.stuck.contains(true);
    if (std::all_of(l.pct.begin(), l.pct.end(), [](int p) { return p < 0; })) {
        l.heat.hot = l.rescue = l.still.seen(d, t, at) && !nbfcBeside(d);     // (beside NBFC they are its)
        if (l.rescue) {
            l.heat.noTempSince.reset();
            log(u"%1: the fans stand still on automatic at %2 °C: 100 % until it is cooler"_s.arg(l.plugin).arg(t));
            l.pct.fill(100);
            apply();
            return;
        }
        if (!stuck) { l.heat.noTempSince.reset(); return; }
    } else if (!d.standsStill()) {
        l.still.since.reset();                            // (they turn: the next standstill on automatic is a new one)
    }
    const bool wasHot = l.heat.hot;
    QString error;
    const auto conf = config(&error);
    if (!conf) { endLease(u"the config can't be used: "_s + error); return; }
    l.heat.look(t, at, conf->limit, l.rescue ? helper::cooled : conf->limit - helper::hyst);
    if (!l.heat.hot) {
        l.rescue = false;
        // Let go: the speeds the client asked are written again (a Fixed fan would stay at 100 % otherwise: the client
        // sent its speed and sees no reason to send it again), each second until that took
        if (wasHot && l.pct != l.asked) {
            log(u"%1: below the temperature limit again: back to the speeds asked"_s.arg(l.plugin));
            l.restore = true;
        }
        if (l.restore || stuck) {
            l.pct = l.asked;
            if (apply().isEmpty()) l.restore = false;
        }
        return;
    }
    l.restore = false;
    bool change = false;
    for (int i = 0; i < l.pct.size(); ++i) if (l.pct[i] != 100 && (l.pct[i] >= 0 || l.stuck[i])) { l.pct[i] = 100; change = true; }
    if (change) log(u"%1: at the temperature limit (%2 °C): 100 %"_s.arg(l.plugin).arg(std::isfinite(t) ? QString::number(t) : u"none"_s));
    // (and again each second while the write fails)
    if (change || !l.lastError.isEmpty()) apply();
}

std::optional<qint64> HelperServer::dueIn() const
{
    const qint64 at = now();
    std::optional<qint64> due;
    const auto by = [&](qint64 when) { due = std::min(due.value_or(when), when); };
    for (const Client *c : m_clients)
        if (!m_lease || m_lease->client != c) by(c->lastSeen + helper::idleMs);
    if (m_lease || !m_handBacks.empty() || !m_resting.empty()) by(m_lastCheck < 0 ? at : m_lastCheck + 1000);
    if (m_lease) {
        by(m_lease->lastPing + helper::leaseMs);
        if (m_lease->dirty) by(m_lease->lastApply + helper::applyEveryMs);
    }
    return due ? std::optional(std::max<qint64>(0, *due - at)) : std::nullopt;
}

void HelperServer::schedule()
{
    const auto due = dueIn();
    if (!due) { m_timer.stop(); return; }
    // (a timer can end a moment before its time by now(): then again shortly, never in a busy loop)
    const int in = int(std::clamp<qint64>(*due, 20, helper::idleMs));
    // Only ever brought forward: started again at each request, one that never stops asking (anyone may) would keep
    // putting off the end of the lease and the temperature limit. Too early, tick() finds nothing and it starts again
    if (!m_timer.isActive() || in < m_timer.remainingTime()) m_timer.start(in);
}

void HelperServer::tick()
{
    const qint64 at = now();
    QList<QLocalSocket *> idle;                           // (closing one changes m_clients)
    for (const Client *c : std::as_const(m_clients))
        if ((!m_lease || m_lease->client != c) && at - c->lastSeen >= helper::idleMs) idle << c->socket;
    for (QLocalSocket *s : idle) s->abort();
    if (!m_lease) {
        if ((!m_handBacks.empty() || !m_resting.empty()) && (m_lastCheck < 0 || at - m_lastCheck >= 1000 || at < m_lastCheck)) {
            m_lastCheck = at;
            retryHandBacks();
            watchResting();
        }
        return;
    }
    if (at - m_lease->lastPing >= helper::leaseMs) { endLease(u"no ping for 15 s"_s); return; }
    if (measureGap()) return;
    // The files (test mark, config, temperature) once a second
    if (m_lastCheck < 0 || at - m_lastCheck >= 1000 || at < m_lastCheck) {
        m_lastCheck = at;
        retryHandBacks();
        watchResting();
        if (!m_lease) return;
        if (!mayWriteNow()) { endLease(u"the plugin may not write any more (its test mode ended)"_s); return; }
        // The holder still allowed (solwind helper deny) and still logged in
        QString error;
        const auto conf = config(&error);
        if (conf && !conf->allow.contains(uint(m_lease->client->uid))) { endLease(u"its user isn't allowed any more"_s); return; }
        if (!sessionOpen(m_lease->client->uid)) { endLease(u"its user logged out"_s); return; }
        if (nbfcRule()) return;
        if (m_lease->measure) measureRule();
        if (!m_lease) return;
        hotRule();
        if (!m_lease) return;
    }
    if (m_lease->dirty && at - m_lease->lastApply >= helper::applyEveryMs) apply();
}

QJsonObject HelperServer::readFans(const QString &id)
{
    if (const auto r = m_reads.constFind(id); r != m_reads.cend() && now() - r->at < helper::applyEveryMs) return r->answer;
    QString code, error;
    const auto spec = loadPlugin(m_opt.pluginDir, id, nullptr, &code, &error);
    if (!spec) return fail(code, error);
    if (spec->speed != JsonFanSpec::Speed::Clevo) return fail(u"bad-request"_s, u"the files of %1 can be read by anyone"_s.arg(id));
    const FanDriver d(*spec, m_opt.paths);
    QJsonArray fans;
    QJsonObject answer = d.dir().isEmpty() ? fail(u"no-driver"_s, u"the driver of %1 isn't there"_s.arg(id)) : QJsonObject();
    for (int i = 0; i < d.spec().fans.size() && answer.isEmpty(); ++i) {
        if (const auto said = d.told(i)) fans << QJsonObject{ { u"percent"_s, said->percent }, { u"temp"_s, said->celsius } };
        else answer = fail(u"not-found"_s, u"the driver tells nothing about %1"_s.arg(d.spec().fans[i].pwm));
    }
    if (answer.isEmpty()) answer = ok({ { u"fans"_s, fans } });
    m_reads.insert(id, { now(), answer });
    return answer;
}

QJsonObject HelperServer::status() const
{
    QJsonObject o;
    if (!m_lease) { o.insert(u"lease"_s, QJsonValue::Null); return o; }
    const Lease &l = *m_lease;
    const QString exe = QFileInfo(u"/proc/%1/exe"_s.arg(l.client->pid)).symLinkTarget();
    QJsonArray written;
    for (int w : l.written) written << w;
    QJsonObject lease{ { u"uid"_s, qint64(l.client->uid) }, { u"pid"_s, qint64(l.client->pid) }, { u"exe"_s, exe },
                       { u"plugin"_s, l.plugin }, { u"hot"_s, l.heat.hot }, { u"written"_s, written } };
    if (l.measure) lease.insert(u"measuring"_s, l.measure->stopped.isEmpty());
    qint64 ends = 0;
    if (testingMark(l.plugin, &ends)) lease.insert(u"testingEndsInMs"_s, ends);
    o.insert(u"lease"_s, lease);
    return o;
}
