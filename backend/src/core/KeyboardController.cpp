#include "KeyboardController.h"

#include "I18n.h"
#include "JsCompat.h"
#include "KeyboardColors.h"
#include "KeyboardRule.h"
#include "Settings.h"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

using namespace Qt::StringLiterals;

KeyboardController::KeyboardController(const Paths &paths, Settings &settings, const I18n &i18n, bool control, QObject *parent)
    : QObject(parent), m_paths(paths), m_settings(settings), m_i18n(i18n), m_control(control)
{
    now = [] { return QDateTime::currentMSecsSinceEpoch(); };
    m_io = new KbdIo(paths);
    m_io->moveToThread(&m_ioThread);
    connect(&m_ioThread, &QThread::finished, m_io, &QObject::deleteLater);
    connect(m_io, &KbdIo::scanned, this, [this](quint64 tag, const QString &text) {
        if (auto f = m_scans.take(tag)) f(text);
    });
    connect(m_io, &KbdIo::written, this, [this](quint64 tag, const QString &err) {
        if (auto f = m_writes.take(tag)) f(err);
    });
    connect(m_io, &KbdIo::readDone, this, [this](quint64 tag, const QStringList &c, const QList<bool> &ok) {
        if (auto f = m_reads.take(tag)) f(c, ok);
    });
    m_externalRetry.setSingleShot(true);
    connect(&m_externalRetry, &QTimer::timeout, this, [this] { if (!m_quitting) refresh(); });
    m_ioThread.setObjectName(u"keyboard"_s);
    m_ioThread.start();

    m_flush.setSingleShot(true);
    connect(&m_flush, &QTimer::timeout, this, &KeyboardController::writeNext);
    m_recover.setSingleShot(true);
    connect(&m_recover, &QTimer::timeout, this, [this] { refresh([this] { tryRecover(); }); });
    m_healthy.setSingleShot(true);
    m_healthy.setInterval(60000);
    connect(&m_healthy, &QTimer::timeout, this, [this] { m_recoverTries = 0; });
    connect(&m_effectTimer, &QTimer::timeout, this, &KeyboardController::tick);
    m_saveSpeed.setSingleShot(true);
    m_saveSpeed.setInterval(500);
    connect(&m_saveSpeed, &QTimer::timeout, this, [this] { m_settings.setKbd({ { u"speed"_s, m_speed } }); });
    m_saveRange.setSingleShot(true);
    m_saveRange.setInterval(500);
    connect(&m_saveRange, &QTimer::timeout, this, [this] { m_settings.setKbd({ { u"min"_s, m_minLevel }, { u"max"_s, m_maxLevel } }); });
    m_wake.setInterval(5000);
    connect(&m_wake, &QTimer::timeout, this, [this] {
        const qint64 t = now();
        const qint64 gap = t - m_lastAwake;
        m_lastAwake = t;
        if (gap > wakeGap) afterWake("the clock jumped");
        else if (!m_wakeReading) { m_awakeBrightness = m_brightness; seedHwChanged(); }
    });
    // A second look a few seconds after the fix: the firmware may light the keyboard after the first read
    m_wakeVerify.setSingleShot(true);
    m_wakeVerify.setInterval(3000);
    connect(&m_wakeVerify, &QTimer::timeout, this, &KeyboardController::verifyWake);
}

KeyboardController::~KeyboardController()
{
    m_ioThread.quit();
    m_ioThread.wait();
}

void KeyboardController::start()
{
    m_lastAwake = now();
    m_t0 = now();
    refresh();
}

// ---------- reading ----------

// One read at a time. A request during a read gets a fresh read right after it (its callback runs after that one),
// so no callback is lost and none gets a state read before it asked
void KeyboardController::refresh(std::function<void()> done)
{
    if (done) m_readWaiting << done;
    if (m_reading) { m_readAgain = true; return; }
    m_readCurrent = m_readWaiting;
    m_readWaiting.clear();
    m_readAgain = false;
    m_reading = true;
    const quint64 tag = ++m_tag;
    m_scans.insert(tag, [this, tag](const QString &text) {
        m_reading = false;                                // (Cmd: not busy while its callback runs)
        parse(text, tag);
        const auto cbs = m_readCurrent;
        m_readCurrent.clear();
        for (const auto &f : cbs) f();
        if (m_readAgain) refresh();
        emit changed();
    });
    QMetaObject::invokeMethod(m_io, [io = m_io, tag] { io->scan(tag); }, Qt::QueuedConnection);
}

