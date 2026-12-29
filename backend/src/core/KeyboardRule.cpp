#include "KeyboardRule.h"

#include "Paths.h"

#include <QFileInfo>

using namespace Qt::StringLiterals;

namespace {
// Only files our rule (owner changed) or an older one (0666) touched go back to root; a permission another rule gave
// (a group, root-owned) stays. "m": also mode 0644 (kbd_rgb_mode keeps its write-only mode).
const QString resetPerms =
    u"rp() { [ -e \"$1\" ] || return 0; case \"$(stat -c \"%u %a\" \"$1\")\" in \"0 666\") ;; \"0 \"*) return 0 ;; esac; "_s
    u"chown root:root \"$1\"; [ -z \"${2:-}\" ] || chmod 0644 \"$1\"; }; "_s
    u"for d in /sys/class/leds/*:kbd_backlight /sys/class/leds/*:kbd_backlight_* /sys/class/leds/*:kbd_backlight-* /sys/class/leds/*:kbd_zoned_backlight-*; do "_s
    u"[ -d \"$d\" ] || continue; rp \"$d/brightness\" m; rp \"$d/multi_intensity\" m; rp \"$d/kbd_rgb_mode\"; done; "_s
    u"for f in /sys/devices/platform/hp-wmi/rgb_zones/zone*; do rp \"$f\" m; done; "_s;
} // namespace

// The grant runs the checker and reads the rule as root: from root's files only, not from a source folder any program
// of the user can change. (Tests: their fake pkexec runs as the user, on a fake udev root.)
bool kbdrule::filesSafe(const Paths &paths)
{
    if (!paths.udevRoot.isEmpty()) return true;
    const QFile::Permissions others = QFile::WriteGroup | QFile::WriteOther;
    for (const QString &f : { paths.appDir + u"/dist/90-solwind.rules"_s, paths.appDir + u"/scripts/kbd-rule-check.sh"_s }) {
        for (const QFileInfo &i : { QFileInfo(f), QFileInfo(QFileInfo(f).path()), QFileInfo(paths.appDir) })
            if (!i.exists() || i.isSymLink() || i.ownerId() != 0 || (i.permissions() & others)) return false;
    }
    return true;
}

QStringList kbdrule::command(const Paths &paths, bool grant)
{
    if (grant)
        return { u"pkexec"_s, u"sh"_s, u"-c"_s,
               u"uid=$PKEXEC_UID; case \"$uid\" in \"\"|*[!0-9]*) echo \"unknown user\" >&2; exit 1 ;; esac; "_s
               u"new=/etc/udev/rules.d/90-solwind.rules.new; "_s
               u"sed \"s/@UID@/$uid/g\" \"$1\" > \"$new\" && sh \"$2\" \"$new\" \"$uid\" || { rm -f \"$new\"; exit 1; }; "_s
               + resetPerms +
               u"chmod 644 \"$new\" && mv \"$new\" /etc/udev/rules.d/90-solwind.rules && "_s
               u"udevadm control --reload-rules && udevadm trigger --action=change --subsystem-match=leds && "_s
               u"udevadm trigger --action=change --subsystem-match=platform --sysname-match=hp-wmi && udevadm settle"_s,
               u"sh"_s, paths.appDir + u"/dist/90-solwind.rules"_s, paths.appDir + u"/scripts/kbd-rule-check.sh"_s };
    return { u"pkexec"_s, u"sh"_s, u"-c"_s,
               u"rm -f /etc/udev/rules.d/90-solwind.rules && "_s
                   u"udevadm control --reload-rules; "_s + resetPerms + u"true"_s };
}
