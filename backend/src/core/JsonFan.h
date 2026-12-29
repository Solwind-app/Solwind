#pragma once

#include "fan/FanDriver.h"
#include "fan/JsonFanSpec.h"
#include "plugins/FanPlugin.h"
#include "plugins/PluginHost.h"

#include <QTimer>

#include <functional>
#include <limits>
#include <optional>

class HelperClient;

// The fans a JsonFanSpec describes (fan/JsonFanSpec.h): read in place. Written in place (fan/FanDriver.h), or - a plugin
// installed for solwind-helper - through the helper's socket (HelperClient): one lease, a ping after every read and the
// control round that follows it (so a hung loop stops the pings and the helper hands the fans back), answers in order.
// Either way commands run in the order they come.
class JsonFan : public FanPlugin
{
    Q_OBJECT
public:
    // viaHelperSha256 non-empty: the plugin is the helper's, written through it
    JsonFan(QString id, JsonFanSpec spec, const PluginHost &host, QObject *parent = nullptr, QByteArray viaHelperSha256 = {});
    static QString find(const JsonFanSpec &spec, const Paths &paths) { return FanDriver::find(spec, paths); }

    // A fan at half its speed or more whose rpm file reads 0 for this long (and 3 reads) is handed back (tests change it)
    qint64 notTurningMs = 15000;
    std::function<qint64()> now;           // ms, steady (tests)
    // The fans go back before the computer sleeps and aren't taken again until it wakes, if the driver needs it
    // (TUXEDO's program does it, tuxedo-control-center a28e9aa, FanControlTuxedoIO.ts 150: some devices wake with fast fans)
    bool restsInSleep() const { return m_spec.speed == JsonFanSpec::Speed::Clevo; }
    void goingToSleep(const std::function<void()> &done);     // done: the helper gave them back, or has nothing to give
    void wokeUp() { m_asleep = false; poll(); }
    void readNow() { poll(); }             // one status read now (tests)
    // Why it doesn't write (WriteBlocked): through the fan helper, its last refusal (HelperClient's codes), NBFC running
    bool viaHelper() const { return !m_helperSha.isEmpty(); }
    QString helperCode() const { return m_helperCode; }
    bool nbfcBlocks() const { return m_nbfc; }
    // Its driver is there, but the fan helper, which alone can read it, hasn't told what the fans do (helperCode()), or the
    // plugin isn't installed for it
    bool unread() const { return !m_drv.dir().isEmpty() && !told(); }
    bool filesWritable() const { return m_writable; }     // (through the fan helper: it holds the fans)
    // A fan asked to be automatic that runs at another fan's speed: one mode file for all fans, and another one has a
    // speed (Fans.Fans "linked"; as of the last read)
    bool linked(int fan) const { return m_linked.value(fan, false); }
    int minPercent(int fan) const { return m_lowest.value(fan); }   // no lower speed is written (Fans.Fans "min")
    // Where the fan's RPM is: the driver's hwmon name and its fan<N>_input there ("": the plugin names none)
    QString hwmonName() const { return m_spec.rpmHwmon.isEmpty() ? m_spec.hwmonName : m_spec.rpmHwmon; }
    QString rpmFile(int fan) const { return m_spec.fans.value(fan).rpm; }

    // The driver's automatic is known to stop the fans on this board: it only reads (JsonFanSpec::unsafeBoards)
    bool unsafeHere() const { return m_spec.unsafeHere(m_host.paths()); }
    bool boardUnnamed() const;
    bool fourthFanUnknown() const { return m_spec.fourthFanUnknown(m_host.paths()); }

    QString id() const override { return m_id; }
    bool canSetSpeeds() const override { return m_spec.speed != JsonFanSpec::Speed::Full; }
    Trust trust() const override;
    void start() override;
    void setFast(bool fast) override;
    int interval() const override { return m_timer.interval(); }
    bool running() const override { return !m_drv.dir().isEmpty() && told(); }
    bool readOnly() const override { return !m_writable || m_nbfc; }
    bool holding() const override { return false; }
    bool quiet() const override { return false; }
    QString configId() const override { return m_config; }
    double temp() const override { return m_temp; }
    const QList<Fan> &fans() const override { return m_fans; }
    quint64 pollSeq() const override { return m_seq; }
    quint64 statusSeq() const override { return m_seq; }
    QString blockedReason(bool withHolding = true) const override;
    void setPercent(int fan, int pct, Done done) override;
    void setAuto(int fan, Done done) override;
    void releaseAll(Done done) override;
    QStringList handBackCommand() const override;
    void willRestoreFixedSpeeds(std::function<void(bool)> done) override { if (done) done(false); }

private:
    void poll();
    // its steps
    void nameFans();
    void askHelper();                      // what the fans do now: m_told, for the next read
    bool told() const { return m_spec.speed != JsonFanSpec::Speed::Clevo || !m_told.isEmpty(); }
    bool writableNow() const;
    QList<int> takenByFirmware();
    void readFans(bool up);
    void giveUpOn(const QList<int> &still);
    void leaveToNbfc();
    QString apply();                       // writes m_pct; "" or what went wrong
    void change(const std::function<void()> &what, const Done &done);
    // Through the helper: pct -1 = automatic, fan -1 = all
    void helperChange(int fan, int pct, const Done &done);
    void claim();                          // the lease, if it isn't held or asked for
    QString helperReason() const;          // why the helper doesn't take speeds now
    // Fans given half their speed or more that read 0 RPM for notTurningMs: their position (they are given back by the caller)
    QList<int> notTurning();
    bool manual(int fan) const;            // it runs at a speed Solwind set, as far as the driver tells
    void finish(const Done &done, const QString &error);

    const QString m_id;
    FanDriver m_drv;
    const JsonFanSpec &m_spec;             // (m_drv's)
    const PluginHost &m_host;
    QString m_tempFile, m_config;
    QTimer m_timer;
    QList<Fan> m_fans;
    QList<int> m_pct;                      // what was asked, per fan: -1 automatic
    QList<FanDriver::Told> m_told;         // Speed::Clevo: the helper's last answer, per fan; empty: none
    std::optional<qint64> m_askedAt;       // ... and since when it owes the next one
    bool m_asleep = false;                 // (goingToSleep)
    int m_sleeps = 0;                      // ... how often: an answer that comes after waking up is for no other sleep
    QList<bool> m_linked;                  // (linked(), per fan)
    QList<int> m_lowest;                   // (minPercent(), per fan)
    std::optional<qint64> m_speedAt;       // when a speed was last given to the driver or the fan helper
    QList<FanDriver::Mode> m_mode;         // per fan, as last read or written
    double m_temp = std::numeric_limits<double>::quiet_NaN();
    bool m_writable = false, m_nbfc = false, m_up = false;
    const QByteArray m_helperSha;          // "" = written in place
    HelperClient *m_helper = nullptr;
    QString m_helperCode, m_helperError, m_holder;   // the last claim's refusal (m_holder: who holds the fans)
    quint64 m_seq = 0;
    QList<std::optional<qint64>> m_stillSince;   // per fan: since when it reads 0 RPM at a speed
    QList<int> m_stillReads;
};