void KeyboardController::parse(const QString &text, quint64 readTag)
{
    m_lastScan = text;
    const KbdFound f = KeyboardParse::parse(text, m_dmi[0], m_plugins);
    m_unsupportedName = f.unsupportedName;
    m_unsupportedDriver = f.unsupportedDriver;
    if (f.dmi) m_dmi = *f.dmi;
    if (f.kernel) m_kernel = *f.kernel;
    const bool firstRead = !m_ready;
    if (!m_ready) loadSaved();                            // the saved effect settings, on the first read
    m_ruleAt = f.ruleAt;
    m_ruleLegacy = f.ruleLegacy;

    const bool newLight = f.plugin && !m_plugin;
    if ((newLight || firstRead) && f.plugin && f.plugin->hasBrightness()) QTimer::singleShot(0, this, [this] { seedHwChanged(); });
    // A brightness this read can't have seen (still waiting, or written after the read was asked) stays
    const bool brightnessNewer = m_plugin && f.plugin && (m_pendingBrightness || m_brightTag > readTag);
    m_plugin = f.plugin;
    m_zones = f.zones;
    m_zoneNames = f.zoneNames;
    m_zonePlace = f.zonePlace;
    m_name = f.name;
    m_driver = f.driver;
    m_writable = f.writable;
    m_maxBrightness = f.maxBrightness;
    if (!brightnessNewer) m_brightness = f.brightness;
    m_brightAt = now();
    if (firstRead || newLight) m_awakeBrightness = m_brightness;
    // The light shows the chosen colour unless an effect is chosen: while one is selected (also when a write error
    // stopped it or there's no permission) it may still show one of the effect's frames; the chosen colour is kept
    // then. An effect saved on a light that has no effects (settings from another keyboard) doesn't count.
    const KbdSettings saved = m_settings.kbd();
    const bool fromHw = !effectsAllowed() || (m_effect == u"static"_s && saved.effect == u"static"_s);
    // At start-up a static light gets the saved colour again instead of being read back: the module writes colour x
    // brightness to the hardware and reads that scaled value back as the colour after a reboot, so it would darken
    // a little more on every reboot. Not while it's off (Fn): writing a colour must not turn it on.
    const bool applySaved = firstRead && fromHw && !saved.color.isEmpty() && m_brightness > 0 && m_plugin
                         && m_plugin->atStart() == KeyboardPlugin::AtStart::WhenStaticAndOn;
    m_format = f.format;
    m_colorShown = f.shownColor.has_value();
    // With a colour per zone, what one zone shows is not the chosen colour, and whether the module or the firmware kept
    // the others isn't known: they are written again to every light that is new (not one that is off), whatever its atStart
    const bool ownZones = !zoneColors().isEmpty();
    const bool applyZones = (firstRead || newLight) && fromHw && ownZones && m_brightness > 0;
    if (fromHw && !applySaved && !ownZones && f.shownColor) m_color = *f.shownColor;
    m_notes = f.notes;

    // A colour that can't be read back (ASUS TUF) is applied once at start; one that can, above
    if ((!m_ready || newLight) && m_plugin && m_plugin->atStart() == KeyboardPlugin::AtStart::Always && m_writable && !saved.color.isEmpty())
        queueColor();
    if ((applySaved || applyZones) && m_writable) queueColor();
    m_ready = true;
    updateTimers();
    if (!m_plugin && std::any_of(m_plugins.cbegin(), m_plugins.cend(), [](const KeyboardPlugin *p) { return p->externalPending(); }))
        // (often in the first minute: at login a server can come after solwindd)
        m_externalRetry.start(m_externalTries++ < 20 ? 3000 : 30000);
    if (m_plugin) m_externalTries = 0;
}

