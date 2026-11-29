// SAFETY: a JSON plugin names only plain file names (letters, digits, _): inside the hwmon folder it matched by name.
// Values written are whole numbers the file declares and the core's speeds, never text from the file.
#include "JsonFanSpec.h"

#include "JsonRead.h"
#include "plugins/Sysfs.h"

#include <QJsonDocument>

#include <algorithm>

using namespace Qt::StringLiterals;
using jsonread::Reader;

std::optional<JsonPluginFile> JsonPluginFile::parse(const QByteArray &json, const QString &id, QString *error)
{
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (!doc.isObject()) {
        *error = u"not valid JSON (%1)"_s.arg(pe.error == QJsonParseError::NoError ? u"not an object"_s : pe.errorString());
        return std::nullopt;
    }
    const QJsonObject o = doc.object();
    Reader r{ error };
    JsonPluginFile m;
    if (!r.only(o, { u"solwind"_s, u"id"_s, u"kind"_s, u"version"_s, u"description"_s, u"module"_s, u"priority"_s,
                     u"fan"_s, u"keyboard"_s }, u"the file"_s))
        return std::nullopt;
    if (o.value(u"solwind"_s).toInt(0) != 1 || !o.value(u"solwind"_s).isDouble()) {
        *error = u"\"solwind\" must be 1 (the schema this Solwind reads)"_s;
        return std::nullopt;
    }
    m.id = r.str(o, u"id"_s, u"the file"_s, true);
    if (r.ok && m.id != id) r.fail(u"its id \"%1\" isn't its place in the plugin folder (%2)"_s.arg(m.id, id));
    m.brand = m.id.section(u'/', 0, 0);
    m.kind = r.str(o, u"kind"_s, u"the file"_s, true);
    if (r.ok && m.kind != u"fan"_s && m.kind != u"keyboard"_s) r.fail(u"\"kind\" must be fan or keyboard"_s);
    m.version = r.str(o, u"version"_s, u"the file"_s, true);
    m.description = r.str(o, u"description"_s, u"the file"_s, false);
    m.module = r.str(o, u"module"_s, u"the file"_s, false);
    m.priority = r.integer(o, u"priority"_s, u"the file"_s, 0, 1000, 100);
    if (!r.ok) return std::nullopt;
    if (o.contains(m.kind == u"fan"_s ? u"keyboard"_s : u"fan"_s)) {
        *error = u"a %1 plugin has no \"%2\" part"_s.arg(m.kind, m.kind == u"fan"_s ? u"keyboard"_s : u"fan"_s);
        return std::nullopt;
    }

    m.part = r.object(o, m.kind, u"the file"_s, true);
    if (!r.ok) return std::nullopt;
    return m;
}

