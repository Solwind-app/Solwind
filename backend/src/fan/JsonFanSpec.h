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

// The common fields of a .plugin.json file and its kind's part ("fan" or "keyboard"), checked
struct JsonPluginFile {
    QString id, brand, module, kind, version, description;
    int priority = 100;
    QJsonObject part;
    // json: the file; id: what its place in the plugin folder says it must be (<Brand>/<name>)
    static std::optional<JsonPluginFile> parse(const QByteArray &json, const QString &id, QString *error);
};

// "fan": { "trust": "readOnly" | "untested" | "writeTested" (required),
//   "testedBoards": ["<board_name>", ...] (required with writeTested: it is writeTested only on these boards, untested
//     on every other one),
//   "match": { "dmi": { "<dmi field>": ["<value>", ...] } } (optional: every field listed must have one of its values),
//   "hwmon": { "name": "<hwmon name>", "files": ["<file>", ...] } (the driver: the first hwmon with this name and files),
//   "mode": { "file": "pwm1_enable" | "pwm{n}_enable", "manual": 1, "auto": 2 } ({n}: the fan's number, 1.. -
//     one file per fan; without {n} one file for all fans, and a fan set to Auto next to others with a speed runs at
//     the highest of them, never by itself: some firmwares stop it),
//   "fans": [ { "name": "CPU Fan", "pwm": "pwm1", "rpm": "fan1_input" }, ... ] (1-8; "rpm" optional: the file with this
//     fan's speed, then a fan that doesn't turn at a speed is handed back), "pwmMax": 255, "minPercent": <0-100> (required:
//     a speed is never written below it), "temperature": "cpu" (coretemp / k10temp) | "<file in the hwmon folder>",
//   "configId": "<text>" (fan settings are saved per it; "{board_name}" etc. are DMI fields; default the id),
//   "conflicts": ["nbfc"] (refuses speeds while the NBFC service runs), "firmwareTakesOver": false (true: a mode file
//     found on auto while Solwind set a speed means the firmware took the fans back - a power profile changed - and
//     they are left to it, see FanPlugin::handedBack; false: written again) }
struct JsonFanSpec {
    enum class Trust { ReadOnly, Untested, WriteTested };
    Trust trust = Trust::ReadOnly;
    QStringList testedBoards;
    QHash<QString, QStringList> dmi;
    QString hwmonName;
    QStringList hwmonFiles;
    QString modeFile;
    int manual = 1, autoValue = 2;
    struct Fan { QString name, pwm, rpm = {}; };   // rpm: its fan<N>_input, "" if not given
    QList<Fan> fans;
    int pwmMax = 255;
    int minPercent = 0;
    QString temperature = QStringLiteral("cpu");
    QString configId;
    bool conflictsNbfc = false, firmwareTakesOver = false;
    bool testing = false;                  // (not from the file) the user tries an untested plugin: solwind plugin test

    // part: the file's "fan" object; pluginId: the default configId
    static std::optional<JsonFanSpec> parse(const QJsonObject &part, const QString &pluginId, QString *error);
    // The trust on this laptop: writeTested only on a board in testedBoards
    Trust trustHere(const Paths &paths) const;
    // It writes on this laptop: trusted to, or untested and being tested on it (FanController::canWrite is the same rule)
    bool mayWrite(const Paths &paths) const
    {
        const Trust t = trustHere(paths);
        return t == Trust::WriteTested || (testing && t == Trust::Untested);
    }
    bool sharedMode() const { return !modeFile.contains(QLatin1String("{n}")); }
    QString modeOf(int fan) const { QString f = modeFile; return f.replace(QLatin1String("{n}"), QString::number(fan + 1)); }
};
