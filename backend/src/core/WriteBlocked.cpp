#include "WriteBlocked.h"

#include "FanController.h"
#include "I18n.h"
#include "JsonFan.h"
#include "KeyboardController.h"
#include "KeyboardText.h"
#include "NoFanPlugin.h"
#include "plugins/FanPlugin.h"

using namespace Qt::StringLiterals;

QVariantMap WriteBlock::map() const
{
    return { { u"code"_s, code }, { u"reason"_s, reason }, { u"command"_s, command }, { u"action"_s, action } };
}

namespace {
// An untested plugin, with what lets the user try it. The fan helper's: its test mark. One in the user's folder writes the
// driver's files itself, and those are root's unless the user opened them: then a test alone changes nothing
WriteBlock untested(const FanPlugin &plugin, const JsonFan *json, const I18n &i18n, const QString &id)
{
    if (json && json->viaHelper())
        return { u"untested"_s, i18n.t(u"The fan plugin %1 hasn't been tested on hardware yet, so Solwind only reads the fans. To try it on this laptop: solwind helper test %1"_s).arg(id),
                 u"solwind helper test "_s + id, {} };
    if (json && !json->filesWritable())
        return { u"untested"_s, i18n.t(u"The fan plugin %1 hasn't been tested on hardware yet, and from your plugin folder it can't write the fans. Solwind's fan helper can: solwind helper install %1, then solwind helper test %1"_s).arg(id),
                 u"solwind helper install "_s + id, {} };
    if (const QString why = plugin.blockedReason(false); !json && plugin.running() && !why.isEmpty())
        return { u"untested"_s, i18n.t(u"The fan plugin %1 hasn't been tested on hardware yet, so Solwind only reads the fans. A test wouldn't change that now: %2"_s).arg(id, why), {}, {} };
    return { u"untested"_s, i18n.t(u"The fan plugin %1 hasn't been tested on hardware yet, so Solwind only reads the fans. To try it on this laptop: solwind plugin test %1"_s).arg(id),
             u"solwind plugin test "_s + id, {} };
}
}

// Its files can't be written (or, as only the fan helper may, read)
static WriteBlock noAccess(const JsonFan &json, const QString &why, const QString &pluginId)
{
    if (!json.viaHelper()) return { u"no-permission"_s, why, u"solwind helper install "_s + pluginId, {} };
    // (what the fan helper answered: JsonFan::helperReason says it in words)
    const QString c = json.helperCode();
    if (c == u"no-helper"_s) return { u"no-helper"_s, why, u"sudo systemctl enable --now solwind-helper.socket"_s, {} };
    if (c == u"not-allowed"_s) return { u"helper-not-allowed"_s, why, u"solwind helper allow"_s, {} };
    if (c == u"no-session"_s) return { u"helper-no-session"_s, why, {}, {} };
    if (c == u"busy"_s) return { u"helper-busy"_s, why, {}, {} };
    if (c == u"stale-plugin"_s) return { u"stale-plugin"_s, why, u"solwind restart"_s, {} };
    if (c == u"no-driver"_s) return { u"helper-refused"_s, why, u"sudo systemctl restart solwind-helper"_s, {} };
    if (c == u"protocol"_s) return { u"helper-protocol"_s, why, u"sudo systemctl restart solwind-helper"_s, {} };
    if (c.isEmpty() || c == u"disconnected"_s || c == u"no-lease"_s) return { u"helper-connecting"_s, why, {}, {} };
    return { u"helper-refused"_s, why, {}, {} };
}

WriteBlock writeBlocked(const FanPlugin &plugin, const FanController &control, const I18n &i18n, const QString &pluginId)
{
    if (pluginId.isEmpty()) {
        const auto *none = dynamic_cast<const NoFanPlugin *>(&plugin);
        return { u"no-plugin"_s, plugin.blockedReason(), none && none->someInstalled() ? u"solwind restart"_s : u"solwind plugins"_s, {} };
    }
    if (control.quitting()) return { u"quitting"_s, i18n.t(u"Solwind is quitting"_s), {}, {} };
    const auto *json = qobject_cast<const JsonFan *>(&plugin);
    if (json && json->fourthFanUnknown())
        return { u"unsafe-board"_s, i18n.t(json->boardUnnamed() ? u"The board's name can't be read, so whether this laptop has a fourth fan isn't known: %1 only reads the fans (HELPER.md)"_s
                                                               : u"This laptop may have a fourth fan that its driver doesn't tell of, so %1 only reads the fans (HELPER.md)"_s).arg(pluginId), {}, {} };
    if (json && json->unsafeHere())
        return { u"unsafe-board"_s, i18n.t(u"On this board the driver's automatic mode can stop the fans, so %1 only reads them (HARDWARE.md in Solwind-plugins)"_s).arg(pluginId), {}, {} };
    if (json && json->unread()) return noAccess(*json, plugin.blockedReason(false), pluginId);
    if (!control.trusted()) {
        if (plugin.trust() == FanPlugin::Trust::Untested) return untested(plugin, json, i18n, pluginId);
        return { u"read-only-plugin"_s, i18n.t(u"The fan plugin %1 only reads the fans"_s).arg(pluginId), {}, {} };
    }
    if (!control.idProblem().isEmpty())
        return { u"fan-ids"_s, i18n.t(u"The fan plugin %1 gives its fans ids Solwind can't use (%2), so it only reads the fans"_s).arg(pluginId, control.idProblem()), {}, {} };
    const bool service = plugin.service() != nullptr;
    if (!plugin.running())
        return service ? WriteBlock{ u"service-stopped"_s, plugin.blockedReason(false), {}, u"StartService"_s }
                       : WriteBlock{ u"driver-missing"_s, plugin.blockedReason(false), {}, {} };
    const QString why = plugin.blockedReason(false);
    // (one that could write its files, but doesn't: MSI's without the factory's curves)
    if (!plugin.readOnly()) return why.isEmpty() ? WriteBlock{} : WriteBlock{ u"read-only"_s, why, {}, {} };
    if (json) {
        if (json->nbfcBlocks()) return { u"nbfc-runs"_s, why, u"sudo nbfc stop"_s, {} };
        return noAccess(*json, why, pluginId);
    }
    if (service) return { u"service-read-only"_s, why, {}, u"SetReadOnly"_s };
    return { u"read-only"_s, why, {}, {} };
}

WriteBlock writeBlocked(const KeyboardController &k, const I18n &i18n)
{
    if (k.quitting()) return { u"quitting"_s, i18n.t(u"Solwind is quitting"_s), {}, {} };
    if (!k.ready()) return { u"starting"_s, i18n.t(u"The keyboard light wasn't looked for yet, try again"_s), {}, {} };
    if (k.notes().contains(u"no-plugin"_s)) return { u"no-plugin"_s, kbdtext::note(k, u"no-plugin"_s, i18n), u"solwind plugins"_s, {} };
    if (!k.available())
        return { u"no-light"_s, k.notes().isEmpty() ? i18n.t(u"No keyboard light found"_s) : kbdtext::note(k, k.notes().first(), i18n), {}, {} };
    if (k.permBusy()) return { u"busy"_s, i18n.t(u"The write permission is being changed"_s), {}, {} };
    if (!k.writable()) return { u"no-permission"_s, kbdtext::noPermission(i18n), u"solwind kbd allow"_s, u"GrantPermission"_s };
    return {};
}