void KeyboardController::loadSaved()
{
    const KbdSettings k = m_settings.kbd();
    // Older versions could save a colour cycle on the single chosen colour (it can't cycle): the colour list then
    m_source = k.effect == u"cycle"_s && k.source == u"single"_s ? u"multi"_s : k.source;
    m_colors = k.colors;
    m_speed = k.speed;
    m_theme = k.theme;
    m_themeCount = k.themeCount;
    m_minLevel = k.min;
    m_maxLevel = k.max;
    if (!k.color.isEmpty()) m_color = QColor::fromString(k.color);
    m_zoneColors.clear();
    for (const QString &c : k.zoneColors) m_zoneColors << Qml::hex(QColor::fromString(c));   // ("#RRGGBB", however saved)
    m_effect = k.effect;
    m_t0 = now();
}

void KeyboardController::readFiles(const QStringList &files, std::function<void(const QStringList &, const QList<bool> &)> done)
{
    const quint64 tag = ++m_tag;
    m_reads.insert(tag, std::move(done));
    QMetaObject::invokeMethod(m_io, [io = m_io, files, tag] { io->read(files, tag); }, Qt::QueuedConnection);
}

bool KeyboardController::colorKnown() const { return m_colorShown || !m_settings.kbd().color.isEmpty(); }

// ---------- writing ----------

QString KeyboardController::colorValue(const QColor &c, double level) const
{
    if (m_plugin) return m_plugin->colorValue(c, level, m_format);
    return kbd::intensity(c, level, m_format);            // (none found: the plain form, never written)
}

QString KeyboardController::colorPath(const QString &zone) const
{
    return m_plugin ? m_plugin->colorPath(zone) : zone + u"/multi_intensity"_s;
}

void KeyboardController::setBrightness(double b)
{
    if (!hasBrightness()) return;
    recoverAgain();
    if (!m_writable) { refresh(); return; }               // no permission: nothing changes; it may have been granted meanwhile
    const double v = js::max(0, js::min(m_maxBrightness, js::round(b)));
    m_brightness = std::isfinite(v) ? int(v) : 0;         // (callers give numbers; never int(NaN))
    if (!m_wakeReading) m_awakeBrightness = m_brightness;
    if (available() && !m_quitting) {
        m_pendingBrightness = QString::number(m_brightness);
        flushSoon();
    }
    emit changed();
}

void KeyboardController::setColor(const QColor &in)
{
    if (!rgb()) return;
    recoverAgain();
    if (!m_writable) { refresh(); return; }
    const QColor c = Qml::lighter(in, 1);
    m_color = Qml::rgba(c.redF(), c.greenF(), c.blueF(), 1);
    QJsonObject patch{ { u"color"_s, Qml::hex(m_color) } };
    if (!m_zoneColors.isEmpty()) {                        // one colour for the whole keyboard again
        m_zoneColors.clear();
        patch.insert(u"zoneColors"_s, QJsonArray());
    }
    m_settings.setKbd(patch);
    if (!effectActive()) queueColor();                    // with an effect running, the next frame applies it
    emit changed();
    showIfDark();
}

void KeyboardController::setZoneColors(const QStringList &colors)
{
    if (zoneNames().isEmpty() || colors.size() != zoneNames().size()) return;
    recoverAgain();
    if (!m_writable) { refresh(); return; }
    m_zoneColors.clear();
    for (const QString &c : colors) m_zoneColors << Qml::hex(Qml::lighter(QColor::fromString(c), 1));
    m_settings.setKbd({ { u"zoneColors"_s, QJsonArray::fromStringList(m_zoneColors) } });
    if (!effectActive()) queueColor();                    // (an effect is one colour: these come back with static)
    emit changed();
    showIfDark();
}

