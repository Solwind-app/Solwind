// solwindd: Solwind's background service. Runs as the user (never as root), owns the D-Bus name solwind.Daemon.
// Restores the saved fan settings and drives the fans through the fan plugin, with the safety limit, max fan,
// profiles and the plugin's service actions; drives the keyboard light through the keyboard plugins; quitting hands
// the fans back.
#include "cli/CallClient.h"
#include "cli/Watch.h"
#include "core/Alerts.h"
#include "core/CoreHost.h"
#include "core/FanController.h"
#include "core/FanState.h"
#include "core/HandBack.h"
#include "core/History.h"
#include "core/I18n.h"
#include "core/KeyboardController.h"
#include "core/NoFanPlugin.h"
#include "core/Notifier.h"
#include "core/PluginLoader.h"
#include "core/Paths.h"
#include "core/Sensors.h"
#include "core/Settings.h"
#include "core/SleepWatch.h"
#include "core/SystemdWatchdog.h"
#include "core/UnixSignals.h"
#include "dbus/BusGuard.h"
#include "dbus/ClientHints.h"
#include "dbus/DBusUtil.h"
#include "dbus/DaemonApi.h"
#include "dbus/FansApi.h"
#include "dbus/KeyboardApi.h"
#include "dbus/SensorsApi.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusError>
#include <QDateTime>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <memory>
#include <optional>

using namespace Qt::StringLiterals;

// Exit codes, as the solwind command uses them: 0 done, 1 error, 3 not started because Solwind already runs
enum Exit { Ok = 0, Error = 1, AlreadyRunning = 3 };

