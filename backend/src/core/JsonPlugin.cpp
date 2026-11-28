// SAFETY: a JSON plugin names only plain file names (letters, digits, _): inside the hwmon folder it matched by name
// (fans) or the keyboard lights detection found (keyboard). Values written are whole numbers the file declares and the
// core's speeds, never text from the file. Speeds never go below minPercent; the hand-back writes "auto" to the mode
// files. A plugin that says it wasn't tested writes nothing (the core checks trust).
#include "JsonPlugin.h"

#include "plugins/Sysfs.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

// ---------- reading the file ----------

namespace {
struct Reader {
    QString *error;
    bool ok = true;
    bool fail(const QString &what) { if (ok) *error = what; ok = false; return false; }
    // Only the keys it knows: a misspelt one is an error, not a setting that silently does nothing
    bool only(const QJsonObject &o, const QStringList &keys, const QString &where)
    {
        for (auto it = o.begin(); it != o.end(); ++it)
            if (!keys.contains(it.key())) return fail(u"%1: unknown field \"%2\""_s.arg(where, it.key()));
        return ok;
    }
    QString str(const QJsonObject &o, const QString &key, const QString &where, bool required, const QString &fallback = {})
    {
        const QJsonValue v = o.value(key);
        if (v.isUndefined()) { if (required) fail(u"%1: \"%2\" is missing"_s.arg(where, key)); return fallback; }
        if (!v.isString()) { fail(u"%1: \"%2\" must be text"_s.arg(where, key)); return fallback; }
        return v.toString();
    }
    int integer(const QJsonObject &o, const QString &key, const QString &where, int lo, int hi, std::optional<int> fallback)
    {
        const QJsonValue v = o.value(key);
        if (v.isUndefined()) {
            if (!fallback) fail(u"%1: \"%2\" is missing"_s.arg(where, key));
            return fallback.value_or(lo);
        }
        const double d = v.toDouble(std::numeric_limits<double>::quiet_NaN());
        if (!v.isDouble() || d != std::floor(d) || d < lo || d > hi) {
            fail(u"%1: \"%2\" must be a whole number from %3 to %4"_s.arg(where, key).arg(lo).arg(hi));
            return lo;
        }
        return int(d);
    }
    bool boolean(const QJsonObject &o, const QString &key, const QString &where, bool fallback)
    {
        const QJsonValue v = o.value(key);
        if (v.isUndefined()) return fallback;
        if (!v.isBool()) { fail(u"%1: \"%2\" must be true or false"_s.arg(where, key)); return fallback; }
        return v.toBool();
    }
    QStringList strings(const QJsonObject &o, const QString &key, const QString &where)
    {
        const QJsonValue v = o.value(key);
        QStringList out;
        if (v.isUndefined()) return out;
        if (!v.isArray()) { fail(u"%1: \"%2\" must be a list"_s.arg(where, key)); return out; }
        for (const QJsonValue &x : v.toArray()) {
            if (!x.isString()) { fail(u"%1: \"%2\" must be a list of texts"_s.arg(where, key)); return {}; }
            out << x.toString();
        }
        return out;
    }
    QJsonObject object(const QJsonObject &o, const QString &key, const QString &where, bool required)
    {
        const QJsonValue v = o.value(key);
        if (v.isUndefined()) { if (required) fail(u"%1: \"%2\" is missing"_s.arg(where, key)); return {}; }
        if (!v.isObject()) { fail(u"%1: \"%2\" must be an object"_s.arg(where, key)); return {}; }
        return v.toObject();
    }
    // A file in the driver's folder: a plain name (and "{n}" where a fan number goes, if allowed)
    QString file(const QString &name, const QString &where, bool fanNumber = false)
    {
        static const QRegularExpression plain(u"^[A-Za-z0-9_]{1,64}$"_s);
        QString bare = name;
        if (fanNumber) bare.replace(u"{n}"_s, u"1"_s);
        if (!plain.match(bare).hasMatch()) fail(u"%1: \"%2\" is not a plain file name"_s.arg(where, name));
        return name;
    }
};
}