void KeyboardController::showIfDark()
{
    // Picking a colour at brightness 0 shows nothing: turn the light on so the user sees it. The key that turns the
    // light off (Fn) changes the brightness behind Solwind's back, so a value older than a second is read again.
    if (!hasBrightness()) return;
    const qint64 age = now() - m_brightAt;
    if (m_brightness == 0) setBrightness(m_maxBrightness);
    else if ((age < 0 || age > 1000) && !m_brightReading && !m_pendingBrightness) {
        m_brightAt = now();
        m_brightReading = true;
        readFiles({ dir() + u"/brightness"_s }, [this](const QStringList &c, const QList<bool> &ok) {
            m_brightReading = false;
            const double b = js::parseInt(c.value(0));
            // (a brightness the user set meanwhile wins over what was read before it was written)
            if (!ok.value(0) || !std::isfinite(b) || !hasBrightness() || m_pendingBrightness) return;
            m_brightness = int(b);
            if (b == 0) setBrightness(m_maxBrightness);
            emit changed();
        });
    }
}

void KeyboardController::queueColor()
{
    if (!available() || m_quitting) return;
    m_pendingColor = chosenValues();
    flushSoon();
}

// Changes show at once; the files are written at most every 80 ms (one zone) / 250 ms (more), colour first
void KeyboardController::flushSoon()
{
    if (!m_flush.isActive()) {
        m_flush.setInterval(m_zones.size() > 1 ? 250 : 80);
        m_flush.start();
    }
}

QStringList KeyboardController::chosenValues() const
{
    const QStringList own = zoneColors();
    QStringList values;
    for (qsizetype i = 0; i < m_zones.size(); ++i)
        values << colorValue(own.isEmpty() ? m_color : QColor::fromString(own[m_zonePlace[i]]), 1);
    return values;
}

QStringList KeyboardController::batch(const std::optional<QStringList> &colors, const std::optional<QString> &brightness) const
{
    QStringList pv;
    // (zones that came since the values were made take the last one; the next read sorts them out)
    if (colors) for (qsizetype i = 0; i < m_zones.size(); ++i) pv << colorPath(m_zones[i]) << colors->value(i, colors->constLast());
    if (brightness && hasBrightness()) for (const QString &z : m_zones) pv << z + u"/brightness"_s << *brightness;
    return pv;
}

void KeyboardController::writeNext()
{
    const QStringList pv = batch(m_pendingColor, m_pendingBrightness);
    const bool brightness = m_pendingBrightness.has_value();
    m_pendingColor.reset();
    m_pendingBrightness.reset();
    if (!pv.isEmpty()) write(pv, nullptr);
    if (brightness) m_brightTag = m_tag;
}

void KeyboardController::write(const QStringList &pv, std::function<void(const QString &)> done, bool frame)
{
    if (!m_control) { if (done) done(QString()); return; }   // read-only controller: never written
    const quint64 tag = ++m_tag;
    if (frame) m_frameInFlight = true;
    m_writes.insert(tag, [this, frame, done, pv](const QString &err) {
        if (frame) m_frameInFlight = false;
        emit wrote(pv, err);
        if (!err.isEmpty()) writeFailed(err);
        if (done) done(err);
    });
    QMetaObject::invokeMethod(m_io, [io = m_io, pv, tag] { io->write(pv, tag); }, Qt::QueuedConnection);
}

// An effect's colour, the same on every zone
void KeyboardController::sendFrame(const QString &value)
{
    const QStringList pv = batch(QStringList(m_zones.size(), value), std::nullopt);
    if (!pv.isEmpty()) write(pv, nullptr, true);
}

void KeyboardController::writeFailed(const QString &why)
{
    // ("path: why"; the why of a plugin's light outside /sys has its translation too)
    const qsizetype cut = why.lastIndexOf(u": "_s);
    const QString said = cut < 0 ? why : why.left(cut + 2) + m_i18n.t(why.mid(cut + 2));
    m_error = m_i18n.t(u"Could not write to the keyboard light"_s) + (why.isEmpty() ? QString() : u": "_s + said);
    if (m_effect != u"static"_s) m_lostEffect = true;
    m_effect = u"static"_s;                               // the effect stops (not saved to settings)
    m_healthy.stop();
    updateTimers();
    emit changed();
    refresh([this] { scheduleRecover(); });               // the real value and permission, read again
}

