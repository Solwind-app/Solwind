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
#include "core/JsonFan.h"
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

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <memory>
#include <optional>
#include <utility>

using namespace Qt::StringLiterals;

// Exit codes, as the solwind command uses them: 0 done, 1 error, 3 not started because Solwind already runs
enum Exit { Ok = 0, Error = 1, AlreadyRunning = 3 };

namespace {
void say(const QString &line) { std::fprintf(stderr, "solwindd: %s\n", qPrintable(line)); }

// solwindd's parts and what connects them. The members are made in this order and go in the reverse one: a part may only
// use those above it.
class Daemon
{
public:
    // signals, systemd: made first, before anything that can take a while
    Daemon(const QDBusConnection &bus, UnixSignals &signals_, SystemdWatchdog &systemd);
    int run();                             // until it quits; the exit code

private:
    using App = QCoreApplication;
    static I18n speaking(const Settings &settings);
    static std::unique_ptr<PluginLoader> loadPlugins();
    std::unique_ptr<FanPlugin> makeFanPlugin();
    void tryUntestedPlugin();
    Exit takeBus();
    bool recordHandBack();
    void connectQuit();
    void quit(int code);
    void sayFansLeft(const FanController::QuitResult &r);
    void connectParts();
    void connectFans();
    void pace();
    void statusRead(bool ok);

