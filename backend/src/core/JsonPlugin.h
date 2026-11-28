#pragma once

#include "plugins/FanPlugin.h"
#include "plugins/KeyboardPlugin.h"
#include "plugins/PluginHost.h"
#include "plugins/SolwindPlugin.h"

#include <QJsonObject>
#include <QTimer>

#include <limits>
#include <memory>

// Plugins written as a JSON file instead of C++ (docs/PLUGINS.md "JSON plugins"): <Brand>/<name>.plugin.json in a
// plugin folder. The file only describes which driver files to use; the code that reads and writes them is this one,
// inside solwindd, and every rule of a C++ plugin applies: the same file safety checks when it is loaded, the core's
// safety limit, a lower speed limit, handing the fans back after a crash, trust levels. A JSON plugin can only name
// files inside the one hwmon driver folder it matched (fans) or the keyboard lights detection found (keyboard): a file
// name is a plain name, never a path.
//
// Schema 1, common fields: "solwind": 1, "id": "<Brand>/<name>" (its path in the plugin folder), "kind": "fan" |
// "keyboard", "version", "description", "module" (the driver it is for), "priority" (lower = asked first, default
// 100). Kind fan: "fan" {...}; kind keyboard: "keyboard" {...} (see JsonFanSpec / JsonKeyboardSpec).

// "keyboard": { "backend": "<Keyboard.Backend id>", "lights": "single" | "zoned" | "named", "name": "<LED name>" (named),
//   "driver": "<driver>" (optional: only its lights), "rgb": true (multi_intensity) | false (brightness only),
//   "brightness": true, "tested": ["<driver>"], "effectsTested": ["<driver>"],
//   "atStart": "never" | "whenStaticAndOn" | "always" }
struct JsonKeyboardSpec {
    QString backend, lights, name, driver;
    bool rgb = false, brightness = true;
    QStringList tested, effectsTested;
    KeyboardPlugin::AtStart atStart = KeyboardPlugin::AtStart::Never;
};

// "fan": { "trust": "readOnly" | "untested" | "writeTested" (required),
//   "match": { "dmi": { "<dmi field>": ["<value>", ...] } } (optional: every field listed must have one of its values),
//   "hwmon": { "name": "<hwmon name>", "files": ["<file>", ...] } (the driver: the first hwmon with this name and files),
//   "mode": { "file": "pwm1_enable" | "pwm{n}_enable", "manual": 1, "auto": 2 } ({n}: the fan's number, 1.. -
//     one file per fan; without {n} one file for all fans, and a fan set to Auto next to others with a speed runs at
//     the highest of them, never by itself: some firmwares stop it),
//   "fans": [ { "name": "CPU Fan", "pwm": "pwm1" }, ... ] (1-8), "pwmMax": 255, "minPercent": <0-100> (required:
//     a speed is never written below it), "temperature": "cpu" (coretemp / k10temp) | "<file in the hwmon folder>",
//   "configId": "<text>" (fan settings are saved per it; "{board_name}" etc. are DMI fields; default the id),
//   "conflicts": ["nbfc"] (refuses speeds while the NBFC service runs), "firmwareTakesOver": false (true: a mode file
//     found on auto while Solwind set a speed means the firmware took the fans back - a power profile changed - and
//     they are left to it, see FanPlugin::handedBack; false: written again) }
struct JsonFanSpec {
    FanPlugin::Trust trust = FanPlugin::Trust::ReadOnly;
    QHash<QString, QStringList> dmi;
    QString hwmonName;
    QStringList hwmonFiles;
    QString modeFile;
    int manual = 1, autoValue = 2;
    struct Fan { QString name, pwm; };
    QList<Fan> fans;
    int pwmMax = 255;
    int minPercent = 0;
    QString temperature = QStringLiteral("cpu");
    QString configId;
    bool conflictsNbfc = false, firmwareTakesOver = false;
    bool testing = false;                  // (not from the file) the user tries an untested plugin: solwind plugin test
    // It writes: trusted to, or untested and being tested on this laptop (FanController::canWrite is the same rule)
    bool mayWrite() const { return trust == FanPlugin::Trust::WriteTested || (testing && trust == FanPlugin::Trust::Untested); }
    bool sharedMode() const { return !modeFile.contains(QLatin1String("{n}")); }
    QString modeOf(int fan) const { QString f = modeFile; return f.replace(QLatin1String("{n}"), QString::number(fan + 1)); }
};

