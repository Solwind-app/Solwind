#include "WriteBlocked.h"

#include "FanController.h"
#include "I18n.h"
#include "JsonPlugin.h"
#include "KeyboardController.h"
#include "plugins/FanPlugin.h"

using namespace Qt::StringLiterals;

QVariantMap WriteBlock::map() const
{
    return { { u"code"_s, code }, { u"reason"_s, reason }, { u"command"_s, command }, { u"action"_s, action } };
}

QString untestedReason(const FanPlugin &plugin, const I18n &i18n, const QString &pluginId)
{
    const auto *json = qobject_cast<const JsonFan *>(&plugin);
    return json && json->viaHelper()
        ? i18n.t(u"The fan plugin %1 hasn't been tested on hardware yet, so Solwind only reads the fans. To try it on this laptop: solwind helper test %1"_s).arg(pluginId)
        : i18n.t(u"The fan plugin %1 hasn't been tested on hardware yet, so Solwind only reads the fans. To try it on this laptop: solwind plugin test %1"_s).arg(pluginId);
}

WriteBlock writeBlocked(const FanPlugin &plugin, const FanController &control, const I18n &i18n, const QString &pluginId)
{
    if (pluginId.isEmpty()) return { u"no-plugin"_s, plugin.blockedReason(), u"solwind plugin probe"_s, {} };
    if (control.quitting()) return { u"quitting"_s, i18n.t(u"Solwind is quitting"_s), {}, {} };
    const auto *json = qobject_cast<const JsonFan *>(&plugin);
    if (!control.trusted()) {
        if (plugin.trust() == FanPlugin::Trust::Untested) {
            const QString how = json && json->viaHelper() ? u"solwind helper test "_s : u"solwind plugin test "_s;
            return { u"untested"_s, untestedReason(plugin, i18n, pluginId), how + pluginId, {} };
        }
        return { u"read-only-plugin"_s, i18n.t(u"The fan plugin %1 only reads the fans"_s).arg(pluginId), {}, {} };
    }
    if (!control.idProblem().isEmpty())
        return { u"fan-ids"_s, i18n.t(u"The fan plugin %1 gives its fans ids Solwind can't use (%2), so it only reads the fans"_s).arg(pluginId, control.idProblem()), {}, {} };
    const bool service = plugin.service() != nullptr;
    if (!plugin.running())
        return service ? WriteBlock{ u"service-stopped"_s, plugin.blockedReason(false), {}, u"StartService"_s }
                       : WriteBlock{ u"driver-missing"_s, plugin.blockedReason(false), {}, {} };
    if (!plugin.readOnly()) return {};
    const QString why = plugin.blockedReason(false);
    if (json) {
        if (json->nbfcBlocks()) return { u"nbfc-runs"_s, why, u"sudo nbfc stop"_s, {} };
        if (!json->viaHelper()) return { u"no-permission"_s, why, u"solwind helper install "_s + pluginId, {} };
        // (what the fan helper answered: JsonFan::helperReason says it in words)
        const QString c = json->helperCode();
        if (c == u"no-helper"_s) return { u"no-helper"_s, why, u"sudo systemctl enable --now solwind-helper.socket"_s, {} };
        if (c == u"not-allowed"_s) return { u"helper-not-allowed"_s, why, u"solwind helper allow"_s, {} };
        if (c == u"no-session"_s) return { u"helper-no-session"_s, why, {}, {} };
        if (c == u"busy"_s) return { u"helper-busy"_s, why, {}, {} };
        if (c == u"stale-plugin"_s) return { u"stale-plugin"_s, why, u"solwind restart"_s, {} };
        if (c == u"protocol"_s) return { u"helper-protocol"_s, why, u"sudo systemctl restart solwind-helper"_s, {} };
        if (c.isEmpty() || c == u"disconnected"_s || c == u"no-lease"_s) return { u"helper-connecting"_s, why, {}, {} };
        return { u"helper-refused"_s, why, {}, {} };
    }
    if (service) return { u"service-read-only"_s, why, {}, u"SetReadOnly"_s };
    return { u"read-only"_s, why, {}, {} };
}

WriteBlock writeBlocked(const KeyboardController &k, const I18n &i18n)
{
    if (k.quitting()) return { u"quitting"_s, i18n.t(u"Solwind is quitting"_s), {}, {} };
    if (!k.ready()) return { u"starting"_s, i18n.t(u"The keyboard light wasn't looked for yet, try again"_s), {}, {} };
    if (k.notes().contains(u"no-plugin"_s)) return { u"no-plugin"_s, k.noteText(u"no-plugin"_s), u"solwind plugins"_s, {} };
    if (!k.available())
        return { u"no-light"_s, k.notes().isEmpty() ? i18n.t(u"No keyboard light found"_s) : k.noteText(k.notes().first()), {}, {} };
    if (k.permBusy()) return { u"busy"_s, i18n.t(u"The write permission is being changed"_s), {}, {} };
    if (!k.writable()) return { u"no-permission"_s, k.noPermissionText(), u"solwind kbd allow"_s, u"GrantPermission"_s };
    return {};
}