// ---------- recovery ----------
// After a write error (the module was reloaded, the light went away, permission changed) the light is looked for
// again: after 2, 4, 8, 16, 32 s, then every minute while it is missing. Once it's there and writable, a stopped
// effect comes back, or the chosen colour is written again; the error goes once that works. A light that is there but
// keeps failing is left alone after 5 tries, until a permission action, a wake-up or a new colour, brightness or
// effect asked for; a minute without errors after a recovery resets the count, and so does a light that comes back after
// being missing.

void KeyboardController::scheduleRecover()
{
    if (m_quitting) return;
    if (m_recoverTries >= 5 && available()) return;
    m_recover.setInterval(int(std::min(60000.0, 2000 * std::pow(2, m_recoverTries))));
    m_recoverTries++;
    m_recover.start();
}

// Given up (5 tries, nothing is going to look again): another round
void KeyboardController::recoverAgain()
{
    if (m_recoverTries < 5 || m_recover.isActive() || m_healthy.isActive()) return;
    m_recoverTries = 0;
    scheduleRecover();
}

void KeyboardController::tryRecover()
{
    if (!available()) { m_lightMissing = true; scheduleRecover(); return; }
    if (m_lightMissing) {
        m_lightMissing = false;
        m_recoverTries = 0;
        // It has just appeared: udev may not have handed it to the user yet, so look once more before giving up
        if (!m_writable) { scheduleRecover(); return; }
    }
    if (!m_writable) return;                              // no permission: granting it brings the effect back (permDone)
    m_error.clear();
    const KbdSettings saved = m_settings.kbd();
    if (m_lostEffect) {
        m_lostEffect = false;
        restoreSavedEffect();
    } else if (rgb() && (!saved.color.isEmpty() || !zoneColors().isEmpty())) {
        // A static write failed: write the chosen colour again (if it fails again, the error comes back)
        if (!saved.color.isEmpty()) m_color = QColor::fromString(saved.color);
        queueColor();
    }
    m_healthy.start();
    updateTimers();
    emit changed();
}

// ---------- effects ----------

void KeyboardController::setEffect(const QString &e)
{
    recoverAgain();
    if (e == m_effect && !m_lostEffect) return;
    m_lostEffect = false;                                 // the user chose (also "static" after an error stopped the effect)
    if (e == u"cycle"_s && m_source == u"single"_s) setSource(u"multi"_s);   // a cycle needs more than one colour
    m_effect = e;
    m_settings.setKbd({ { u"effect"_s, e } });
    if (e == u"static"_s) queueColor();                   // effect off: back to the chosen colours
    else { m_t0 = now(); m_lastFrame.clear(); }
    updateTimers();
    emit changed();
}

bool KeyboardController::setSource(const QString &s)
{
    if (s == u"single"_s && m_effect == u"cycle"_s) return false;
    m_source = s;
    m_settings.setKbd({ { u"source"_s, s } });
    m_lastFrame.clear();
    emit changed();
    return true;
}

// The saved effect back (after a write error or a permission change); a cycle can't run on a single colour
void KeyboardController::restoreSavedEffect()
{
    const QString e = m_settings.kbd().effect;
    if (e == u"cycle"_s && m_source == u"single"_s) setSource(u"multi"_s);
    m_effect = e;
    m_lastFrame.clear();
    updateTimers();
}

void KeyboardController::setTheme(const QStringList &colors)
{
    if (colors == m_theme) return;
    m_theme = colors;
    m_settings.setKbd({ { u"theme"_s, QJsonArray::fromStringList(colors) } });
    emit changed();                                       // (a running effect takes them with its next frame)
}

void KeyboardController::setThemeCount(double n)
{
    m_themeCount = int(js::max(3, js::min(6, js::round(n))));
    m_settings.setKbd({ { u"themeCount"_s, m_themeCount } });
    emit changed();
}

void KeyboardController::setColors(const QStringList &list)
{
    m_colors = list.mid(0, 6);
    m_settings.setKbd({ { u"colors"_s, QJsonArray::fromStringList(m_colors) } });
    emit changed();
}