std::optional<JsonFanSpec> JsonFanSpec::parse(const QJsonObject &part, const QString &pluginId, QString *error)
{
    const QString w = u"fan"_s;
    const QJsonObject &f = part;
    Reader r{ error };
    r.only(f, { u"trust"_s, u"match"_s, u"hwmon"_s, u"mode"_s, u"fans"_s, u"pwmMax"_s, u"minPercent"_s, u"temperature"_s,
                u"configId"_s, u"conflicts"_s, u"firmwareTakesOver"_s, u"testedBoards"_s }, w);
    JsonFanSpec s;
    const QString trust = r.str(f, u"trust"_s, w, true);
    if (trust == u"readOnly"_s) s.trust = Trust::ReadOnly;
    else if (trust == u"untested"_s) s.trust = Trust::Untested;
    else if (trust == u"writeTested"_s) s.trust = Trust::WriteTested;
    else r.fail(u"fan: \"trust\" must be readOnly, untested or writeTested"_s);
    s.testedBoards = r.strings(f, u"testedBoards"_s, w);
    if (r.ok && s.trust == Trust::WriteTested && s.testedBoards.isEmpty())
        r.fail(u"fan: \"writeTested\" needs \"testedBoards\", the boards (board_name) it was tested on"_s);
    if (r.ok && s.trust != Trust::WriteTested && !s.testedBoards.isEmpty())
        r.fail(u"fan: \"testedBoards\" only goes with \"writeTested\""_s);
    const QJsonObject match = r.object(f, u"match"_s, w, false);
    r.only(match, { u"dmi"_s }, u"fan.match"_s);
    const QJsonObject dmi = r.object(match, u"dmi"_s, u"fan.match"_s, false);
    static const QRegularExpression dmiField(u"^[a-z_]{1,32}$"_s);
    for (auto it = dmi.begin(); r.ok && it != dmi.end(); ++it) {
        if (!dmiField.match(it.key()).hasMatch()) { r.fail(u"fan.match.dmi: \"%1\" is no DMI field"_s.arg(it.key())); break; }
        const QStringList values = r.strings(dmi, it.key(), u"fan.match.dmi"_s);
        if (r.ok && values.isEmpty()) r.fail(u"fan.match.dmi: \"%1\" needs at least one value"_s.arg(it.key()));
        s.dmi.insert(it.key(), values);
    }
    const QJsonObject hw = r.object(f, u"hwmon"_s, w, true);
    r.only(hw, { u"name"_s, u"files"_s }, u"fan.hwmon"_s);
    s.hwmonName = r.str(hw, u"name"_s, u"fan.hwmon"_s, true);
    static const QRegularExpression hwmonRe(u"^[A-Za-z0-9_-]{1,64}$"_s);
    if (r.ok && !hwmonRe.match(s.hwmonName).hasMatch())
        r.fail(u"fan.hwmon: \"name\" must be a hwmon driver name (letters, digits, _ and -)"_s);
    for (const QString &x : r.strings(hw, u"files"_s, u"fan.hwmon"_s)) s.hwmonFiles << r.file(x, u"fan.hwmon.files"_s);
    const QJsonObject mode = r.object(f, u"mode"_s, w, true);
    r.only(mode, { u"file"_s, u"manual"_s, u"auto"_s }, u"fan.mode"_s);
    s.modeFile = r.file(r.str(mode, u"file"_s, u"fan.mode"_s, true), u"fan.mode.file"_s, true);
    // Only the hwmon fan files (Documentation/hwmon/sysfs-interface), nothing else
    static const QRegularExpression modeRe(u"^pwm([1-9][0-9]?|\\{n\\})_enable$"_s), speedRe(u"^(pwm[1-9][0-9]?|fan[1-9][0-9]?_target)$"_s);
    if (r.ok && !modeRe.match(s.modeFile).hasMatch()) r.fail(u"fan.mode: \"file\" must be pwm<N>_enable or pwm{n}_enable"_s);
    s.manual = r.integer(mode, u"manual"_s, u"fan.mode"_s, 0, 9, std::nullopt);
    s.autoValue = r.integer(mode, u"auto"_s, u"fan.mode"_s, 0, 9, std::nullopt);
    if (r.ok && s.manual == s.autoValue) r.fail(u"fan.mode: \"manual\" and \"auto\" must differ"_s);
    const QJsonValue fans = f.value(u"fans"_s);
    if (r.ok && (!fans.isArray() || fans.toArray().isEmpty() || fans.toArray().size() > 8))
        r.fail(u"fan: \"fans\" must be a list of 1 to 8 fans"_s);
    for (const QJsonValue &x : fans.toArray()) {
        if (!r.ok) break;
        const QJsonObject fo = x.toObject();
        if (!x.isObject()) { r.fail(u"fan.fans: every fan is an object"_s); break; }
        r.only(fo, { u"name"_s, u"pwm"_s, u"rpm"_s }, u"fan.fans"_s);
        JsonFanSpec::Fan one{ r.str(fo, u"name"_s, u"fan.fans"_s, true), r.file(r.str(fo, u"pwm"_s, u"fan.fans"_s, true), u"fan.fans.pwm"_s),
                              r.str(fo, u"rpm"_s, u"fan.fans"_s, false) };
        static const QRegularExpression rpmRe(u"^fan[1-9][0-9]?_input$"_s);
        if (r.ok && !one.rpm.isEmpty() && !rpmRe.match(one.rpm).hasMatch())
            r.fail(u"fan.fans: \"%1\" is not a fan speed file (fan<N>_input)"_s.arg(one.rpm));
        if (r.ok && !speedRe.match(one.pwm).hasMatch())
            r.fail(u"fan.fans: \"%1\" is not a speed file (pwm<N> or fan<N>_target)"_s.arg(one.pwm));
        if (r.ok && (one.name.isEmpty() || one.name.size() > 32)) r.fail(u"fan.fans: a fan's \"name\" has 1 to 32 characters"_s);
        // (one speed file is one fan: two fans on it would also share one id)
        if (r.ok && std::any_of(s.fans.cbegin(), s.fans.cend(), [&](const JsonFanSpec::Fan &o) { return o.pwm == one.pwm; }))
            r.fail(u"fan.fans: \"%1\" is given to two fans"_s.arg(one.pwm));
        s.fans << one;
    }
    s.pwmMax = r.integer(f, u"pwmMax"_s, w, 1, 65535, 255);
    s.minPercent = r.integer(f, u"minPercent"_s, w, 0, 100, std::nullopt);
    s.temperature = r.str(f, u"temperature"_s, w, false, u"cpu"_s);
    if (r.ok && s.temperature != u"cpu"_s) r.file(s.temperature, u"fan.temperature"_s);
    s.configId = r.str(f, u"configId"_s, w, false, pluginId);
    if (r.ok && (s.configId.isEmpty() || s.configId.size() > 64)) r.fail(u"fan: \"configId\" has 1 to 64 characters"_s);
    const QStringList conflicts = r.strings(f, u"conflicts"_s, w);
    for (const QString &c : conflicts) if (c != u"nbfc"_s) r.fail(u"fan: unknown conflict \"%1\" (known: nbfc)"_s.arg(c));
    s.conflictsNbfc = conflicts.contains(u"nbfc"_s);
    s.firmwareTakesOver = r.boolean(f, u"firmwareTakesOver"_s, w, false);
    if (!r.ok) return std::nullopt;
    return s;
}

JsonFanSpec::Trust JsonFanSpec::trustHere(const Paths &paths) const
{
    if (trust != Trust::WriteTested) return trust;
    return testedBoards.contains(sysfs::dmi(paths, u"board_name"_s)) ? Trust::WriteTested : Trust::Untested;
}
