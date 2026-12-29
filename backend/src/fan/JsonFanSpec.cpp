// SAFETY: a JSON plugin names only plain file names (letters, digits, _): inside the hwmon folder it matched by name.
// Values written are whole numbers the file declares and the core's speeds, never text from the file.
#include "JsonFanSpec.h"

#include "ClevoFans.h"
#include "JsonRead.h"
#include "plugins/Sysfs.h"

#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>

using namespace Qt::StringLiterals;
using jsonread::Reader;

bool validPluginId(const QString &id)
{
    static const QRegularExpression re(u"\\A[A-Za-z0-9][A-Za-z0-9_.+-]{0,63}/[A-Za-z0-9][A-Za-z0-9_.+-]{0,63}\\z"_s);
    return re.match(id).hasMatch() && !id.contains(u".."_s) && !id.endsWith(u".plugin"_s) && !id.endsWith(u".plugin.json"_s);
}

std::optional<QByteArray> JsonPluginFile::read(const QString &path, QString *error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { *error = f.errorString(); return std::nullopt; }
    QByteArray text = f.read(maxBytes + 1);
    if (text.size() > maxBytes) { *error = u"bigger than %1 KiB"_s.arg(maxBytes / 1024); return std::nullopt; }
    return text;
}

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

namespace {
// Only the hwmon fan files (Documentation/ABI/testing/sysfs-class-hwmon) and alienware-wmi's fan<N>_boost and
// msi-ec's cooler_boost, nothing else
std::optional<JsonFanSpec::Speed> speedOf(const QString &file)
{
    using Speed = JsonFanSpec::Speed;
    static const QRegularExpression pwm(u"\\Apwm[1-9][0-9]?\\z"_s), target(u"\\Afan[1-9][0-9]?_target\\z"_s),
        boost(u"\\Afan[1-9][0-9]?_boost\\z"_s), clevo(u"\\Afan[1-3]\\z"_s), curve(u"\\Apwm[1-9][0-9]?_auto_point\\{p\\}_pwm\\z"_s);
    if (pwm.match(file).hasMatch()) return Speed::Pwm;
    if (target.match(file).hasMatch()) return Speed::Target;
    if (boost.match(file).hasMatch()) return Speed::Boost;
    if (curve.match(file).hasMatch()) return Speed::Curve;
    if (file == u"cooler_boost"_s) return Speed::Full;    // (msi-ec's)
    if (clevo.match(file).hasMatch()) return Speed::Clevo;
    return std::nullopt;
}

// "fans": the speed files and what they are (one kind for all of them)
void readFans(Reader &r, const QJsonObject &f, JsonFanSpec &s)
{
    const QJsonValue fans = f.value(u"fans"_s);
    if (r.ok && (!fans.isArray() || fans.toArray().isEmpty() || fans.toArray().size() > 8))
        r.fail(u"fan: \"fans\" must be a list of 1 to 8 fans"_s);
    for (const QJsonValue &x : fans.toArray()) {
        if (!r.ok) break;
        const QJsonObject fo = x.toObject();
        if (!x.isObject()) { r.fail(u"fan.fans: every fan is an object"_s); break; }
        r.only(fo, { u"name"_s, u"pwm"_s, u"rpm"_s, u"optional"_s }, u"fan.fans"_s);
        JsonFanSpec::Fan one{ r.str(fo, u"name"_s, u"fan.fans"_s, true), r.str(fo, u"pwm"_s, u"fan.fans"_s, true),
                              r.str(fo, u"rpm"_s, u"fan.fans"_s, false), r.boolean(fo, u"optional"_s, u"fan.fans"_s, false) };
        if (r.ok && one.optional ? s.fans.isEmpty() : !s.fans.isEmpty() && s.fans.last().optional)
            r.fail(u"fan.fans: the \"optional\" fans come last, after at least one that is always there"_s);
        if (r.ok) r.file(QString(one.pwm).replace(u"{p}"_s, u"1"_s), u"fan.fans.pwm"_s);
        static const QRegularExpression rpmRe(u"^fan[1-9][0-9]?_input$"_s);
        if (r.ok && !one.rpm.isEmpty() && !rpmRe.match(one.rpm).hasMatch())
            r.fail(u"fan.fans: \"%1\" is not a fan speed file (fan<N>_input)"_s.arg(one.rpm));
        const auto speed = speedOf(one.pwm);
        if (r.ok && !speed)
            r.fail(u"fan.fans: \"%1\" is not a speed file (pwm<N>, fan<N>_target, fan<N>_boost, pwm<N>_auto_point{p}_pwm or cooler_boost)"_s.arg(one.pwm));
        if (r.ok && !s.fans.isEmpty() && *speed != s.speed)
            r.fail(u"fan.fans: \"%1\" is another kind of speed file than \"%2\""_s.arg(one.pwm, s.fans.first().pwm));
        if (r.ok) s.speed = *speed;
        if (r.ok && (one.name.isEmpty() || one.name.size() > 32)) r.fail(u"fan.fans: a fan's \"name\" has 1 to 32 characters"_s);
        // (one speed file is one fan: two fans on it would also share one id)
        if (r.ok && std::any_of(s.fans.cbegin(), s.fans.cend(), [&](const JsonFanSpec::Fan &o) { return o.pwm == one.pwm; }))
            r.fail(u"fan.fans: \"%1\" is given to two fans"_s.arg(one.pwm));
        s.fans << one;
    }
}

// How the fans go back to automatic: "mode" or "zeroIsAutomatic"
void readMode(Reader &r, const QJsonObject &f, JsonFanSpec &s)
{
    s.zeroIsAutomatic = r.boolean(f, u"zeroIsAutomatic"_s, u"fan"_s, false);
    if (s.zeroIsAutomatic) {
        s.autoValue = 0;
        if (f.contains(u"mode"_s)) r.fail(u"fan: either \"mode\" or \"zeroIsAutomatic\" says how the fans go back to automatic, not both"_s);
        return;
    }
    const QString w = u"fan.mode"_s;
    const QJsonObject mode = r.object(f, u"mode"_s, u"fan"_s, true);
    r.only(mode, { u"file"_s, u"manual"_s, u"auto"_s, u"reset"_s }, w);
    s.modeFile = r.file(r.str(mode, u"file"_s, w, true), u"fan.mode.file"_s, true);
    static const QRegularExpression modeRe(u"^pwm([1-9][0-9]?|\\{n\\})_enable$"_s);
    if (r.ok && !modeRe.match(s.modeFile).hasMatch()) r.fail(u"fan.mode: \"file\" must be pwm<N>_enable or pwm{n}_enable"_s);
    s.manual = r.integer(mode, u"manual"_s, w, 0, 9, std::nullopt);
    s.autoValue = r.integer(mode, u"auto"_s, w, 0, 9, std::nullopt);
    if (r.ok && s.manual == s.autoValue) r.fail(u"fan.mode: \"manual\" and \"auto\" must differ"_s);
    if (mode.contains(u"reset"_s)) s.reset = r.integer(mode, u"reset"_s, w, 0, 9, std::nullopt);
    if (r.ok && s.reset == s.manual) r.fail(u"fan.mode: \"manual\" and \"reset\" must differ"_s);
}

// The switch of one fan and the speed of another: the first would be left on manual at a speed nobody set
void checkSwitches(Reader &r, const JsonFanSpec &s)
{
    static const QRegularExpression number(u"\\A(?:pwm|fan)([1-9][0-9]?)"_s);
    const bool perFan = s.modeFile.contains(u"{n}"_s);
    if (!r.ok || s.zeroIsAutomatic || (!perFan && s.speed != JsonFanSpec::Speed::Curve)) return;
    for (int i = 0; i < s.fans.size(); ++i) {
        const QString &file = s.fans[i].pwm;
        const QString own = u"pwm%1_enable"_s.arg(number.match(file).captured(1));
        if (s.modeOf(i) == own) continue;
        r.fail(perFan ? u"fan.fans: \"%1\" is fan %2 of the list, so pwm{n}_enable is pwm%2_enable: list the fans by their numbers, without a gap"_s.arg(file).arg(i + 1)
                      : u"fan.mode: every curve has a switch of its own: \"%1\" needs %2 (\"file\": \"pwm{n}_enable\")"_s.arg(file, own));
        return;
    }
}

// What only goes with some kinds of speed files. (Each is a way to leave a fan at a speed nobody watches: 0 in pwm<N>
// is a fan that stands still, and a curve written over would stay the firmware's own)
void checkSpeedKind(Reader &r, const QJsonObject &f, const JsonFanSpec &s)
{
    using Speed = JsonFanSpec::Speed;
    if (!r.ok) return;
    if ((s.speed == Speed::Clevo) != f.contains(u"interface"_s)) {
        r.fail(u"fan: \"interface\" goes with the speeds \"fan1\" to \"fan3\", and only they with it"_s);
        return;
    }
    if (s.speed == Speed::Clevo) {
        for (const QString &x : { u"hwmon"_s, u"platform"_s, u"rpmHwmon"_s, u"mode"_s, u"zeroIsAutomatic"_s, u"pwmMax"_s, u"temperature"_s, u"firmwareTakesOver"_s })
            if (f.contains(x)) r.fail(u"fan: \"%1\" doesn't go with \"interface\""_s.arg(x));
        for (const JsonFanSpec::Fan &one : s.fans)
            if (!one.rpm.isEmpty() || one.optional) r.fail(u"fan.fans: with \"interface\" a fan has no \"rpm\" and isn't \"optional\""_s);
        return;
    }
    if (s.speed == Speed::Full) {
        if (s.platform.isEmpty() || !s.zeroIsAutomatic || s.fans.size() != 1)
            r.fail(u"fan: \"cooler_boost\" is one switch for all fans: \"platform\", \"zeroIsAutomatic\" and one fan"_s);
        else if (f.contains(u"pwmMax"_s) || f.contains(u"minPercent"_s))
            r.fail(u"fan: \"cooler_boost\" has no speeds: no \"pwmMax\" and no \"minPercent\""_s);
        return;
    }
    if (!s.platform.isEmpty()) r.fail(u"fan: \"platform\" only goes with cooler_boost"_s);
    else if (s.zeroIsAutomatic && s.speed != Speed::Target && s.speed != Speed::Boost)
        r.fail(u"fan: \"zeroIsAutomatic\" only goes with fan<N>_target and fan<N>_boost"_s);
    else if (s.speed == Speed::Curve && !s.reset)
        r.fail(u"fan.mode: \"reset\" is missing (the value that brings the firmware's own curve back)"_s);
    else if (s.speed != Speed::Curve && s.reset)
        r.fail(u"fan.mode: \"reset\" only goes with pwm<N>_auto_point{p}_pwm"_s);
    else if (s.speed == Speed::Target && f.contains(u"pwmMax"_s))
        r.fail(u"fan: \"pwmMax\" doesn't go with fan<N>_target (the driver's fan<N>_max is its top value)"_s);
}
} // namespace