std::unique_ptr<JsonPlugin> JsonPlugin::parse(const QByteArray &json, const QString &id, QString *error)
{
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (!doc.isObject()) {
        *error = u"not valid JSON (%1)"_s.arg(pe.error == QJsonParseError::NoError ? u"not an object"_s : pe.errorString());
        return nullptr;
    }
    const QJsonObject o = doc.object();
    Reader r{ error };
    auto p = std::make_unique<JsonPlugin>();
    if (!r.only(o, { u"solwind"_s, u"id"_s, u"kind"_s, u"version"_s, u"description"_s, u"module"_s, u"priority"_s,
                     u"fan"_s, u"keyboard"_s }, u"the file"_s))
        return nullptr;
    if (o.value(u"solwind"_s).toInt(0) != 1 || !o.value(u"solwind"_s).isDouble()) {
        *error = u"\"solwind\" must be 1 (the schema this Solwind reads)"_s;
        return nullptr;
    }
    Meta &m = p->m_meta;
    m.id = r.str(o, u"id"_s, u"the file"_s, true);
    if (r.ok && m.id != id) r.fail(u"its id \"%1\" isn't its place in the plugin folder (%2)"_s.arg(m.id, id));
    m.brand = m.id.section(u'/', 0, 0);
    m.kind = r.str(o, u"kind"_s, u"the file"_s, true);
    if (r.ok && m.kind != u"fan"_s && m.kind != u"keyboard"_s) r.fail(u"\"kind\" must be fan or keyboard"_s);
    m.version = r.str(o, u"version"_s, u"the file"_s, true);
    m.description = r.str(o, u"description"_s, u"the file"_s, false);
    m.module = r.str(o, u"module"_s, u"the file"_s, false);
    m.priority = r.integer(o, u"priority"_s, u"the file"_s, 0, 1000, 100);
    if (!r.ok) return nullptr;
    if (o.contains(m.kind == u"fan"_s ? u"keyboard"_s : u"fan"_s)) {
        *error = u"a %1 plugin has no \"%2\" part"_s.arg(m.kind, m.kind == u"fan"_s ? u"keyboard"_s : u"fan"_s);
        return nullptr;
    }

    if (m.kind == u"keyboard"_s) {
        const QString w = u"keyboard"_s;
        const QJsonObject k = r.object(o, w, u"the file"_s, true);
        r.only(k, { u"backend"_s, u"lights"_s, u"name"_s, u"driver"_s, u"rgb"_s, u"brightness"_s, u"tested"_s,
                    u"effectsTested"_s, u"atStart"_s }, w);
        JsonKeyboardSpec s;
        s.backend = r.str(k, u"backend"_s, w, true);
        static const QRegularExpression backendRe(u"^[a-z0-9-]{1,32}$"_s);
        if (r.ok && !backendRe.match(s.backend).hasMatch()) r.fail(u"keyboard: \"backend\" may only have a-z, 0-9 and -"_s);
        s.lights = r.str(k, u"lights"_s, w, true);
        if (r.ok && s.lights != u"single"_s && s.lights != u"zoned"_s && s.lights != u"named"_s)
            r.fail(u"keyboard: \"lights\" must be single, zoned or named"_s);
        s.name = r.str(k, u"name"_s, w, s.lights == u"named"_s);
        s.driver = r.str(k, u"driver"_s, w, false);
        s.rgb = r.boolean(k, u"rgb"_s, w, false);
        s.brightness = r.boolean(k, u"brightness"_s, w, true);
        if (r.ok && !s.rgb && !s.brightness) r.fail(u"keyboard: a light needs a colour (rgb) or a brightness"_s);
        s.tested = r.strings(k, u"tested"_s, w);
        s.effectsTested = r.strings(k, u"effectsTested"_s, w);
        const QString at = r.str(k, u"atStart"_s, w, false, u"never"_s);
        if (at == u"never"_s) s.atStart = KeyboardPlugin::AtStart::Never;
        else if (at == u"whenStaticAndOn"_s) s.atStart = KeyboardPlugin::AtStart::WhenStaticAndOn;
        else if (at == u"always"_s) s.atStart = KeyboardPlugin::AtStart::Always;
        else r.fail(u"keyboard: \"atStart\" must be never, whenStaticAndOn or always"_s);
        if (!r.ok) return nullptr;
        p->m_keyboard = std::make_unique<JsonKeyboard>(s);
        return p;
    }

    const QString w = u"fan"_s;
    const QJsonObject f = r.object(o, w, u"the file"_s, true);
    r.only(f, { u"trust"_s, u"match"_s, u"hwmon"_s, u"mode"_s, u"fans"_s, u"pwmMax"_s, u"minPercent"_s, u"temperature"_s,
                u"configId"_s, u"conflicts"_s, u"firmwareTakesOver"_s }, w);
    JsonFanSpec &s = p->m_fan;
    const QString trust = r.str(f, u"trust"_s, w, true);
    if (trust == u"readOnly"_s) s.trust = FanPlugin::Trust::ReadOnly;
    else if (trust == u"untested"_s) s.trust = FanPlugin::Trust::Untested;
    else if (trust == u"writeTested"_s) s.trust = FanPlugin::Trust::WriteTested;
    else r.fail(u"fan: \"trust\" must be readOnly, untested or writeTested"_s);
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
    // Only the hwmon fan files (Documentation/hwmon/sysfs-interface): what solwind fan-permission gives, nothing else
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
        r.only(fo, { u"name"_s, u"pwm"_s }, u"fan.fans"_s);
        JsonFanSpec::Fan one{ r.str(fo, u"name"_s, u"fan.fans"_s, true), r.file(r.str(fo, u"pwm"_s, u"fan.fans"_s, true), u"fan.fans.pwm"_s) };
        if (r.ok && !speedRe.match(one.pwm).hasMatch())
            r.fail(u"fan.fans: \"%1\" is not a speed file (pwm<N> or fan<N>_target)"_s.arg(one.pwm));
        if (r.ok && (one.name.isEmpty() || one.name.size() > 32)) r.fail(u"fan.fans: a fan's \"name\" has 1 to 32 characters"_s);
        s.fans << one;
    }
    s.pwmMax = r.integer(f, u"pwmMax"_s, w, 1, 65535, 255);
    s.minPercent = r.integer(f, u"minPercent"_s, w, 0, 100, std::nullopt);
    s.temperature = r.str(f, u"temperature"_s, w, false, u"cpu"_s);
    if (r.ok && s.temperature != u"cpu"_s) r.file(s.temperature, u"fan.temperature"_s);
    s.configId = r.str(f, u"configId"_s, w, false, m.id);
    if (r.ok && (s.configId.isEmpty() || s.configId.size() > 64)) r.fail(u"fan: \"configId\" has 1 to 64 characters"_s);
    const QStringList conflicts = r.strings(f, u"conflicts"_s, w);
    for (const QString &c : conflicts) if (c != u"nbfc"_s) r.fail(u"fan: unknown conflict \"%1\" (known: nbfc)"_s.arg(c));
    s.conflictsNbfc = conflicts.contains(u"nbfc"_s);
    s.firmwareTakesOver = r.boolean(f, u"firmwareTakesOver"_s, w, false);
    if (!r.ok) return nullptr;
    return p;
}

