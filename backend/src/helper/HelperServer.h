#pragma once

// solwind-helper (docs/HELPER.md): the only process that writes fan files. It runs as root, listens on a unix socket,
// lets one allowed client at a time hold a lease and write through root-owned JSON fan plugins, and applies four rules
// itself: only the plugin's files and values, the fans back to automatic when the client goes (closed connection or
// 15 s without a ping), 100 % at the hard temperature limit, one writer. And it looks after fans it gave back: some
// firmwares leave them standing still for a while, however hot it gets.

#include "core/Paths.h"
#include "fan/FanDriver.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include <sys/types.h>

class QLocalServer;
class QLocalSocket;

struct HelperOptions {
    Paths paths;               // sysRoot / nbfcRoot: "" = the real ones
    QString pluginDir;         // /etc/solwind/plugins
    QString configFile;        // /etc/solwind/helper.conf
    QString testingDir;        // /run/solwind/testing
    uid_t owner = 0;           // the files above must belong to it: the helper's own user (root)
    // The environment the tests give (the service sets none of it): SOLWIND_SYS, SOLWIND_NBFC_ROOT,
    // SOLWIND_HELPER_PLUGINS, SOLWIND_HELPER_CONFIG, SOLWIND_HELPER_TESTING
    static HelperOptions fromEnvironment();
};

// /etc/solwind/helper.conf: {"allow": [<uid>, ...], "limit": <°C>}. Anything wrong with it: nobody writes.
struct HelperConfig {
    QList<uint> allow;
    double limit = 95;
    static std::optional<HelperConfig> load(const QString &path, uid_t owner, QString *error, QString *note);
};

namespace helper {
constexpr int protocol = 1;
constexpr qint64 leaseMs = 15000;          // without a ping for this long: every fan back to automatic
constexpr qint64 noTempMs = 15000;         // a fan Solwind set, no temperature for this long: 100 %
constexpr qint64 applyEveryMs = 1000;      // speeds written at most this often (newer ones wait and replace)
constexpr double maxLimit = 95, hyst = 3;
// Fans given back to the firmware are watched this long: on some HP boards the driver's "automatic" stops them for up to
// two minutes (Solwind-plugins' HARDWARE.md; measured on 8BBD: 124 s, and a growing load takes the CPU from 75 to 93 °C
// in under half a minute). Standing still at stillHot °C for stillMs: 100 % until below cooled °C
constexpr qint64 watchMs = 180000, stillMs = 5000;
constexpr double stillHot = 75, cooled = 60;
// Measuring the lowest safe speed of an untested plugin (claim's "measure", solwind plugin measure): the plugin's
// minPercent gives way down to measureFloor % (never a higher floor than its own), and until the measurement ends these
// hold whatever the client does. A fan given a speed that doesn't turn for measureStillMs in all (only measureTurns checks
// in a row that see it turn set that back), or stillHot °C, or no temperature for measureNoTempMs, on automatic too: 100 %.
// measureMs after its start, or a gap of more than measureGapMs between two checks (the computer slept, the helper hung):
// automatic. The next measurement, whoever's, begins measurePauseMs after the last one at the earliest: a new one starts
// all of these again. All in CLOCK_BOOTTIME, which counts a sleep. The times are design values, chosen for these reasons
// and not measured on a fan: a fan needs seconds to start from a standstill; one reading that fails is no reason yet; the
// whole measurement takes some minutes; the checks are a second apart
constexpr int measureFloor = 30;
constexpr qint64 measureStillMs = 10000, measureNoTempMs = 3000, measureMs = 600000, measureGapMs = 5000, measurePauseMs = 60000;
constexpr int measureTurns = 3;
constexpr int maxLine = 4096, maxClients = 64, maxPerUid = 4;
constexpr qint64 maxOutput = 64 * 1024;   // replies a client doesn't read: closed beyond this
constexpr qint64 idleMs = 60000;           // a connection without the lease that says nothing for this long is closed
}

class HelperServer : public QObject
{
    Q_OBJECT
public:
    explicit HelperServer(HelperOptions options, QObject *parent = nullptr);
    ~HelperServer() override;