void KeyboardController::setSpeed(double v)
{
    // When the speed changes, continue from the same point of the breath (keep the phase)
    const qint64 t = now();
    const double p = ((t - m_t0) / 1000) / period();
    m_speed = js::max(0, js::min(1, v));
    m_t0 = t - p * period() * 1000;
    m_saveSpeed.start();
    updateTimers();
    emit changed();
}

// Lowest/highest level; if one passes the other, it pushes it along
void KeyboardController::setRange(double lo, double hi)
{
    lo = js::max(0, js::min(1, lo));
    hi = js::max(0, js::min(1, hi));
    if (lo > hi) { if (lo != m_minLevel) hi = lo; else lo = hi; }
    m_minLevel = lo;
    m_maxLevel = hi;
    m_saveRange.start();
    emit changed();
}

void KeyboardController::flushSaves()
{
    if (m_saveSpeed.isActive()) { m_saveSpeed.stop(); m_settings.setKbd({ { u"speed"_s, m_speed } }); }
    if (m_saveRange.isActive()) { m_saveRange.stop(); m_settings.setKbd({ { u"min"_s, m_minLevel }, { u"max"_s, m_maxLevel } }); }
}

QList<QColor> KeyboardController::themeColors() const
{
    return kbdcolor::theme(m_theme, m_themeCount);
}

QList<QColor> KeyboardController::cycle() const
{
    if (m_source == u"multi"_s) {
        QList<QColor> l;
        for (const QString &x : m_colors) l << Qml::lighter(QColor::fromString(x), 1);
        return l;
    }
    // (no colours of a theme yet, settings of an older Solwind: the chosen colour)
    if (m_source == u"theme"_s && !m_theme.isEmpty()) return themeColors();
    return { m_color };
}

void KeyboardController::tick()
{
    const QList<QColor> cy = cycle();
    const qsizetype n = cy.size();
    if (n == 0) return;
    if (m_frameInFlight) return;                          // (the last frame isn't written yet: this one is skipped)
    const qint64 t = now();
    if (t < m_t0) m_t0 = t;                               // the clock jumped back: start over instead of freezing
    const double tt = (t - m_t0) / 1000 / period();
    const double k = std::floor(tt);
    const double f = tt - k;
    const int idx = int(std::fmod(k, double(n)));
    if (m_cycleIndex != idx) { m_cycleIndex = idx; emit changed(); }
    QString v;
    if (m_effect == u"cycle"_s) {
        // Colour cycle: from colour k to the next with an ease-in/ease-out transition; the light never dims
        const double e = (1 - std::cos(M_PI * f)) / 2;
        v = kbdcolor::frame(n > 1 ? kbdcolor::mixHsv(cy[idx], cy[int(std::fmod(k + 1, double(n)))], e) : cy[0], 1, m_format);
    } else {
        // Breathing: one colour per breath; the colour changes at the darkest point (f = 0), nothing in between
        const double l = std::pow((1 - std::cos(2 * M_PI * f)) / 2, 1.8);
        v = kbdcolor::frame(cy[idx], m_minLevel + (m_maxLevel - m_minLevel) * l, m_format);
    }
    if (v != m_lastFrame) {
        m_lastFrame = v;
        sendFrame(v);
        emit wroteFrame(v);
    }
}

// The effect timer runs while an effect is active: ~80 frames per breath, 25 frames/s when fast, fewer when slow;
// zoned keyboards half that (one write per zone). The wake check runs while a light with a brightness is there.
void KeyboardController::updateTimers()
{
    if (effectActive()) {
        const int iv = int(js::max(40, js::min(100, period() * 1000 / 80)) * (m_zones.size() > 1 ? 2 : 1));
        if (!m_effectTimer.isActive()) { m_effectTimer.setInterval(iv); m_effectTimer.start(); }
        else if (m_effectTimer.interval() != iv) m_effectTimer.setInterval(iv);   // (restarts it)
    } else {
        m_effectTimer.stop();
    }
    const bool wake = available() && hasBrightness() && !m_quitting;
    if (wake && !m_wake.isActive()) m_wake.start();
    else if (!wake) m_wake.stop();
}