int main(int argc, char **argv)
{
    // The terminal commands' client (bin/solwind): talks to the running solwindd and ends; nothing of the daemon starts
    if (argc >= 2 && (std::strcmp(argv[1], "--call") == 0 || std::strcmp(argv[1], "--get") == 0 || std::strcmp(argv[1], "--fan") == 0)) {
        QCoreApplication client(argc, argv);
        const QStringList a = QCoreApplication::arguments().mid(2);
        if (std::strcmp(argv[1], "--fan") == 0) return CallClient::fan(a);
        return std::strcmp(argv[1], "--call") == 0 ? CallClient::call(a) : CallClient::get(a);
    }
    if (argc >= 2 && std::strcmp(argv[1], "--watch") == 0) return Watch::run(argc, argv);
    // The systemd unit's ExecStopPost, after solwindd has gone: the fan plugin's hand-back, if one was recorded
    if (argc == 2 && std::strcmp(argv[1], "--hand-back") == 0) {
        QCoreApplication once(argc, argv);
        return HandBack::run();
    }
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(u"solwindd"_s);
    QCoreApplication::setApplicationVersion(QStringLiteral(SOLWIND_VERSION));

    QCommandLineParser cli;
    cli.setApplicationDescription(u"Solwind background service (fans and keyboard light). Control it with: solwind"_s);
    cli.addHelpOption();
    cli.addVersionOption();
    cli.process(app);

    // Signals first: a stop request during start-up (systemd stopping it right away) must still end in a clean quit.
    // The handler only queues it; it is acted on once the event loop runs.
    UnixSignals signals_;
    SystemdWatchdog watchdog_;                    // (reads and clears systemd's variables before anything is started)

    const Paths paths = Paths::fromEnvironment();
    Settings settings(paths.settingsDir);
    const bool loaded = settings.load();

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        std::fprintf(stderr, "solwindd: no D-Bus session bus: %s\n", qPrintable(bus.lastError().message()));
        return Error;
    }
    const QString name = QString::fromLatin1(DaemonApi::serviceName);
    DBusUtil::registerTypes();
    I18n i18n;
    i18n.savedLanguage = [&] { return settings.uiLang(); };
    Notifier notifier(bus);
    notifier.enabled = [&] { return settings.notifyOn(u"enabled"_s); };
    ClientHints hints(bus);
    Sensors sensors(paths);
    // The plugins: none is built in. Without a fan plugin that works the fan side runs on NoFanPlugin (no fans,
    // every change refused with that reason); without a keyboard plugin no light is driven.
    CoreHost host(i18n, paths);
    PluginLoader plugins;
    plugins.load(PluginLoader::defaultFolders());
    for (const PluginLoader::Failure &f : plugins.failures())
        std::fprintf(stderr, "solwindd: plugin %s not loaded: %s\n", qPrintable(f.file), qPrintable(f.why));
    for (const QString &f : plugins.turnedOff())
        std::fprintf(stderr, "solwindd: plugin %s is turned off\n", qPrintable(f));
    for (const PluginLoader::Plugin &p : plugins.plugins())
        std::fprintf(stderr, "solwindd: plugin %s %s (%s)\n", qPrintable(p.id), qPrintable(p.version), qPrintable(p.file));
    // (owned here, not by the application: destroyed in the reverse order of what it uses, as the built-in one was)
    QString fanPluginId;
    QStringList recordedHandBack;                 // (before the fan plugin: it outlives every signal of it)
    std::unique_ptr<FanPlugin> fanPlugin(plugins.createFan(host, nullptr, &fanPluginId));
    std::optional<NoFanPlugin> noFan;
    FanPlugin &fan = fanPlugin ? *fanPlugin : noFan.emplace(host, plugins.fanPluginIds());
    FanController fans(fan, i18n);
    fans.gpuTemp = [&] { return sensors.state().gpu(); };
    fans.cpuTemp = [&] { return sensors.state().cpu(); };
    fans.setSafety(std::isfinite(settings.safety()) ? settings.safety() : 90);
    // A fan plugin nobody tested on hardware, which the user tries on this laptop (solwind plugin test): it writes, and
    // that is said at every start, in the log and as a notification
    for (const PluginLoader::Plugin &p : plugins.plugins()) {
        if (p.id != fanPluginId || !p.testing) continue;
        if (fan.trust() != FanPlugin::Trust::Untested) {
            std::fprintf(stderr, "solwindd: %s is marked for testing, but it isn't an untested plugin: the mark changes nothing\n", qPrintable(p.id));
            continue;
        }
        // Writing needs a way to give the fans back after a crash; a plugin without one is never tested this way (the
        // fan helper's plugins have one: the helper itself, which hands back as soon as solwindd's connection closes)
        if (fan.handBackCommand().isEmpty() && !p.viaHelper) {
            std::fprintf(stderr, "solwindd: %s is marked for testing, but it has no hand-back after a crash: it only reads\n", qPrintable(p.id));
            continue;
        }
        fans.setTesting(true);
        std::fprintf(stderr, "solwindd: TESTING the untested fan plugin %s: it writes to the fans. Watch the temperatures; "
                             "solwind %s test %s off ends it\n", qPrintable(p.id), p.viaHelper ? "helper" : "plugin", qPrintable(p.id));
        notifier.send(i18n.t(u"Testing a fan plugin"_s),
                      (p.viaHelper ? i18n.t(u"%1 hasn't been tested on hardware and now drives your fans. Watch the temperatures and the fan speeds; to stop: solwind helper test %1 off"_s)
                                   : i18n.t(u"%1 hasn't been tested on hardware and now drives your fans. Watch the temperatures and the fan speeds; to stop: solwind plugin test %1 off"_s)).arg(p.id),
                      Notifier::Normal, u"dialog-warning"_s, true);
    }
    FanState fanState(fan, fans, settings, i18n, notifier);
    Alerts alerts(fan, fans, i18n, notifier);
    alerts.sensorCpu = [&] { return sensors.state().cpu(); };
    alerts.sensorGpu = [&] { return sensors.state().gpu(); };
    SampleHistory history;
    KeyboardController keyboard(paths, settings, i18n);
    keyboard.setPlugins(plugins.keyboardPlugins());
    SleepWatch sleep(QDBusConnection::systemBus());
    QObject::connect(&sleep, &SleepWatch::goingToSleep, &keyboard, &KeyboardController::goingToSleep);
    QObject::connect(&sleep, &SleepWatch::wokeUp, &keyboard, &KeyboardController::wokeUp);
    KeyboardApi keyboardApi(keyboard, i18n);
    DaemonApi api(paths, settings, i18n, loaded, &hints);
    api.loader = &plugins;
    SensorsApi sensorsApi(sensors);
    FansApi fansApi(fan, fanPluginId, sensors, history, fans, fanState, i18n, settings);
    // The objects first, then the name: a client that sees the name can call them right away
    const struct { const char *path; QObject *obj; } objects[] = {
        { DaemonApi::objectPath, &api }, { SensorsApi::path, &sensorsApi }, { FansApi::path, &fansApi },
        { KeyboardApi::path, &keyboardApi } };
    for (const auto &o : objects) {
        if (!bus.registerObject(QString::fromLatin1(o.path), o.obj,
                                QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals
                                    | QDBusConnection::ExportAllProperties)) {
            std::fprintf(stderr, "solwindd: could not register %s on D-Bus\n", o.path);
            return Error;
        }
    }
    if (!bus.registerService(name)) {
        // Taken: another solwindd runs, and two copies must never drive the fans at once. Any other failure is an
        // error (not 3, which the service doesn't restart after).
        if (bus.interface()->isServiceRegistered(name)) {
            std::fprintf(stderr, "solwindd: already running (the D-Bus name %s is taken)\n", DaemonApi::serviceName);
            return AlreadyRunning;
        }
        std::fprintf(stderr, "solwindd: could not get the D-Bus name %s: %s\n", DaemonApi::serviceName,
                     qPrintable(bus.lastError().message()));
        return Error;
    }
    // The only solwindd from here on: what the unit runs after it has gone (only what this fan plugin needs).
    // Without it a crash would leave the fans at their last manual speed, so they aren't taken over at all
    QString handBackError;
    if (!HandBack::record(fan.handBackCommand(), &handBackError)) {
        std::fprintf(stderr, "solwindd: the fans' hand-back after a crash couldn't be recorded (%s); not starting, so "
                             "the fans stay with the firmware\n", qPrintable(handBackError));
        return Error;
    }
    // A plugin's command can change while it runs (the driver came back as another hwmon<n>): recorded again
    recordedHandBack = fan.handBackCommand();
    QObject::connect(&fan, &FanPlugin::changed, &app, [&] {
        const QStringList now = fan.handBackCommand();
        if (now == recordedHandBack) return;
        QString why;
        if (HandBack::record(now, &why)) recordedHandBack = now;
        else std::fprintf(stderr, "solwindd: the fans' new hand-back couldn't be recorded (%s)\n", qPrintable(why));
    });

    // ---------- quitting ----------
    // However it is asked for: pending settings written, nothing written to the fans any more, the fans Solwind drives
    // back to automatic, then exit. At most 20 s (like the terminal supervisor): a hanging command doesn't keep it.
    bool quitting = false;
    int exitCode = Ok;
    QTimer watchdog;
    watchdog.setSingleShot(true);
    watchdog.setInterval(20000);
    QObject::connect(&watchdog, &QTimer::timeout, &app, [&] {
        // At once, without the destructors: one of them may be waiting for a driver call that hangs (the keyboard's
        // I/O thread). Settings were written when quitting began; the bus name goes with the process.
        std::fprintf(stderr, "solwindd: quitting took more than 20 s (a fan command or a keyboard light that hangs), quitting anyway\n");
        std::fflush(stderr);
        // (the code that was asked for: a quit the user asked for ends with 0, so systemd doesn't start it again;
        // ExecStopPost hands the fans back either way)
        std::_Exit(exitCode);
    });
    auto quit = [&](int code) {
        if (quitting) return;
        quitting = true;
        exitCode = code;
        fan.setQuitting(true);
        settings.flush();
        watchdog.start();
        // The keyboard back to its static colour and the fans back to automatic, side by side (
        // did the keyboard first, and a light that hangs must not keep the fans from being handed back); exit once both
        // are done
        auto left = std::make_shared<int>(2);
        auto oneDone = [&, left] { if (--*left == 0) QCoreApplication::exit(exitCode); };
        keyboard.restoreForQuit(oneDone);
        fans.quit([&, oneDone](const FanController::QuitResult &r) {
            if (r.handBackFailed) {
                // Nothing watches the temperature after this but the firmware's own limits: said even with
                // notifications off, and in the log
                const QString hint = fan.manualHandBack().isEmpty() ? i18n.t(u"Open Solwind, or restart the computer."_s)
                                                                    : fan.manualHandBack();
                std::fprintf(stderr, "solwindd: the fans could not be handed back to automatic control (%s); they may "
                                     "stay at a fixed speed. %s\n", qPrintable(r.error), qPrintable(hint));
                notifier.send(i18n.t(u"Fans may stay at a fixed speed"_s),
                              i18n.t(u"Solwind could not hand the fans back to automatic control (%1)."_s).arg(r.error) + u' ' + hint,
                              Notifier::Critical, u"dialog-warning"_s, true, true);
            }
            if (r.fixedSpeedsSaved && !fan.fixedSpeedsHint().isEmpty()) {
                // The driver sets these again when it starts, with nothing watching the temperature: said even with
                // notifications off, and in the log
                std::fprintf(stderr, "solwindd: %s\n", qPrintable(fan.fixedSpeedsHint()));
                notifier.send(i18n.t(u"Fans may stay at a fixed speed"_s), fan.fixedSpeedsHint(), Notifier::Normal,
                              u"dialog-warning"_s, true, true);
            }
            oneDone();
        });
    };
    QObject::connect(&signals_, &UnixSignals::received, &app, [&](int signo) {
        std::fprintf(stderr, "solwindd: signal %d, quitting\n", signo);
        quit(Ok);
    });
    QObject::connect(&api, &DaemonApi::quitRequested, &app, [&] { quit(Ok); });
    BusGuard guard(bus, name);
    QObject::connect(&guard, &BusGuard::lost, &app, [&](const QString &why) {
        std::fprintf(stderr, "solwindd: %s, quitting\n", qPrintable(why));
        quit(Error);
    });
    // ---------- reading and driving ----------
    PropertyPublisher sensorsProps(bus, QString::fromLatin1(SensorsApi::path), u"solwind.Sensors"_s, &sensorsApi);
    PropertyPublisher fansProps(bus, QString::fromLatin1(FansApi::path), u"solwind.Fans"_s, &fansApi);
    PropertyPublisher keyboardProps(bus, QString::fromLatin1(KeyboardApi::path), u"solwind.Keyboard"_s, &keyboardApi);
    PropertyPublisher daemonProps(bus, QString::fromLatin1(DaemonApi::objectPath), u"solwind.Daemon"_s, &api);
    QObject::connect(&keyboard, &KeyboardController::changed, &app, [&] { keyboardProps.publish(); });
    // How often: fast while a window is open or Solwind drives fans; the sensors are read while
    // the fan page is open, Solwind drives fans in Fixed/Curve mode (the safety limit watches the GPU too), or
    // notifications are on (the critical temperature warning needs them)
    auto pace = [&] {
        const bool window = hints.has(u"window"_s);
        fan.setFast(window || fans.controlling());
        sensors.setFast(window || fans.controlling());
        sensors.setActive(hints.has(u"fans"_s) || fans.needsSensors() || settings.notifyOn(u"enabled"_s));
    };
    QObject::connect(&hints, &ClientHints::changed, &app, pace);
    QObject::connect(&sensors, &Sensors::changed, &app, [&] {
        alerts.update();
        sensorsProps.publish();
        fansProps.publish();
    });
    QObject::connect(&fan, &FanPlugin::changed, &app, [&] { fansProps.publish(); });
    QObject::connect(&fans, &FanController::changed, &app, [&] { pace(); fansProps.publish(); });
    QObject::connect(&fanState, &FanState::changed, &app, [&] { fansProps.publish(); });
    // (the language too: profile labels and keyboard texts are in it)
    QObject::connect(&settings, &Settings::changed, &app, [&] {
        pace();
        fansProps.publish();
        keyboardProps.publish();
        daemonProps.publish();
    });
    // Another config: the old one's settings don't belong to these fans; the new one's are restored on the
    // next read. Emitted inside the status read, before the fans are taken over.
    QObject::connect(&fan, &FanPlugin::configIdChanged, &app, [&] { fans.forgetFans(); fanState.unrestore(); });
    // The firmware took fans back on purpose: left to it, and said (FanPlugin::handedBack)
    QObject::connect(&fan, &FanPlugin::handedBack, &app, [&](int which, const QString &reason) {
        if (fans.quitting()) return;
        std::fprintf(stderr, "solwindd: fan %d handed back by the firmware: %s\n", which, qPrintable(reason));
        fanState.handedBack(which);
        emit fansApi.HandedBack(which, reason);
        notifier.send(i18n.t(u"Fans back on automatic"_s), reason, Notifier::Normal, u"dialog-information"_s);
    });
    QObject::connect(&fan, &FanPlugin::statusRead, &app, [&](bool ok) {
        if (ok) {
            // Max fan's end, the loop, the graph; the saved settings right after (once this read is done)
            fans.checkBoost();
            fans.control();
            QList<double> speeds;
            for (const auto &f : fan.fans()) speeds << f.current;
            const auto &s = history.record(QDateTime::currentMSecsSinceEpoch(), fan.temp(), sensors.state().gpu(), speeds);
            emit fansApi.Sampled(FansApi::sampleMap(s.t, s.cpu, s.gpu, s.fan));
            QTimer::singleShot(0, &fanState, [&] { if (!fans.quitting()) fanState.restore(); });
        }
        alerts.update();
        fansProps.publish();
    });
    api.extraStatus = [&] {
        // (fanPollMs: the fan plugin's reading interval; nbfcPollMs is its name in API 1, kept)
        return QVariantMap{ { u"fanPollMs"_s, fan.interval() }, { u"nbfcPollMs"_s, fan.interval() }, { u"sensorsActive"_s, sensors.active() },
                            { u"sensorsFast"_s, sensors.fast() } };
    };
    pace();
    sensors.start();                              // only now: a second copy that exits with 3 reads nothing
    fan.start();
    keyboard.start();
    watchdog_.start();

    std::fprintf(stderr, "solwindd %s started (settings: %s%s)\n", SOLWIND_VERSION, qPrintable(settings.path()),
                 loaded ? "" : ", not read: defaults");
    const int rc = app.exec();
    settings.flush();
    if (bus.isConnected()) bus.unregisterService(name);
    return rc;
}