FanPlugin *JsonPlugin::createFan(const PluginHost &host, QObject *parent)
{
    if (m_meta.kind != u"fan"_s || JsonFan::find(m_fan, host.paths()).isEmpty()) return nullptr;
    return new JsonFan(m_meta.id, m_fan, host, parent);
}

QList<const KeyboardPlugin *> JsonPlugin::keyboardPlugins() const
{
    if (!m_keyboard) return {};
    return { m_keyboard.get() };
}

// ---------- keyboard ----------

QList<KbdLight> JsonKeyboard::match(const KbdCandidates &c) const
{
    const auto fits = [&](const KbdLight &l) {
        if (!m_spec.driver.isEmpty() && l.driver != m_spec.driver) return false;
        return m_spec.rgb ? KbdCandidates::isRgb(l) : l.x.contains(u"brightness"_s);
    };
    if (m_spec.lights == u"single"_s) return c.single && fits(*c.single) ? QList<KbdLight>{ *c.single } : QList<KbdLight>();
    if (m_spec.lights == u"zoned"_s) {
        if (c.zoned.isEmpty() || !std::all_of(c.zoned.begin(), c.zoned.end(), fits)) return {};
        return c.zoned;
    }
    for (const KbdLight &l : c.leds) if (l.name == m_spec.name && fits(l)) return { l };
    return {};
}

bool JsonKeyboard::writable(const QList<KbdLight> &lights) const
{
    if (lights.isEmpty()) return false;
    return std::all_of(lights.begin(), lights.end(), [&](const KbdLight &l) {
        return (!m_spec.brightness || l.w.contains(u"brightness"_s)) && (!m_spec.rgb || l.w.contains(u"multi_intensity"_s));
    });
}