    // Socket activation (the fd systemd passed) or a path of its own (tests, a manual start)
    bool listenFd(int fd);
    bool listenPath(const QString &path);
    // At start: every mode file of a plugin that may write here, found on manual (left by a helper that died), goes to
    // automatic. Also what --hand-back does. Returns the files written.
    QStringList handBackLeftManual();
    // Every fan of the lease back to automatic and the lease ends (quitting)
    void endLease(const QString &why);

    // For the tests: the clocks and the session check, and one tick of the timers
    std::function<qint64()> now;               // ms, monotonic
    std::function<qint64()> boottime;          // ns, CLOCK_BOOTTIME
    std::function<bool(uid_t)> sessionActive;  // sd_uid_get_state(uid) == "active" (to claim)
    std::function<bool(uid_t)> sessionOpen;    // ... "active" or "online": still logged in (to keep the lease)
    void tick();
    // ms until tick() has something to do: a lease or a hand-back being tried is looked at once a second, a waiting speed
    // and the end of a lease at their time, a silent connection after its minute. nullopt: nothing, and no timer runs
    std::optional<qint64> dueIn() const;
    bool hasLease() const { return m_lease != nullptr; }

private:
    void schedule();                           // the timer to dueIn(): after everything that can change it
    struct Client;
    struct Lease;
    void accept();
    void acceptActivated();                    // connections on systemd's socket
    void adopt(QLocalSocket *s);               // a new connection: its user, limits, signals
    void read(Client *c);
    void drop(Client *c);
    QJsonObject handle(Client *c, const QJsonObject &req);
    QJsonObject claim(Client *c, const QJsonObject &req);
    QJsonObject set(Client *c, const QJsonObject &req, bool toAuto);
    QJsonObject status() const;
    // The plugin's file, checked and read; its spec with the test mark applied
    std::optional<JsonFanSpec> loadPlugin(const QString &id, QByteArray *sha256, QString *code, QString *error) const;
    std::optional<HelperConfig> config(QString *error) const;
    bool testingMark(const QString &id, qint64 *endsInMs = nullptr) const;
    bool mayWriteNow() const;                  // the lease's plugin may still write (its test mode may have ended)
    // Writes the lease's speeds now ("" or what went wrong)
    QString apply();
    bool handBackAll(FanDriver &d);            // every mode file to automatic; false: one write failed
    void retryHandBacks();                     // the ones that failed, again (each second, until they took)
    void hotRule();
    // Measuring (helper::measureFloor): the claim's own conditions (empty, or the refusal), its rules, once a second
    QJsonObject cannotMeasure(const FanDriver &d, double limit) const;
    void measureRule();
    void stopMeasuring(const QString &code, const QString &why);   // 100 %, and the plugin's own lowest speed again
    void applyOrEnd();                         // never left at a measured speed: what can't be written ends the lease
    bool measureGap();                         // too long since the last check: the lease has ended, the fans are back
    double temperature(const FanDriver &d) const;   // what the plugin goes by, °C; NaN if it can't be read or can't be true
    // Watches fans that are the firmware's again (helper::watchMs)
    struct Standstill {
        std::optional<qint64> until, since;
        void watch(qint64 at) { until = at + helper::watchMs; since.reset(); }
        bool seen(const FanDriver &d, double temp, qint64 at);   // they stand still in the heat, long enough to act
    };
    struct Resting { std::unique_ptr<FanDriver> drv; Standstill still; bool full = false; };   // full: at 100 % again
    void rest(std::unique_ptr<FanDriver> d);   // given back, nobody holds them: watched
    void watchResting();

    HelperOptions m_opt;
    QLocalServer *m_server = nullptr;
    // Socket activation: systemd's socket, accepted here (not by a QLocalServer: closing one removes the socket file,
    // which is systemd's, and nobody could connect after a restart)
    int m_listenFd = -1;
    class QSocketNotifier *m_notifier = nullptr;
    QList<Client *> m_clients;
    std::unique_ptr<Lease> m_lease;
    std::optional<qint64> m_measured;          // ms of CLOCK_BOOTTIME: the last measurement ended
    QTimer m_timer;
    qint64 m_lastCheck = -1;                   // when the files were checked last (tick)
    std::vector<std::unique_ptr<FanDriver>> m_handBacks;   // hand-backs that failed: tried again
    std::vector<Resting> m_resting;
};