    UnixSignals &m_signals;
    SystemdWatchdog &m_systemd;
    const Paths m_paths = Paths::fromEnvironment();
    Settings m_settings{ m_paths.settingsDir };
    const bool m_loaded = m_settings.load();
    QDBusConnection m_bus;
    const QString m_name = QString::fromLatin1(DaemonApi::serviceName);
    I18n m_i18n = speaking(m_settings);
    Notifier m_notifier{ m_bus };
    ClientHints m_hints{ m_bus };
    Sensors m_sensors{ m_paths };
    CoreHost m_host{ m_i18n, m_paths };
    const std::unique_ptr<PluginLoader> m_plugins = loadPlugins();
    QString m_fanPluginId;                        // "" = none works here
    QStringList m_recordedHandBack;               // (before the fan plugin: it outlives every signal of it)
    const std::unique_ptr<FanPlugin> m_fanPlugin = makeFanPlugin();
    FanPlugin &m_fan = *m_fanPlugin;
    FanController m_fans{ m_fan, m_i18n };
    FanState m_fanState{ m_fan, m_fans, m_settings, m_i18n, m_notifier };
    Alerts m_alerts{ m_fan, m_fans, m_i18n, m_notifier };
    SampleHistory m_history;
    KeyboardController m_keyboard{ m_paths, m_settings, m_i18n };
    SleepWatch m_sleep{ QDBusConnection::systemBus() };
    KeyboardApi m_keyboardApi{ m_keyboard, m_i18n, m_hints };
    DaemonApi m_api{ m_paths, m_settings, m_i18n, m_loaded, &m_hints };
    SensorsApi m_sensorsApi{ m_sensors };
    FansApi m_fansApi{ m_fan, m_fanPluginId, m_sensors, m_history, m_fans, m_fanState, m_i18n, m_settings, m_hints };
    // What clients were last told; from connectParts() on (a publisher starts with the values of that moment)
    struct Published { PropertyPublisher sensors, fans, keyboard, daemon; };
    std::optional<Published> m_told;
    bool m_quitting = false;
    int m_exitCode = Ok;
    QTimer m_quitLimit;
    std::optional<BusGuard> m_guard;              // (once the name is ours)
};

Daemon::Daemon(const QDBusConnection &bus, UnixSignals &signals_, SystemdWatchdog &systemd)
    : m_signals(signals_), m_systemd(systemd), m_bus(bus)
{
    m_notifier.enabled = [this] { return m_settings.notifyOn(u"enabled"_s); };
    m_fans.gpuTemp = [this] { return m_sensors.state().gpu(); };
    m_fans.cpuTemp = [this] { return m_sensors.state().cpu(); };
    m_fans.setSafety(std::isfinite(m_settings.safety()) ? m_settings.safety() : 90);
    m_keyboard.setPlugins(m_plugins->keyboardPlugins());
    m_api.loader = m_plugins.get();
    m_api.extraStatus = [this] {
        // (fanPollMs: the fan plugin's reading interval; nbfcPollMs is its name in API 1, kept)
        return QVariantMap{ { u"fanPollMs"_s, m_fan.interval() }, { u"nbfcPollMs"_s, m_fan.interval() },
                            { u"sensorsActive"_s, m_sensors.active() }, { u"sensorsFast"_s, m_sensors.fast() } };
    };
    tryUntestedPlugin();
}

int Daemon::run()
{
    if (const Exit e = takeBus(); e != Ok) return e;
    if (!recordHandBack()) return Error;
    connectQuit();
    connectParts();
    connectFans();
    pace();
    m_sensors.start();                            // only now: a second copy that exits with 3 reads nothing
    m_fan.start();
    m_keyboard.start();
    m_systemd.start();
    std::fprintf(stderr, "solwindd %s started (settings: %s%s)\n", SOLWIND_VERSION, qPrintable(m_settings.path()),
                 m_loaded ? "" : ", not read: defaults");
    const int rc = App::exec();
    m_settings.flush();
    if (m_bus.isConnected()) m_bus.unregisterService(m_name);
    return rc;
}

// The language chosen in the settings, from the first text on (a plugin may say something while it is made)
I18n Daemon::speaking(const Settings &settings)
{
    I18n i;
    i.savedLanguage = [&settings] { return settings.uiLang(); };
    return i;
}

// ---------- the plugins ----------

// None is built in: without a keyboard plugin no light is driven, without a fan plugin that works the fan side runs on
// NoFanPlugin (no fans, every change refused with that reason)
std::unique_ptr<PluginLoader> Daemon::loadPlugins()
{
    auto l = std::make_unique<PluginLoader>();
    l->load(PluginLoader::defaultFolders());
    for (const PluginLoader::Failure &f : l->failures()) say(u"plugin %1 not loaded: %2"_s.arg(f.file, f.why));
    for (const QString &f : l->turnedOff()) say(u"plugin %1 is turned off"_s.arg(f));
    for (const PluginLoader::Plugin &p : l->plugins()) say(u"plugin %1 %2 (%3)"_s.arg(p.id, p.version, p.file));
    return l;
}

std::unique_ptr<FanPlugin> Daemon::makeFanPlugin()
{
    if (FanPlugin *p = m_plugins->createFan(m_host, nullptr, &m_fanPluginId)) return std::unique_ptr<FanPlugin>(p);
    return std::make_unique<NoFanPlugin>(m_host, m_plugins->fanPluginIds());
}

// A fan plugin nobody tested on hardware, which the user tries on this laptop (solwind plugin test): it writes, and that
// is said at every start, in the log and as a notification
void Daemon::tryUntestedPlugin()
{
    const auto &all = m_plugins->plugins();
    const auto p = std::find_if(all.begin(), all.end(), [this](const auto &x) { return x.id == m_fanPluginId; });
    if (p == all.end() || !p->testing) return;
    if (m_fan.trust() != FanPlugin::Trust::Untested)
        return say(u"%1 is marked for testing, but it isn't an untested plugin: the mark changes nothing"_s.arg(p->id));
    // Writing needs a way to give the fans back after a crash; a plugin without one is never tested this way (the fan
    // helper's plugins have one: the helper itself, which hands back as soon as solwindd's connection closes)
    if (m_fan.handBackCommand().isEmpty() && !p->viaHelper)
        return say(u"%1 is marked for testing, but it has no hand-back after a crash: it only reads"_s.arg(p->id));
    m_fans.setTesting(true);
    say(u"TESTING the untested fan plugin %1: it writes to the fans. Watch the temperatures; solwind %2 test %1 off ends it"_s
            .arg(p->id, p->viaHelper ? u"helper"_s : u"plugin"_s));
    m_notifier.send(m_i18n.t(u"Testing a fan plugin"_s),
                    (p->viaHelper ? m_i18n.t(u"%1 hasn't been tested on hardware and now drives your fans. Watch the temperatures and the fan speeds; to stop: solwind helper test %1 off"_s)
                                  : m_i18n.t(u"%1 hasn't been tested on hardware and now drives your fans. Watch the temperatures and the fan speeds; to stop: solwind plugin test %1 off"_s)).arg(p->id),
                    Notifier::Normal, u"dialog-warning"_s, true);
}

// ---------- the bus and the hand-back ----------

// The objects first, then the name: a client that sees the name can call them right away
Exit Daemon::takeBus()
{
    const std::pair<const char *, QObject *> objects[] = { { DaemonApi::objectPath, &m_api }, { SensorsApi::path, &m_sensorsApi },
                                                           { FansApi::path, &m_fansApi }, { KeyboardApi::path, &m_keyboardApi } };
    for (const auto &[path, object] : objects) {
        if (m_bus.registerObject(QString::fromLatin1(path), object,
                                 QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals
                                     | QDBusConnection::ExportAllProperties)) continue;
        say(u"could not register %1 on D-Bus"_s.arg(QLatin1String(path)));
        return Error;
    }
    if (m_bus.registerService(m_name)) return Ok;
    // Taken: another solwindd runs, and two copies must never drive the fans at once. Any other failure is an error (not
    // 3, which the service doesn't restart after).
    if (m_bus.interface()->isServiceRegistered(m_name)) {
        say(u"already running (the D-Bus name %1 is taken)"_s.arg(m_name));
        return AlreadyRunning;
    }
    say(u"could not get the D-Bus name %1: %2"_s.arg(m_name, m_bus.lastError().message()));
    return Error;
}

// The only solwindd from here on: what the unit runs after it has gone (only what this fan plugin needs). Without it a
// crash would leave the fans at their last manual speed, so they aren't taken over at all
bool Daemon::recordHandBack()
{
    QString error;
    m_recordedHandBack = m_fan.handBackCommand();
    if (!HandBack::record(m_recordedHandBack, &error)) {
        say(u"the fans' hand-back after a crash couldn't be recorded (%1); not starting, so the fans stay with the firmware"_s.arg(error));
        return false;
    }
    // A plugin's command can change while it runs (the driver came back as another hwmon<n>): recorded again
    QObject::connect(&m_fan, &FanPlugin::changed, App::instance(), [this] {
        const QStringList now = m_fan.handBackCommand();
        if (now == m_recordedHandBack) return;
        QString why;
        if (HandBack::record(now, &why)) m_recordedHandBack = now;
        else say(u"the fans' new hand-back couldn't be recorded (%1)"_s.arg(why));
    });
    return true;
}

// ---------- quitting ----------

void Daemon::connectQuit()
{
    m_quitLimit.setSingleShot(true);
    m_quitLimit.setInterval(20000);
    QObject::connect(&m_quitLimit, &QTimer::timeout, App::instance(), [this] {
        // At once, without the destructors: one of them may be waiting for a driver call that hangs (the keyboard's
        // I/O thread). Settings were written when quitting began; the bus name goes with the process.
        say(u"quitting took more than 20 s (a fan command or a keyboard light that hangs), quitting anyway"_s);
        std::fflush(stderr);
        // (the code that was asked for: a quit the user asked for ends with 0, so systemd doesn't start it again;
        // ExecStopPost hands the fans back either way)
        std::_Exit(m_exitCode);
    });
    QObject::connect(&m_signals, &UnixSignals::received, App::instance(), [this](int signo) {
        say(u"signal %1, quitting"_s.arg(signo));
        quit(Ok);
    });
    QObject::connect(&m_api, &DaemonApi::quitRequested, App::instance(), [this] { quit(Ok); });
    m_guard.emplace(m_bus, m_name);
    QObject::connect(&*m_guard, &BusGuard::lost, App::instance(), [this](const QString &why) {
        say(why + u", quitting"_s);
        quit(Error);
    });
}

// However it is asked for: pending settings written, nothing written to the fans any more, the fans Solwind drives back to
// automatic, then exit. At most 20 s (like the terminal supervisor): a hanging command doesn't keep it.
void Daemon::quit(int code)
{
    if (m_quitting) return;
    m_quitting = true;
    m_exitCode = code;
    m_fan.setQuitting(true);
    m_settings.flush();
    m_quitLimit.start();
    // The keyboard back to its static colour and the fans back to automatic, side by side (a light that hangs must not
    // keep the fans from being handed back); exit once both are done
    auto left = std::make_shared<int>(2);
    auto oneDone = [this, left] { if (--*left == 0) App::exit(m_exitCode); };
    m_keyboard.restoreForQuit(oneDone);
    m_fans.quit([this, oneDone](const FanController::QuitResult &r) { sayFansLeft(r); oneDone(); });
}

// What quitting left behind that nothing but the firmware's own limits watches from now on: said even with notifications
// off, and in the log
void Daemon::sayFansLeft(const FanController::QuitResult &r)
{
    const QString title = m_i18n.t(u"Fans may stay at a fixed speed"_s);
    if (r.handBackFailed) {
        const QString hint = m_fan.manualHandBack().isEmpty() ? m_i18n.t(u"Open Solwind, or restart the computer."_s) : m_fan.manualHandBack();
        say(u"the fans could not be handed back to automatic control (%1); they may stay at a fixed speed. %2"_s.arg(r.error, hint));
        m_notifier.send(title, m_i18n.t(u"Solwind could not hand the fans back to automatic control (%1)."_s).arg(r.error) + u' ' + hint,
                        Notifier::Critical, u"dialog-warning"_s, true, true);
    }
    // (the driver sets these again when it starts)
    if (r.fixedSpeedsSaved && !m_fan.fixedSpeedsHint().isEmpty()) {
        say(m_fan.fixedSpeedsHint());
        m_notifier.send(title, m_fan.fixedSpeedsHint(), Notifier::Normal, u"dialog-warning"_s, true, true);
    }
}

// ---------- reading and driving ----------

// How often: fast while a window is open or Solwind drives fans; the sensors are read while the fan page is open, Solwind
// drives fans in Fixed/Curve mode (the safety limit watches the GPU too), or notifications are on (the critical
// temperature warning needs them)
void Daemon::pace()
{
    const bool fast = m_hints.has(u"window"_s) || m_fans.controlling();
    m_fan.setFast(fast);
    m_sensors.setFast(fast);
    m_sensors.setWatched(m_hints.has(u"fans"_s));  // the iGPU's usage costs a look through this user's processes
    m_sensors.setActive(m_hints.has(u"fans"_s) || m_fans.needsSensors() || m_settings.notifyOn(u"enabled"_s));
}

void Daemon::connectParts()
{
    const auto of = [this](const char *path, const QString &iface, const QObject *api) {
        return PropertyPublisher(m_bus, QString::fromLatin1(path), iface, api);
    };
    m_told.emplace(Published{ of(SensorsApi::path, u"solwind.Sensors"_s, &m_sensorsApi), of(FansApi::path, u"solwind.Fans"_s, &m_fansApi),
                              of(KeyboardApi::path, u"solwind.Keyboard"_s, &m_keyboardApi),
                              of(DaemonApi::objectPath, u"solwind.Daemon"_s, &m_api) });
    QObject *app = App::instance();
    QObject::connect(&m_sleep, &SleepWatch::goingToSleep, &m_keyboard, &KeyboardController::goingToSleep);
    QObject::connect(&m_sleep, &SleepWatch::wokeUp, &m_keyboard, &KeyboardController::wokeUp);
    QObject::connect(&m_sleep, &SleepWatch::wokeUp, &m_fans, &FanController::wokeUp);
    if (auto *json = qobject_cast<JsonFan *>(&m_fan); json && json->restsInSleep()) {
        m_sleep.hold(true);
        QObject::connect(&m_sleep, &SleepWatch::goingToSleep, json, [this, json] { json->goingToSleep([this] { m_sleep.hold(false); }); });
        QObject::connect(&m_sleep, &SleepWatch::wokeUp, json, [this, json] { m_sleep.hold(true); json->wokeUp(); });
    }
    QObject::connect(&m_keyboard, &KeyboardController::changed, app, [this] { m_told->keyboard.publish(); });
    QObject::connect(&m_hints, &ClientHints::changed, app, [this] { pace(); });
    QObject::connect(&m_sensors, &Sensors::changed, app, [this] {
        m_alerts.update();
        m_told->sensors.publish();
        m_told->fans.publish();
    });
    // (the language too: profile labels and keyboard texts are in it)
    QObject::connect(&m_settings, &Settings::changed, app, [this] {
        pace();
        m_told->fans.publish();
        m_told->keyboard.publish();
        m_told->daemon.publish();
    });
}

void Daemon::connectFans()
{
    QObject *app = App::instance();
    QObject::connect(&m_fan, &FanPlugin::changed, app, [this] { m_told->fans.publish(); });
    QObject::connect(&m_fans, &FanController::changed, app, [this] { pace(); m_told->fans.publish(); });
    QObject::connect(&m_fanState, &FanState::changed, app, [this] { m_told->fans.publish(); });
    // Another config: the old one's settings don't belong to these fans; the new one's are restored on the next read.
    // Emitted inside the status read, before the fans are taken over.
    QObject::connect(&m_fan, &FanPlugin::configIdChanged, app, [this] { m_fans.forgetFans(); m_fanState.unrestore(); });
    // The firmware took fans back on purpose: left to it, and said (FanPlugin::handedBack)
    QObject::connect(&m_fan, &FanPlugin::handedBack, app, [this](int which, const QString &reason) {
        if (m_fans.quitting()) return;
        say(u"fan %1 handed back by the firmware: %2"_s.arg(QString::number(which), reason));
        m_fanState.handedBack(which);
        emit m_fansApi.HandedBack(which, reason);
        m_notifier.send(m_i18n.t(u"Fans back on automatic"_s), reason, Notifier::Normal, u"dialog-information"_s);
    });
    QObject::connect(&m_fan, &FanPlugin::statusRead, app, [this](bool ok) { statusRead(ok); });
}

void Daemon::statusRead(bool ok)
{
    if (ok) {
        // Max fan's end, the loop, the graph; the saved settings right after (once this read is done)
        m_fans.checkBoost();
        m_fans.control();
        QList<double> speeds;
        for (const auto &f : m_fan.fans()) speeds << f.current;
        const auto &s = m_history.record(QDateTime::currentMSecsSinceEpoch(), m_fan.temp(), m_sensors.state().gpu(), speeds);
        emit m_fansApi.Sampled(FansApi::sampleMap(s.t, s.cpu, s.gpu, s.fan));
        QTimer::singleShot(0, &m_fanState, [this] { if (!m_fans.quitting()) m_fanState.restore(); });
    }
    m_alerts.update();
    m_told->fans.publish();
}
} // namespace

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
    SystemdWatchdog systemd;                      // (reads and clears systemd's variables before anything is started)
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        say(u"no D-Bus session bus: "_s + bus.lastError().message());
        return Error;
    }
    DBusUtil::registerTypes();
    return Daemon(bus, signals_, systemd).run();
}
