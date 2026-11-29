#pragma once

#include <QString>
#include <QStringList>

#include <optional>

// A fan's stable id (docs/DBUS3.md "API 3"): the core sets its form and checks it, a provider only fills in the parts.
//   json:<plugin id>:<device>:<speed file>   <device>: the hwmon folder's `device` link resolved (platform/hp-wmi,
//                                            pci/0000:01:00.0), never hwmon<n>, which changes
//   nbfc:<config name>:<fan index>           the config is in the id: another config's settings never apply
// A fan a provider gives no id is known by its position, "#<n>" (positional): solwindd's plugins, until they give ids.
namespace FanId {
QString json(const QString &pluginId, const QString &device, const QString &speedFile);
QString nbfc(const QString &config, int fan);
QString positional(int fan);
std::optional<int> position(const QString &key);       // n of "#<n>", nullopt for an id

// An id is printable ASCII (space to ~), 1 to 200 characters, no space at either end, not starting with "#". "" if it
// is good, else why not (English, for logs)
QString check(const QString &id);
// The ids of one provider: every one good and none twice. "" or why not
QString checkAll(const QStringList &ids);

// The id as one D-Bus object path element, as systemd's sd_bus_path_encode escapes it: letters and digits stay (a
// digit at the start doesn't), every other byte of its UTF-8 becomes "_" and two lower-case hex digits; "" is "_"
QString pathElement(const QString &id);
std::optional<QString> fromPathElement(const QString &element);   // nullopt if it isn't one pathElement makes
}