std::optional<JsonFanSpec> JsonFanSpec::parse(const QJsonObject &part, const QString &pluginId, QString *error)
{
    const QString w = u"fan"_s;
    const QJsonObject &f = part;
    Reader r{ error };
    // (JsonPlugin takes those before: this is the fan helper reading one)
    if (f.contains(u"service"_s)) r.fail(u"fan: a plugin for a fan service has nothing the fan helper writes: solwind plugin install"_s);
    r.only(f, { u"trust"_s, u"match"_s, u"hwmon"_s, u"mode"_s, u"zeroIsAutomatic"_s, u"fans"_s, u"pwmMax"_s, u"minPercent"_s, u"temperature"_s,
                u"configId"_s, u"conflicts"_s, u"firmwareTakesOver"_s, u"testedBoards"_s, u"driverKnowsBoards"_s,
                u"unsafeBoards"_s, u"platform"_s, u"rpmHwmon"_s, u"interface"_s }, w);
    JsonFanSpec s;
    const QString trust = r.str(f, u"trust"_s, w, true);
    bool known = false;
    for (const Trust t : { Trust::ReadOnly, Trust::Untested, Trust::WriteTested })
        if (trust == trustName(t)) { s.trust = t; known = true; }
    if (!known) r.fail(u"fan: \"trust\" must be readOnly, untested or writeTested"_s);
    s.testedBoards = r.strings(f, u"testedBoards"_s, w);
    if (r.ok && s.trust == Trust::WriteTested && s.testedBoards.isEmpty())
        r.fail(u"fan: \"writeTested\" needs \"testedBoards\", the boards (board_name) it was tested on"_s);
    if (r.ok && s.trust != Trust::WriteTested && !s.testedBoards.isEmpty())
        r.fail(u"fan: \"testedBoards\" only goes with \"writeTested\""_s);
    s.driverKnowsBoards = r.boolean(f, u"driverKnowsBoards"_s, w, false);
    if (r.ok && s.driverKnowsBoards && s.trust != Trust::WriteTested)
        r.fail(u"fan: \"driverKnowsBoards\" only goes with \"writeTested\""_s);
    s.unsafeBoards = r.strings(f, u"unsafeBoards"_s, w);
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
    s.platform = r.str(f, u"platform"_s, w, false);
    if (!s.platform.isEmpty() && f.contains(u"hwmon"_s)) r.fail(u"fan: either \"hwmon\" or \"platform\""_s);
    const QString interface = r.str(f, u"interface"_s, w, false);
    const bool isClevo = interface == u"clevo"_s, isHwmon = s.platform.isEmpty() && !isClevo;
    if (!interface.isEmpty() && !isClevo) r.fail(u"fan: \"interface\" must be clevo"_s);
    const QJsonObject hw = r.object(f, u"hwmon"_s, w, isHwmon);
    r.only(hw, { u"name"_s, u"files"_s }, u"fan.hwmon"_s);
    s.hwmonName = r.str(hw, u"name"_s, u"fan.hwmon"_s, isHwmon, isClevo ? clevo::deviceFile : QString());
    s.rpmHwmon = r.str(f, u"rpmHwmon"_s, w, false);
    static const QRegularExpression hwmonRe(u"^[A-Za-z0-9_-]{1,64}$"_s);
    if (r.ok && !hwmonRe.match(s.platform.isEmpty() ? s.hwmonName : s.platform).hasMatch())
        r.fail(u"fan.%1 must be a driver name (letters, digits, _ and -)"_s.arg(s.platform.isEmpty() ? u"hwmon: \"name\""_s : u"platform"_s));
    if (r.ok && !s.rpmHwmon.isEmpty() && !hwmonRe.match(s.rpmHwmon).hasMatch())
        r.fail(u"fan: \"rpmHwmon\" must be a hwmon driver name (letters, digits, _ and -)"_s);
    for (const QString &x : r.strings(hw, u"files"_s, u"fan.hwmon"_s)) s.hwmonFiles << r.file(x, u"fan.hwmon.files"_s);
    if (isClevo) s.modeFile = clevo::deviceFile;          // (one switch for all of them, which can't be read)
    else readMode(r, f, s);
    readFans(r, f, s);
    if (r.ok && s.driverKnowsBoards && !s.rpmHwmon.isEmpty())
        r.fail(u"fan: \"driverKnowsBoards\" needs the RPM in the driver's own folder, not in \"rpmHwmon\""_s);
    if (r.ok && s.driverKnowsBoards && std::any_of(s.fans.cbegin(), s.fans.cend(), [](const JsonFanSpec::Fan &o) { return o.rpm.isEmpty(); }))
        r.fail(u"fan: \"driverKnowsBoards\" needs the \"rpm\" of every fan (what shows a fan that stands still)"_s);
    checkSpeedKind(r, f, s);
    checkSwitches(r, s);
    if (s.speed == Speed::Full) {
        s.pwmMax = 1;
        s.minPercent = 100;
    } else {
        s.pwmMax = r.integer(f, u"pwmMax"_s, w, 1, 65535, 255);
        s.minPercent = r.integer(f, u"minPercent"_s, w, 0, 100, std::nullopt);
    }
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

QString JsonFanSpec::trustName(Trust t)
{
    switch (t) {
    case Trust::WriteTested: return u"writeTested"_s;
    case Trust::Untested: return u"untested"_s;
    case Trust::ReadOnly: break;
    }
    return u"readOnly"_s;
}

JsonFanSpec::Trust JsonFanSpec::trustHere(const Paths &paths) const
{
    if (unsafeHere(paths)) return Trust::ReadOnly;
    if (trust != Trust::WriteTested) return trust;
    return driverKnowsBoards || testedHere(paths) ? Trust::WriteTested : Trust::Untested;
}

bool JsonFanSpec::everyFanShowsItsRpm() const
{
    QStringList files;
    for (const Fan &f : fans) if (!f.rpm.isEmpty() && !files.contains(f.rpm)) files << f.rpm;
    return files.size() == fans.size();
}

bool JsonFanSpec::testedHere(const Paths &paths) const { return testedBoards.contains(sysfs::dmi(paths, u"board_name"_s)); }

bool JsonFanSpec::unsafeHere(const Paths &paths) const { return unsafeBoards.contains(sysfs::dmi(paths, u"board_name"_s)) || fourthFanUnknown(paths); }

bool JsonFanSpec::fourthFanUnknown(const Paths &paths) const { return speed == Speed::Clevo && clevo::fourthFanUnknown(paths); }