void KeyboardController::restoreForQuit(std::function<void()> done)
{
    flushSaves();
    const bool active = effectActive();
    const QStringList pv = batch(active ? std::optional<QStringList>(chosenValues()) : m_pendingColor, m_pendingBrightness);
    m_flush.stop();
    m_pendingColor.reset();
    m_pendingBrightness.reset();
    if (active) m_effect = u"static"_s;                   // not saved: the effect resumes on the next start
    // Nothing more is written after this (deliberate): no frame, no recovery, no wake fix
    m_quitting = true;
    m_recover.stop();
    m_healthy.stop();
    m_wakeVerify.stop();
    updateTimers();
    emit changed();
    if (pv.isEmpty() || !m_writable || !m_control) { done(); return; }
    write(pv, [done](const QString &) { done(); });
}

// ---------- after the computer wakes up ----------
// Going to sleep, the LED core turns the light off through the driver, and the HP module then keeps brightness 0
// (hp-wmi.c hp_kbd_set_brightness, LED_OFF path). On waking up the firmware lights it again, but the module still
// says 0, and every colour written afterwards is applied at that brightness (led-class-multicolor.c
// multi_intensity_store): the light stays on with its last colour and an effect looks frozen. So after a wake-up the
// light's brightness is read again; if it says 0 although it was on before sleeping and the key that turns it off
// (Fn) wasn't used (brightness_hw_changed didn't turn "0"; the module changes it only for the key), the brightness
// from before is written back, and looked at again 3 s later. A wake-up is logind's PrepareForSleep(false), or a jump
// of the wall clock between two runs of this check (timers don't count while asleep). Each one is logged.
void KeyboardController::goingToSleep()
{
    if (m_wakeReading) return;
    m_awakeBrightness = m_brightness;
    seedHwChanged();
}

void KeyboardController::wokeUp()
{
    m_lastAwake = now();                                  // (the clock check doesn't run it a second time)
    afterWake("logind");
}

// brightness_hw_changed as it is while awake (on start, every wake check, before sleeping): the key counts after a
// wake-up only if it changed to "0" since then
void KeyboardController::seedHwChanged()
{
    if (!available() || !hasBrightness()) return;
    readFiles({ dir() + u"/brightness_hw_changed"_s }, [this](const QStringList &c, const QList<bool> &ok) {
        if (m_wakeReading) return;
        const QString hw = ok.value(0) ? c.value(0).trimmed() : u"none"_s;
        // The key was pressed since the last look: its brightness is the one from before sleeping now
        if (!m_hwSeen.isEmpty() && hw != m_hwSeen) {
            bool num = false;
            const int v = hw.toInt(&num);
            if (num && v >= 0) m_awakeBrightness = v;
        }
        m_hwSeen = hw;
    });
}

void KeyboardController::lookAfterWake(std::function<void(const WakeLook &)> done)
{
    readFiles({ dir() + u"/brightness"_s, dir() + u"/brightness_hw_changed"_s },
              [this, done = std::move(done)](const QStringList &c, const QList<bool> &ok) {
        WakeLook l;
        bool num = false;
        const int b = c.value(0).trimmed().toInt(&num);
        if (ok.value(0) && num) l.brightness = b;
        l.hw = ok.value(1) ? c.value(1).trimmed() : u"none"_s;
        l.keyTurnedOff = l.hw == u"0"_s && m_hwSeen != u"0"_s;
        m_hwSeen = l.hw;
        done(l);
    });
}

