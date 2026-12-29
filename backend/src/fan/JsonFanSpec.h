#pragma once

// A JSON fan plugin's description (docs/PLUGINS.md "JSON plugins"), Qt Core only: read by solwindd (JsonPlugin) and by
// solwind-helper, from the same code, so both see the same fans and limits.

#include "core/Paths.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

// A plugin's name, <Brand>/<name>: each part 1-64 letters, digits, _ . + -, starting with a letter or a digit, no ".."; not
// ending in .plugin or .plugin.json (<name>.json next to it would be, or look like, another plugin's file).
// The one rule for all of them (the catalog, solwind plugin check, the fan helper): it is also a place in a folder
bool validPluginId(const QString &id);

// The common fields of a .plugin.json file and its kind's part ("fan" or "keyboard"), checked
struct JsonPluginFile {
    QString id, brand, module, kind, version, description;
    int priority = 100;
    QJsonObject part;
    static constexpr qint64 maxBytes = 256 * 1024;
    // The file's text; nullopt and why: it can't be read, or is bigger than a plugin may be
    static std::optional<QByteArray> read(const QString &path, QString *error);
    // json: the file; id: what its place in the plugin folder says it must be (<Brand>/<name>)
    static std::optional<JsonPluginFile> parse(const QByteArray &json, const QString &id, QString *error);
};

// "fan": { "trust": "readOnly" | "untested" | "writeTested" (required),
//   "testedBoards": ["<board_name>", ...] (required with writeTested: it is writeTested only on these boards, untested
//     on every other one),
//   "driverKnowsBoards": true (with writeTested: the driver has the speed files only on the boards it supports, so its
//     list decides: writeTested wherever they are. Every fan needs "rpm", there too: a fan that stands still shows),
//   "unsafeBoards": ["<board_name>", ...] (it only reads there, tested or not: boards where the driver's automatic is known
//     to stop the fans),
//   "match": { "dmi": { "<dmi field>": ["<value>", ...] } } (optional: every field listed must have one of its values),
//   "hwmon": { "name": "<hwmon name>", "files": ["<file>", ...] } (the driver: the first hwmon with this name and files),
//   "platform": "msi-ec" (instead of "hwmon": /sys/devices/platform/<name>; only with cooler_boost),
//   "interface": "clevo" (instead of "hwmon": the fans of a Clevo laptop, fan/ClevoFans.h. The speed files are then "fan1" to
//     "fan3", the channels its firmware has; no "mode", no "rpm" and nothing else about files; only through the fan helper),
//   "mode": { "file": "pwm1_enable" | "pwm{n}_enable", "manual": 1, "auto": 2 } ({n}: the fan's number, 1.. -
//     one file per fan; without {n} one file for all fans, and a fan set to Auto next to others with a speed runs at
//     the highest of them, never by itself: some firmwares stop it; "reset": with a curve, see Speed::Curve),
//   "zeroIsAutomatic": true (instead of "mode", with fan<N>_target and fan<N>_boost: 0 in the speed file is automatic),
//   "fans": [ { "name": "CPU Fan", "pwm": "pwm1", "rpm": "fan1_input" }, ... ] (1-8; "pwm": the speed file, see Speed;
//     "rpm" optional: the file with this fan's speed, then a fan that doesn't turn at a speed is handed back;
//     "optional": true: a fan only some laptops have. The list ends at the first of them that isn't there),
//   "rpmHwmon": "asus" (the "rpm" files are in this other hwmon driver's folder),
//   "pwmMax": 255 (the speed file's top value; not with fan<N>_target), "minPercent": <0-100> (required: a speed is
//     never written below it), "temperature": "cpu" (coretemp / k10temp / zenpower) | "<file in the hwmon folder>",
//   "configId": "<text>" (fan settings are saved per it; "{board_name}" etc. are DMI fields; default the id),
//   "conflicts": ["nbfc"] (refuses speeds while the NBFC service runs), "firmwareTakesOver": false (true: a mode file
//     found on auto while Solwind set a speed means the firmware took the fans back - a power profile changed - and
//     they are left to it, see FanPlugin::handedBack; false: written again) }
struct JsonFanSpec {
    enum class Trust { ReadOnly, Untested, WriteTested };
    static QString trustName(Trust t);     // as the file says it
    // What the speed files are, told by their name; every fan of a plugin has the same kind
    enum class Speed {
        Pwm,                               // pwm<N>: 0 to pwmMax
        Target,                            // fan<N>_target: RPM, from the driver's fan<N>_min to its fan<N>_max
        Boost,                             // fan<N>_boost: 0 to pwmMax, added to the speed the firmware chose
        // pwm<N>_auto_point{p}_pwm: the firmware's own curve, every point ({p}: 1, 2, ...) at the same speed. The points
        // count once "manual" is written after them; "reset" is the value that also brings the factory curve back
        Curve,
        Full,                              // cooler_boost: "on" is full speed, "off" the firmware. No speed in between
        Clevo,                             // fan<N> of "interface": "clevo": no file, one command for all of them
    };
    Trust trust = Trust::ReadOnly;
    QStringList testedBoards;
    bool driverKnowsBoards = false;
    QStringList unsafeBoards;
    QHash<QString, QStringList> dmi;
    QString hwmonName;
    QStringList hwmonFiles;
    QString platform;                      // /sys/devices/platform/<platform> instead of a hwmon folder; "" = hwmon
    QString rpmHwmon;                      // the hwmon driver with the "rpm" files, "" = the same folder
    Speed speed = Speed::Pwm;
    QString modeFile;                      // "" with zeroIsAutomatic
    int manual = 1, autoValue = 2;         // (autoValue: 0 with zeroIsAutomatic)
    std::optional<int> reset;              // only with Speed::Curve
    bool zeroIsAutomatic = false;          // the speed file itself is the switch
    struct Fan { QString name, pwm, rpm = {}; bool optional = false; };   // rpm: its fan<N>_input, "" if not given
    QList<Fan> fans;
    int pwmMax = 255;
    int minPercent = 0;
    QString temperature = QStringLiteral("cpu");
    QString configId;
    bool conflictsNbfc = false, firmwareTakesOver = false;
    bool testing = false;                  // (not from the file) the user tries an untested plugin: solwind plugin test

    // part: the file's "fan" object; pluginId: the default configId
    static std::optional<JsonFanSpec> parse(const QJsonObject &part, const QString &pluginId, QString *error);
    // The trust on this laptop: writeTested only on a board in testedBoards, or wherever the driver supports it
    // (driverKnowsBoards; asked once its files were found)
    Trust trustHere(const Paths &paths) const;
    bool testedHere(const Paths &paths) const;           // somebody ran it on this very board
    bool unsafeHere(const Paths &paths) const;           // unsafeBoards, or the next: never written, whatever was tested
    bool fourthFanUnknown(const Paths &paths) const;     // (clevo::fourthFanUnknown)
    // It writes on this laptop: trusted to, or untested and being tested on it (FanController::canWrite is the same rule)
    bool mayWrite(const Paths &paths) const
    {
        const Trust t = trustHere(paths);
        return t == Trust::WriteTested || (testing && t == Trust::Untested);
    }
    // Every fan has an "rpm" file and none another fan's: a fan that stands still can't hide behind one that turns
    bool everyFanShowsItsRpm() const;
    bool sharedMode() const { return !zeroIsAutomatic && !modeFile.contains(QLatin1String("{n}")); }
    QString modeOf(int fan) const
    {
        QString f = zeroIsAutomatic ? fans[fan].pwm : modeFile;
        return f.replace(QLatin1String("{n}"), QString::number(fan + 1));
    }
};
