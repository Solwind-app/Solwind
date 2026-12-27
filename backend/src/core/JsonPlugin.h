#pragma once

#include "fan/FanDriver.h"
#include "fan/JsonFanSpec.h"
#include "plugins/FanPlugin.h"
#include "plugins/KeyboardPlugin.h"
#include "plugins/PluginHost.h"
#include "plugins/SolwindPlugin.h"

#include <QJsonObject>
#include <QTimer>

#include <functional>
#include <limits>
#include <optional>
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

// One .plugin.json file: what PluginLoader keeps like a loaded .so. parse() checks everything; an error says what.
class JsonPlugin : public SolwindPlugin
{
public:
    // path: the file; id: what its place in the plugin folder says it must be (<Brand>/<name>)
    static std::unique_ptr<JsonPlugin> parse(const QByteArray &json, const QString &id, QString *error);
    const JsonPluginFile &meta() const { return m_meta; }
    const JsonFanSpec &fanSpec() const { return m_fan; }
    void setTesting() { m_fan.testing = true; }
    // Installed for solwind-helper (/etc/solwind/plugins): it writes through the helper, which checks the same file
    // (sha256: of the file read)
    void setViaHelper(const QByteArray &sha256) { m_viaHelper = true; m_sha256 = sha256; }
    bool viaHelper() const { return m_viaHelper; }
    FanPlugin *createFan(const PluginHost &host, QObject *parent) override;
    QList<const KeyboardPlugin *> keyboardPlugins() const override;

private:
    JsonPluginFile m_meta;
    JsonFanSpec m_fan;
    std::unique_ptr<KeyboardPlugin> m_keyboard;
    bool m_viaHelper = false;
    QByteArray m_sha256;
};

class HelperClient;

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
    void readNow() { poll(); }             // one status read now (tests)
    // Why it doesn't write (WriteBlocked): through the fan helper, its last refusal (HelperClient's codes), NBFC running
    bool viaHelper() const { return !m_helperSha.isEmpty(); }
    QString helperCode() const { return m_helperCode; }
    bool nbfcBlocks() const { return m_nbfc; }
    bool filesWritable() const { return m_writable; }     // (through the fan helper: it holds the fans)
    // A fan asked to be automatic that runs at another fan's speed: one mode file for all fans, and another one has a
    // speed (Fans.Fans "linked"; as of the last read)
    bool linked(int fan) const { return m_linked.value(fan, false); }
    int minPercent(int fan) const { return m_lowest.value(fan); }   // no lower speed is written (Fans.Fans "min")
    // Where the fan's RPM is: the driver's hwmon name and its fan<N>_input there ("": the plugin names none)
    QString hwmonName() const { return m_spec.hwmonName; }
    QString rpmFile(int fan) const { return m_spec.fans.value(fan).rpm; }

    QString id() const override { return m_id; }
    Trust trust() const override;
    void start() override;
    void setFast(bool fast) override;
    int interval() const override { return m_timer.interval(); }
    bool running() const override { return !m_drv.dir().isEmpty(); }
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
    QList<int> takenByFirmware();
    void readFans(bool up);
    void giveUpOn(const QList<int> &still);
    QString apply();                       // writes m_pct; "" or what went wrong
    void change(const std::function<void()> &what, const Done &done);
    // Through the helper: pct -1 = automatic, fan -1 = all
    void helperChange(int fan, int pct, const Done &done);
    void claim();                          // the lease, if it isn't held or asked for
    QString helperReason() const;          // why the helper doesn't take speeds now
    // Fans asked to turn that read 0 RPM for notTurningMs: their position (they are given back by the caller)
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
