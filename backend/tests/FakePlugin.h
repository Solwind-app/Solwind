#pragma once

// An in-process fan plugin for the core's tests: the state is set by the test, every command is recorded and stays
// pending until the test finishes it (or `autoFinish` answers it at once), reads are simulated with read().

#include "plugins/FanPlugin.h"
#include "plugins/FanService.h"

#include <utility>

#include <QStringList>

class FakePlugin : public FanPlugin
{
    Q_OBJECT
public:
    struct Command {
        QString what;            // "spd 0 40", "auto 1", "auto all", "release"
        Done done;
    };

    // NBFC's kind of plugin, with a service; off: a plugin without one (HP's), and the core's texts don't name NBFC
    struct FakeService : FanService {
        bool bootEnabled() const override { return false; }
        QString message() const override { return QString(); }
        bool messageError() const override { return false; }
        bool adminBusy() const override { return false; }
        void startService() override {}
        void stopService() override {}
        void restartService(bool) override {}
        void setReadOnly(bool) override {}
        void setBoot(bool) override {}
        QString fileConfigId() const override { return QString(); }
        bool noConfig() const override { return false; }
        bool configPending() const override { return false; }
        QStringList configs() const override { return {}; }
        QVariantMap configList() const override { return {}; }
        QList<std::optional<Curve>> configCurves() const override { return {}; }
        QStringList recommended() const override { return {}; }
        void recommend(std::function<void(bool, const QStringList &)>) override {}
        void applyConfig(const QString &) override {}
    } fakeService;
    bool hasService = true;
    FanService *service() override { return hasService ? &fakeService : nullptr; }
    // (with a service it plays NBFC, without one a plain driver)
    QString driverName() const override { return hasService ? QStringLiteral("NBFC") : QString(); }
    QString restartHint() const override { return hasService ? QStringLiteral("Restart it from Solwind or with `sudo systemctl start nbfc_service`.") : QString(); }
    const FanService *service() const override { return hasService ? &fakeService : nullptr; }

    Trust trustLevel = Trust::WriteTested;
    bool isRunning = true, isReadOnly = false, isHolding = false, isQuiet = false;
    QString config = QStringLiteral("TestA");
    double driverTemp = 50;
    QList<Fan> fanList;
    quint64 polls = 0, reads = 0;
    QList<Command> commands;     // pending, in order
    QStringList log;             // every command ever given
    bool autoFinish = false;
    bool fixedSaved = false;     // willRestoreFixedSpeeds' answer

    explicit FakePlugin(int fans = 2)
    {
        for (int i = 0; i < fans; ++i) fanList.append({ QStringLiteral("Fan %1").arg(i + 1), 50, true, false, 30, 30 });
    }

    bool fast = false;
    bool speeds = true;          // false: full speed only
    bool canSetSpeeds() const override { return speeds; }

    QString id() const override { return QStringLiteral("fake"); }
    Trust trust() const override { return trustLevel; }
    void start() override {}
    void setFast(bool on) override { fast = on; }
    int interval() const override { return fast ? 2000 : 5000; }
    bool running() const override { return isRunning; }
    bool readOnly() const override { return isReadOnly; }
    bool holding() const override { return isHolding; }
    bool quiet() const override { return isQuiet; }
    QString configId() const override { return config; }
    double temp() const override { return driverTemp; }
    const QList<Fan> &fans() const override { return fanList; }
    quint64 pollSeq() const override { return polls; }
    quint64 statusSeq() const override { return reads; }
    QString blockedReason(bool withHolding) const override
    {
        if (!isRunning) return QStringLiteral("The NBFC service is not running");
        if (isReadOnly) return QStringLiteral("NBFC is in read-only mode, fan speeds can't be written");
        if (withHolding && isHolding) return QStringLiteral("Waiting for the NBFC service action to finish");
        return QString();
    }

    void add(const QString &what, Done done, const QString &key)
    {
        log << what;
        // A newer command with the same key replaces a waiting one (as the NBFC queue does)
        if (!key.isEmpty())
            for (qsizetype i = 0; i < commands.size(); ++i)
                if (keyOf(commands[i].what) == key) { commands.removeAt(i); break; }
        commands.append({ what, std::move(done) });
        if (autoFinish) finishAll(true);
    }
    // As FanPlugin allows: a newer speed or auto for the same fan replaces one of either kind that hasn't run yet (the
    // replaced one gets no answer, as in CommandQueue). Off: as NBFC's queue, a speed replaces a speed, an auto an auto.
    bool autoReplacesSpeed = false;
    // A driver that answers "auto" with ok but leaves the fan as it is
    bool ignoreAuto = false;
    QString keyOf(const QString &what) const
    {
        const QStringList w = what.split(u' ');
        if ((w[0] == u"spd" || w[0] == u"auto") && autoReplacesSpeed && w[1] != u"all") return QStringLiteral("fan:") + w[1];
        if (w[0] == u"spd") return QStringLiteral("spd:") + w[1];
        if (w[0] == u"auto") return QStringLiteral("auto:") + w[1];
        return QString();
    }
    void setPercent(int fan, int pct, Done done) override
    {
        const QString what = QStringLiteral("spd %1 %2").arg(fan).arg(pct);
        add(what, std::move(done), keyOf(what));
    }
    void setAuto(int fan, Done done) override
    {
        const QString what = QStringLiteral("auto ") + (fan < 0 ? QStringLiteral("all") : QString::number(fan));
        add(what, std::move(done), keyOf(what));
    }
    void releaseAll(Done done) override { add(QStringLiteral("release"), std::move(done), QString()); }
    void willRestoreFixedSpeeds(std::function<void(bool)> done) override { done(fixedSaved); }

    // Finish the first pending command: like the driver, a speed / auto changes the fan's state
    void finishOne(bool ok, const QString &error = QString())
    {
        if (commands.isEmpty()) return;
        Command c = commands.takeFirst();
        if (ok) {
            if (listOnRead) taken << c.what;               // (the list shows it only after the next read)
            else take(c.what);
        }
        if (c.done) c.done(ok, error);
    }
    // like a real plugin, the fan list changes only when the driver is read again (NBFC)
    bool listOnRead = false;
    QStringList taken;
    void take(const QString &what)
    {
        const QStringList w = what.split(u' ');
        if (w[0] == u"spd") { Fan &f = fanList[w[1].toInt()]; f.autoControl = false; f.target = w[2].toDouble(); }
        else if ((w[0] == u"auto" && !ignoreAuto) || w[0] == u"release") {
            for (int i = 0; i < fanList.size(); ++i)
                if (w[0] == u"release" || w[1] == u"all" || w[1].toInt() == i) { fanList[i].autoControl = true; fanList[i].target = 30; }
        }
    }
    void finishAll(bool ok = true) { while (!commands.isEmpty()) finishOne(ok); }
    QStringList pending() const
    {
        QStringList w;
        for (const Command &c : commands) w << c.what;
        return w;
    }

    // A status read: starts (pollSeq) and finishes (statusSeq); the caller runs the controller after it
    void read()
    {
        reads = ++polls;
        for (const QString &w : std::exchange(taken, {})) take(w);
    }
    void readStartedBefore() { ++polls; }          // a read that started now and finishes later
};
