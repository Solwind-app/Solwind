#pragma once

#include "NbfcParse.h"
#include "core/Cmd.h"
#include "core/CommandQueue.h"
#include "core/Paths.h"

#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>

#include <functional>

// NBFC-Linux, the read side: the service's status every 2 s / 5 s, which config is in use, the config list and the
// selected config's curves, start-on-boot, recommendations. The same reading rules as the QML
// app of Solwind 0.5. Nothing here changes a fan speed, the service or a file; NbfcPlugin adds
// that on top (its fan commands have a queue of their own here).
class NbfcMonitor : public QObject
{
    Q_OBJECT
public:
    explicit NbfcMonitor(const Paths &paths, QObject *parent = nullptr);

    void start();                         // first status read now, config list, boot state, nbfc.json watch
    void setFast(bool on);                // 2 s while a window is open or Solwind drives fans, else 5 s
    void pollNow() { poll(); }            // a status read now (skipped if one is running)
    int interval() const { return m_timer.interval(); }

    // `nbfc config -r`: ok = it ran; found = the known configs it names (also kept in recommended())
    void recommend(std::function<void(bool ok, const QStringList &found)> done);
    void refreshBoot();                   // systemctl is-enabled nbfc_service

    // The queue of the fan commands (NbfcPlugin's `nbfc set`), one after another. Nothing else goes into it: a speed or a
    // hand-back never waits for a slow lookup
    CommandQueue &queue() { return m_queue; }
    // While this says so (an admin action, quitting), a lost service is not reported yet
    std::function<bool()> lostHeld;
    void setUserStopped() { m_userStopped = true; }             // after a successful `nbfc stop`
    void clearLost() { m_userStopped = false; m_lostPending = false; }   // startService
    void setReadOnlyWanted(bool on);                            // until the next status read says otherwise

    // ---------- state ----------
    bool running() const { return m_running; }
    bool readOnly() const { return m_readOnly; }
    double temp() const { return m_temp; }
    const QList<Nbfc::FanStatus> &fans() const { return m_fans; }
    QString configId() const { return m_configId; }
    QString fileConfigId() const { return m_fileConfigId; }
    QString serviceConfigId() const { return m_serviceConfigId; }
    bool configRead() const { return m_configRead; }
    bool noConfig() const { return m_configRead && m_fileConfigId.isEmpty() && m_configId.isEmpty(); }
    bool configPending() const
    {
        return m_running && !m_fileConfigId.isEmpty() && !m_serviceConfigId.isEmpty() && m_fileConfigId != m_serviceConfigId;
    }
    bool bootEnabled() const { return m_bootEnabled; }
    const QStringList &configs() const { return m_configs; }
    const QList<std::optional<Nbfc::ConfigCurve>> &configCurves() const { return m_curves; }
    const QStringList &recommended() const { return m_recommended; }
    // Where the config list came from, for the client's note: the folders that had configs, and
    // `nbfc config -l`'s exit code (-1 = not run yet), first output line and number of configs
    const QStringList &configDirsUsed() const { return m_cfgDirs; }
    const QStringList &configsFromDirs() const { return m_cfgFromDir; }
    const QStringList &configsFromCli() const { return m_cfgFromCli; }
    int cliListCode() const { return m_cliCode; }
    QString cliListLine() const { return m_cliLine; }
    // "Did NBFC see it yet?" is judged by counting status reads
    quint64 pollSeq() const { return m_pollSeq; }
    quint64 statusSeq() const { return m_statusSeq; }

signals:
    void statusRead(bool ok);             // after every status read
    void changed();                       // something above changed
    void configIdChanged();
    void serviceLost();                   // a running service stopped unexpectedly

private:
    void poll();
    void onStatus(quint64 seq, int code, const QByteArray &out, const QByteArray &err);
    void updateConfigId();
    void readNbfcJson();
    void watchNbfcJson();
    void loadConfigs();
    void listConfigDirs();
    void watchConfigDirs();
    void mergeConfigs();
    void loadConfigCurves();

    Paths m_paths;
    QString m_nbfcJson;
    Cmd m_status;                         // its own runner: a poll while one runs is skipped
    CommandQueue m_queue;                 // the fan commands
    // What is only looked up: nbfc config -l and -r, systemctl is-enabled. One may run beside a fan command: they read the
    // config folders, the support file and DMI, take no lock and don't talk to NBFC's service, which is all that a fan
    // command does (src/client/cmd_config.c, config_files.c and cmd_set.c of NBFC-Linux 1.3.0; -l is the same in 0.5.6)
    CommandQueue m_lookups;
    QTimer m_timer;
    QTimer m_jsonDebounce;
    QTimer m_dirsDebounce;
    QFileSystemWatcher m_watcher;

    bool m_running = false;
    bool m_readOnly = false;
    double m_temp = Nbfc::NaN;
    QList<Nbfc::FanStatus> m_fans;
    QString m_configId, m_fileConfigId, m_serviceConfigId;
    int m_failedPolls = 0;
    bool m_configRead = false;
    bool m_lostPending = false;
    bool m_userStopped = false;           // set by a successful stop (phase 3)
    bool m_logged = false;
    quint64 m_pollSeq = 0, m_statusSeq = 0;

    bool m_bootEnabled = false;
    QStringList m_cfgFromCli, m_cfgFromDir, m_cfgDirs, m_configs, m_recommended;
    int m_cliCode = -1;
    QString m_cliLine;
    QList<std::optional<Nbfc::ConfigCurve>> m_curves;
    QList<std::function<void(bool, const QStringList &)>> m_recWaiters;
};