std::optional<QColor> JsonKeyboard::shownColor(const KbdLight &first, const KbdFormat &f) const
{
    return m_spec.rgb ? kbd::multiColor(first, f) : std::nullopt;
}

// ---------- fans ----------

JsonFan::JsonFan(QString id, JsonFanSpec spec, const PluginHost &host, QObject *parent)
    : FanPlugin(parent), m_id(std::move(id)), m_spec(std::move(spec)), m_host(host)
{
    const Paths &paths = m_host.paths();
    m_dir = find(m_spec, paths);
    // "{board_name}" and the like: DMI fields (only names, never paths)
    m_config = m_spec.configId;
    static const QRegularExpression field(u"\\{([a-z_]{1,32})\\}"_s);
    for (const QRegularExpressionMatch &mt : field.globalMatch(m_spec.configId))
        m_config.replace(mt.captured(0), sysfs::dmi(paths, mt.captured(1)));
    m_config = m_config.simplified();
    for (const JsonFanSpec::Fan &f : m_spec.fans) m_fans << Fan{ f.name };
    m_pct = QList<int>(m_spec.fans.size(), -1);
    m_mode = QList<int>(m_spec.sharedMode() ? 1 : m_spec.fans.size(), m_spec.autoValue);
    m_timer.setInterval(5000);
    connect(&m_timer, &QTimer::timeout, this, &JsonFan::poll);
}

QString JsonFan::find(const JsonFanSpec &spec, const Paths &paths)
{
    for (auto it = spec.dmi.begin(); it != spec.dmi.end(); ++it)
        if (!it.value().contains(sysfs::dmi(paths, it.key()))) return QString();
    QStringList files = spec.hwmonFiles;
    for (int i = 0; i < spec.fans.size(); ++i) files << spec.fans[i].pwm << spec.modeOf(i);
    files.removeDuplicates();
    return sysfs::findHwmon(paths, spec.hwmonName, files);
}

int JsonFan::pwmOf(int percent) const
{
    const int floor = int(std::ceil(m_spec.minPercent * m_spec.pwmMax / 100.0));
    return std::clamp(int(std::lround(std::clamp(percent, 0, 100) * m_spec.pwmMax / 100.0)), floor, m_spec.pwmMax);
}

QStringList JsonFan::modeFiles() const
{
    if (m_spec.sharedMode()) return { m_spec.modeFile };
    QStringList out;
    for (int i = 0; i < m_spec.fans.size(); ++i) out << m_spec.modeOf(i);
    return out;
}

QStringList JsonFan::writeFiles() const
{
    QStringList out = modeFiles();
    for (const JsonFanSpec::Fan &f : m_spec.fans) out << f.pwm;
    out.removeDuplicates();
    return out;
}

void JsonFan::start()
{
    m_nbfc = m_spec.conflictsNbfc && sysfs::nbfcRuns(m_host.paths());
    m_writable = sysfs::allWritable(m_dir, writeFiles());
    // Left by a solwindd that died without its hand-back: nothing watches these fans now. (Only by a plugin that may
    // write at all: an untested one only reads, and the manual mode may be another program's.)
    if (m_spec.mayWrite() && m_writable && !m_nbfc)
        for (const QString &f : modeFiles())
            if (sysfs::readInt(m_dir + u'/' + f) == m_spec.manual) { QString e; put(f, m_spec.autoValue, &e); }
    m_timer.start();
    poll();
}

void JsonFan::setFast(bool fast)
{
    const int ms = fast ? 3000 : 5000;
    if (m_timer.interval() != ms) m_timer.setInterval(ms);
}