void KeyboardController::afterWake(const char *how)
{
    const int before = m_awakeBrightness;
    recoverAgain();
    // (whether a colour per zone lasts through sleep isn't known, and a light without brightness gets nothing below)
    if (!zoneColors().isEmpty() && !effectActive() && !m_paused && m_writable) queueColor();
    if (!m_control || !available() || !hasBrightness() || !m_writable || m_wakeReading) return;
    if (before == 0) {
        std::fprintf(stderr, "[solwind] woke up (%s): the keyboard light was off before, nothing to fix\n", how);
        return;
    }
    m_wakeReading = true;
    lookAfterWake([this, before, how](const WakeLook &l) {
        m_wakeReading = false;
        std::fprintf(stderr, "[solwind] woke up (%s): keyboard brightness before %d, now %s, brightness_hw_changed %s\n",
                     how, before, l.brightness ? qPrintable(QString::number(*l.brightness)) : "unreadable", qPrintable(l.hw));
        if (!l.brightness || m_pendingBrightness) return;
        if (*l.brightness == 0 && !l.keyTurnedOff) {
            std::fprintf(stderr, "[solwind] setting the keyboard brightness back to %d\n", before);
            m_lastFrame.clear();                          // an effect's next frame is written even if it's the same
            setBrightness(before);
            m_wakeFixed = before;
            m_wakeVerified = false;
            m_wakeVerify.start();
        } else {
            m_brightness = *l.brightness;                 // (turned off with Fn, or nothing to fix)
            m_brightAt = now();
            emit changed();
        }
    });
}

// The second look, 3 s after the fix (the key may have been pressed in between)
void KeyboardController::verifyWake()
{
    if (m_wakeVerified || !m_control || !available() || !hasBrightness() || !m_writable || m_quitting) return;
    m_wakeVerified = true;
    lookAfterWake([this, wanted = m_wakeFixed](const WakeLook &l) {
        if (!l.brightness || m_pendingBrightness || wanted == 0 || l.keyTurnedOff || *l.brightness != 0) return;
        std::fprintf(stderr, "[solwind] keyboard light still at brightness 0 after waking up; setting %d again\n", wanted);
        m_lastFrame.clear();
        setBrightness(wanted);
    });
}

// ---------- write permission ----------
// Only when the user asks, through the system password dialog. What root runs is KeyboardRule's.

void KeyboardController::grantPermission()
{
    if (!m_control || m_perm.busy()) return;
    if (!kbdrule::filesSafe(m_paths)) {
        m_error = m_i18n.t(u"Permission can only be given from an installed Solwind. From a source folder: sudo make udev"_s);
        emit changed();
        return;
    }
    // While the files change hands a running effect must not write, or it hits "Permission denied" in between.
    // Pause it; permDone() resumes it once the new state has been read.
    if (effectActive()) m_paused = true;
    m_permBusy = true;
    m_error.clear();
    updateTimers();
    emit changed();
    m_perm.go(kbdrule::command(m_paths, true),
              [this](int code, const QByteArray &out, const QByteArray &err) { permDone(code, out, err); });
}

void KeyboardController::revokePermission()
{
    if (!m_control || m_perm.busy()) return;
    // Without permission the effect can't write: the keyboard goes to the chosen static colour and the effect pauses.
    // The saved choice is kept, so the effect resumes once permission is granted again.
    if (effectActive()) { m_paused = true; write(batch(chosenValues(), std::nullopt), nullptr); }
    m_permBusy = true;
    m_error.clear();
    updateTimers();
    emit changed();
    m_perm.go(kbdrule::command(m_paths, false),
              [this](int code, const QByteArray &out, const QByteArray &err) { permDone(code, out, err); });
}

void KeyboardController::permDone(int code, const QByteArray &out, const QByteArray &err)
{
    m_permBusy = false;
    // (pkexec: 126 is the password dialog dismissed; 127 everything it couldn't do - not authorized, no dialog on this
    // desktop, pkexec itself missing - and it says which)
    if (code != 0) {
        const QString text = js::trim(QString::fromUtf8(err.isEmpty() ? out : err));
        m_error = code == 126 ? m_i18n.t(u"Cancelled."_s) : m_i18n.t(u"Failed: %1"_s).arg(text.section(u'\n', 0, 0));
    } else {
        restoreSavedEffect();                             // a write that failed earlier may have stopped the effect
        m_lostEffect = false;
        m_lightMissing = false;
        m_recoverTries = 0;
    }
    emit changed();
    // Unpause only after the new permission state has been read: if permission is gone, writable=false stops the
    // effect; if it was cancelled, the effect continues
    refresh([this] { m_paused = false; updateTimers(); emit changed(); });
}