// One .plugin.json file: what PluginLoader keeps like a loaded .so. parse() checks everything; an error says what.
class JsonPlugin : public SolwindPlugin
{
public:
    struct Meta { QString id, brand, module, kind, version, description; int priority = 100; };
    // path: the file; id: what its place in the plugin folder says it must be (<Brand>/<name>)
    static std::unique_ptr<JsonPlugin> parse(const QByteArray &json, const QString &id, QString *error);
    const Meta &meta() const { return m_meta; }
    const JsonFanSpec &fanSpec() const { return m_fan; }
    void setTesting() { m_fan.testing = true; }
    FanPlugin *createFan(const PluginHost &host, QObject *parent) override;
    QList<const KeyboardPlugin *> keyboardPlugins() const override;

private:
    Meta m_meta;
    JsonFanSpec m_fan;
    std::unique_ptr<KeyboardPlugin> m_keyboard;
};

class JsonKeyboard : public KeyboardPlugin
{
public:
    explicit JsonKeyboard(JsonKeyboardSpec spec) : m_spec(std::move(spec)) {}
    QString id() const override { return m_spec.backend; }
    bool rgb() const override { return m_spec.rgb; }
    bool hasBrightness() const override { return m_spec.brightness; }
    bool effectsTested(const QString &driver) const override { return m_spec.effectsTested.contains(driver); }
    bool tested(const QString &driver) const override { return m_spec.tested.contains(driver); }
    QList<KbdLight> match(const KbdCandidates &c) const override;
    bool writable(const QList<KbdLight> &lights) const override;
    KbdFormat format(const KbdLight &first) const override { return m_spec.rgb ? kbd::multiFormat(first) : KbdFormat{}; }
    std::optional<QColor> shownColor(const KbdLight &first, const KbdFormat &f) const override;
    AtStart atStart() const override { return m_spec.atStart; }

private:
    JsonKeyboardSpec m_spec;
};

// The fans a JsonFanSpec describes: short sysfs reads and writes in place, so commands run in the order they come
class JsonFan : public FanPlugin
{
    Q_OBJECT
public:
    JsonFan(QString id, JsonFanSpec spec, const PluginHost &host, QObject *parent = nullptr);
    // The spec's driver folder on this laptop ("" if it isn't there, or the DMI match fails)
    static QString find(const JsonFanSpec &spec, const Paths &paths);
    int pwmOf(int percent) const;          // the value a percentage is written as, the lower limit included

    QString id() const override { return m_id; }
    Trust trust() const override { return m_spec.trust; }
    void start() override;
    void setFast(bool fast) override;
    int interval() const override { return m_timer.interval(); }
    bool running() const override { return !m_dir.isEmpty(); }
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
    QStringList modeFiles() const;         // one, or one per fan
    bool sameDriver() const;               // m_dir is still the driver's folder (its name, its mode file)
    QStringList writeFiles() const;        // the mode files and every pwm file
    QString apply();                       // writes m_pct; "" or what went wrong
    bool put(const QString &file, int value, QString *error);
    void change(const std::function<void()> &what, const Done &done);
    void finish(const Done &done, const QString &error);

    const QString m_id;
    const JsonFanSpec m_spec;
    const PluginHost &m_host;
    QString m_dir, m_tempFile, m_config;
    QTimer m_timer;
    QList<Fan> m_fans;
    QList<int> m_pct;                      // what was asked, per fan: -1 automatic
    QList<int> m_mode;                     // the mode files as last read (one, or one per fan)
    double m_temp = std::numeric_limits<double>::quiet_NaN();
    bool m_writable = false, m_nbfc = false, m_up = false;
    quint64 m_seq = 0;
};