void JsonFan::poll()
{
    ++m_seq;
    const Paths &paths = m_host.paths();
    // The driver loaded again can come back as another hwmon<n>, and its old number can be another driver's now:
    // looked up again whenever the folder isn't this driver's any more
    bool moved = false;
    if (!sameDriver()) {
        const QString d = find(m_spec, paths);
        moved = d != m_dir;
        m_dir = d;
    }
    if (m_spec.temperature == u"cpu"_s) {
        if (m_tempFile.isEmpty() || !QFileInfo::exists(m_tempFile)) m_tempFile = sysfs::cpuTempFile(paths);
    } else {
        m_tempFile = m_dir.isEmpty() ? QString() : m_dir + u'/' + m_spec.temperature;
    }
    const bool nbfc = m_spec.conflictsNbfc && sysfs::nbfcRuns(paths);
    const bool writable = sysfs::allWritable(m_dir, writeFiles());
    const QStringList modes = modeFiles();
    const bool up = !m_dir.isEmpty() && QFileInfo::exists(m_dir + u'/' + modes.first());
    bool modesRead = up && m_up;                          // (just back: nothing is judged from this first read)
    for (int k = 0; k < modes.size(); ++k) {
        const auto v = up ? sysfs::readInt(m_dir + u'/' + modes[k]) : std::nullopt;
        if (!v) modesRead = false;
        m_mode[k] = int(v.value_or(m_spec.autoValue));
    }
    m_temp = sysfs::readMilliCelsius(m_tempFile);

    // The firmware took fans back by itself (only if the file says it does that on purpose): left to it. Only from a
    // mode file read well that says "auto": a failed read or another mode (full speed) isn't taken for it.
    const auto modeAt = [&](int i) { return m_mode[m_spec.sharedMode() ? 0 : i]; };
    const auto manualAt = [&](int i) { return modeAt(i) == m_spec.manual; };
    QList<int> takenBack;
    if (m_spec.firmwareTakesOver && modesRead)
        for (int i = 0; i < m_pct.size(); ++i) if (m_pct[i] >= 0 && modeAt(i) == m_spec.autoValue) takenBack << i;
    for (int i : takenBack) m_pct[i] = -1;

    const bool anySpeed = std::any_of(m_pct.begin(), m_pct.end(), [](int p) { return p >= 0; });
    QList<Fan> fans = m_fans;
    for (int i = 0; i < fans.size(); ++i) {
        const auto pwm = up ? sysfs::readInt(m_dir + u'/' + m_spec.fans[i].pwm) : std::nullopt;
        Fan &f = fans[i];
        f.temp = m_temp;
        f.current = pwm ? std::clamp(double(*pwm) * 100.0 / m_spec.pwmMax, 0.0, 100.0) : 0;
        // What the driver really does; with one mode file, a fan asked to be automatic next to one with a speed runs
        // with that one (it counts as handed back)
        f.autoControl = !manualAt(i) || (m_spec.sharedMode() && m_pct[i] < 0 && anySpeed);
        f.target = f.autoControl ? f.current : m_pct[i];
    }
    const bool changedNow = moved || nbfc != m_nbfc || writable != m_writable || up != m_up;
    m_nbfc = nbfc;
    m_writable = writable;
    m_up = up;
    m_fans = fans;
    if (!takenBack.isEmpty()) {
        const QString why = m_host.t(u"The firmware took the fans back; Solwind leaves them to it"_s);
        // (one mode file: all of them went back)
        if (m_spec.sharedMode() || takenBack.size() == m_pct.size()) emit handedBack(-1, why);
        else for (int i : takenBack) emit handedBack(i, why);
    }
    emit statusRead(up);
    if (changedNow) emit changed();
}

QString JsonFan::blockedReason(bool withHolding) const
{
    Q_UNUSED(withHolding)
    if (m_dir.isEmpty()) return m_host.t(u"The fans' driver isn't there (hwmon \"%1\")"_s).arg(m_spec.hwmonName);
    if (m_nbfc) return m_host.t(u"The NBFC service is running and drives these fans too. Stop it first: sudo nbfc stop"_s);
    if (!m_writable)
        return m_host.t(u"Solwind can't write the fan speed: these files of the driver need a write permission: %1"_s)
            .arg(writeFiles().join(u", "_s));
    return QString();
}

bool JsonFan::put(const QString &file, int value, QString *error)
{
    return sysfs::write(m_dir + u'/' + file, QByteArray::number(value), error);
}

bool JsonFan::sameDriver() const
{
    return !m_dir.isEmpty() && sysfs::readText(m_dir + u"/name"_s) == m_spec.hwmonName
        && QFileInfo::exists(m_dir + u'/' + modeFiles().first());
}

QString JsonFan::apply()
{
    QString error;
    // Never into a folder that isn't this driver's any more (a reload gave its hwmon number to another one)
    if (!sameDriver()) return m_host.t(u"The fans' driver isn't there (hwmon \"%1\")"_s).arg(m_spec.hwmonName);
    const bool anySpeed = std::any_of(m_pct.begin(), m_pct.end(), [](int p) { return p >= 0; });
    // Back to the firmware only needs the permission, NBFC or not: it never leaves a fan slower than the firmware would
    if (!anySpeed) {
        if (m_dir.isEmpty() || !m_writable) return blockedReason();
    } else if (const QString b = blockedReason(); !b.isEmpty()) {
        return b;
    }
    const QStringList modes = modeFiles();
    if (m_spec.sharedMode()) {
        if (!anySpeed) {
            if (!put(modes[0], m_spec.autoValue, &error)) return error;
            m_mode[0] = m_spec.autoValue;
            return QString();
        }
        if (m_mode[0] != m_spec.manual) {
            if (!put(modes[0], m_spec.manual, &error)) return error;
            m_mode[0] = m_spec.manual;
        }
        const int top = *std::max_element(m_pct.begin(), m_pct.end());
        for (int i = 0; i < m_pct.size(); ++i) {
            if (put(m_spec.fans[i].pwm, pwmOf(m_pct[i] < 0 ? top : m_pct[i]), &error)) continue;
            // Not left in manual mode at a speed nobody chose
            QString ignored;
            if (put(modes[0], m_spec.autoValue, &ignored)) m_mode[0] = m_spec.autoValue;
            return error;
        }
        return QString();
    }
    for (int i = 0; i < m_pct.size(); ++i) {
        if (m_pct[i] < 0) {
            if (m_mode[i] == m_spec.autoValue) continue;
            if (!put(modes[i], m_spec.autoValue, &error)) return error;
            m_mode[i] = m_spec.autoValue;
            continue;
        }
        if (m_mode[i] != m_spec.manual) {
            if (!put(modes[i], m_spec.manual, &error)) return error;
            m_mode[i] = m_spec.manual;
        }
        if (put(m_spec.fans[i].pwm, pwmOf(m_pct[i]), &error)) continue;
        QString ignored;
        if (put(modes[i], m_spec.autoValue, &ignored)) m_mode[i] = m_spec.autoValue;
        return error;
    }
    return QString();
}

void JsonFan::finish(const Done &done, const QString &error)
{
    if (done) QTimer::singleShot(0, this, [done, error] { done(error.isEmpty(), error); });
    QTimer::singleShot(0, this, &JsonFan::poll);
}

// What was refused or failed isn't kept: a later command must not carry it out
void JsonFan::change(const std::function<void()> &what, const Done &done)
{
    const QList<int> before = m_pct;
    what();
    const QString error = apply();
    if (!error.isEmpty()) {
        m_pct = before;
        // A fan apply() put back on automatic after a failed write is automatic now, not "taken back by the firmware"
        for (int i = 0; i < m_pct.size(); ++i)
            if (m_mode[m_spec.sharedMode() ? 0 : i] != m_spec.manual) m_pct[i] = -1;
    }
    finish(done, error);
}

void JsonFan::setPercent(int fan, int pct, Done done)
{
    if (fan < 0 || fan >= m_pct.size()) { finish(done, m_host.t(u"No such fan"_s)); return; }
    change([&] { m_pct[fan] = std::clamp(pct, 0, 100); }, done);
}

void JsonFan::setAuto(int fan, Done done)
{
    if (fan >= m_pct.size()) { finish(done, m_host.t(u"No such fan"_s)); return; }
    change([&] { if (fan < 0) m_pct.fill(-1); else m_pct[fan] = -1; }, done);
}

void JsonFan::releaseAll(Done done)
{
    change([&] { m_pct.fill(-1); }, done);
}

QStringList JsonFan::handBackCommand() const
{
    // (a plugin that may not write never takes the fans over: nothing to give back)
    if (m_dir.isEmpty() || !m_spec.mayWrite()) return {};
    // (the value is a whole number 0-9 checked when the file was read; the files are plain names in the folder)
    QStringList out{ u"sh"_s, u"-c"_s, u"for f; do echo %1 > \"$f\"; done"_s.arg(m_spec.autoValue), u"sh"_s };
    for (const QString &f : modeFiles()) out << m_dir + u'/' + f;
    return out;
}
