#!/bin/sh
# Diagnostic report for bug reports: collects what helps into one text file in your home folder.
# Works even when Solwind doesn't start: solwindd (the background service that drives the fans and the keyboard light)
# is only asked over D-Bus if it runs; otherwise the same facts are read from /sys here.
# Every fact is written once, in one place: the summary has the laptop and the system, the plugin table has every
# plugin file, solwindd's own texts are not repeated by a /sys scan of the same thing.
# Read only: nothing on the system is changed, nothing is sent anywhere. You read the file and decide what to share.
# Privacy: no serial numbers, MAC/IP addresses or passwords are collected; your home folder, user name and computer
# name are replaced with ~, <user> and <host> at the end.
# Usage: report.sh [app folder]   (solwind report / the app's "Create report" button call it)
set +e
self=$(readlink -f "$0")
app=${1:-${self%/scripts/report.sh}}
out=$HOME/solwind-report-$(date +%Y%m%d-%H%M%S).txt
cfg=${XDG_CONFIG_HOME:-$HOME/.config}/solwind/settings.json
pdir=${XDG_DATA_HOME:-$HOME/.local/share}/solwind/plugins
rtdir=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
# The fan helper (solwind-helper, root): its plugins and its config
hetc=/etc/solwind

# Message language, same rules as bin/solwind (SOLWIND_LANG > app setting > system locale)
lang=${SOLWIND_LANG:-}
if [ -z "$lang" ]; then
    grep -q '"lang": *"tr"' "$cfg" 2>/dev/null && lang=tr
    grep -q '"lang": *"en"' "$cfg" 2>/dev/null && lang=en
fi
[ -n "$lang" ] || case "${LC_ALL:-${LC_MESSAGES:-${LANG:-}}}" in tr*) lang=tr ;; *) lang=en ;; esac
t() { if [ "$lang" = tr ]; then printf '%s\n' "$2"; else printf '%s\n' "$1"; fi; }

have() { command -v "$1" >/dev/null 2>&1; }
# run <title> <command...>: the command's output (stdout + stderr) under a title, at most 20 s
run() {
    title=$1; shift
    printf '\n--- %s\n' "$title"
    if have timeout; then timeout 20 "$@" 2>&1; else "$@" 2>&1; fi
    rc=$?
    [ $rc -ne 0 ] && printf '(exit code %s)\n' "$rc"
    return 0
}
section() { printf '\n\n===== %s =====\n' "$1"; }
rd() { cat "$1" 2>/dev/null; }

# solwindd over D-Bus, read only. dcall <object> <interface> <method>, dget <object> <interface> <property>: the
# answer as JSON (busctl --json=short), "" if it failed. dtext/dprop print a string answer as text under a title.
up=""; have busctl && busctl --user status solwind.Daemon >/dev/null 2>&1 && up=1
py=""; have python3 && py=1
dcall() { busctl --user call --json=short solwind.Daemon "$@" 2>/dev/null; }
dget() { busctl --user get-property --json=short solwind.Daemon "$@" 2>/dev/null; }
# (strings as text, other values as JSON, one item a line)
plain() {
    if [ -z "$py" ]; then cat; return; fi
    python3 -I -c '
import json, sys
raw = sys.stdin.read()
try: v = json.loads(raw)
except ValueError: print(raw.rstrip()); sys.exit()
def p(x):
    if isinstance(x, dict) and "type" in x and "data" in x: return p(x["data"])
    if isinstance(x, dict): return {k: p(y) for k, y in x.items()}
    if isinstance(x, list): return [p(y) for y in x]
    return x
d = p(v.get("data"))
if isinstance(d, list) and sys.argv[1] == "call": d = d[0] if len(d) == 1 else d
if isinstance(d, str): print(d)
elif isinstance(d, list): print("\n".join(json.dumps(y, ensure_ascii=False) for y in d) or "[]")
else: print(json.dumps(d, ensure_ascii=False))' "$1"
}
dtext() { printf '\n--- %s\n' "$1"; shift; dcall "$@" | plain call; }
dprop() { printf '\n--- %s\n' "$1"; shift; dget "$@" | plain prop; }

# (also half written, a full disk: the names in it may not be replaced then, so nothing of it stays)
failed() { rm -f "$out"; t "The report couldn't be written: $out" "Rapor yazılamadı: $out" >&2; exit 1; }
(: > "$out") 2>/dev/null || failed
{
printf 'Solwind diagnostic report, created %s\n' "$(date -u '+%Y-%m-%d %H:%M:%S UTC')"

section "Summary"
printf 'Solwind: %s (%s)\n' "$(rd "$app/VERSION" || echo '?')" "$app"
if [ -n "$up" ]; then
    printf 'solwindd: running, %s\n' "$(dcall /solwind solwind.Daemon Status | python3 -I -c '
import json, sys
try: d = json.load(sys.stdin)["data"][0]
except Exception: sys.exit()
v = {k: x["data"] for k, x in d.items()}
print(", ".join("%s %s" % (k, v[k]) for k in ("version", "apiVersion", "pid", "settingsLoaded", "sysRoot") if v.get(k, "") != "")
      + ("" if "apiVersion" in v else ", apiVersion 1"))' 2>/dev/null)"
else
    echo 'solwindd: not running'
fi
[ -r /etc/os-release ] && . /etc/os-release && printf 'OS: %s\n' "${PRETTY_NAME:-?}"
printf 'Kernel: %s\n' "$(uname -r)"
printf 'Desktop: %s / %s\n' "${XDG_CURRENT_DESKTOP:-?}" "${XDG_SESSION_TYPE:-?}"
dmi=/sys/class/dmi/id
printf 'Laptop: %s | %s | %s | sku %s\n' "$(rd $dmi/sys_vendor)" "$(rd $dmi/product_name)" "$(rd $dmi/product_family)" "$(rd $dmi/product_sku)"
printf 'Board: %s %s, BIOS %s (%s)\n' "$(rd $dmi/board_vendor)" "$(rd $dmi/board_name)" "$(rd $dmi/bios_version)" "$(rd $dmi/bios_date)"
printf 'CPU: %s, %s threads\n' "$(sed -n 's/^model name[[:space:]]*: //p' /proc/cpuinfo | head -1)" "$(nproc 2>/dev/null)"
have lspci && lspci 2>/dev/null | sed -n 's/^[^ ]* \(VGA compatible controller\|3D controller\|Display controller\): /GPU: /p'
for d in /sys/bus/pci/devices/*; do
    [ "$(rd "$d/vendor")" = 0x10de ] || continue
    case "$(rd "$d/class")" in 0x03*) printf 'NVIDIA %s runtime power: %s\n' "${d##*/}" "$(rd "$d/power/runtime_status")" ;; esac
done

section "Plugins"
# One line a plugin file, yours and the fan helper's: whether solwindd loaded it and uses it, and what `solwind plugin`
# recorded when it installed it (commit, source, SDK; the helper's have no record: the file's sha256, as the catalog
# has it); then the files it didn't load, and why
if [ -n "$py" ]; then
    { dget /solwind solwind.Daemon Plugins; echo; dget /solwind solwind.Daemon PluginFailures; echo; } | python3 -I -c '
import hashlib, json, os, stat, sys, pwd
pdir, up, hdir = sys.argv[1], sys.argv[2] == "1", sys.argv[3]
def p(x):
    if isinstance(x, dict) and "type" in x and "data" in x: return p(x["data"])
    if isinstance(x, dict): return {k: p(y) for k, y in x.items()}
    if isinstance(x, list): return [p(y) for y in x]
    return x
lines = [l for l in sys.stdin.read().split("\n") if l.strip()]
loaded, failed = [], []
try: loaded, failed = p(json.loads(lines[0])["data"]), p(json.loads(lines[1])["data"])
except Exception: pass
byfile = {x.get("file"): x for x in loaded}
why = {x.get("file"): x.get("why") for x in failed}
rows, shown = [], set()
for top, root, files in [(t, r, f) for t in (pdir, hdir) for r, _, f in os.walk(t)]:
    for f in sorted(files):
        if not (f.endswith(".so") or f.endswith(".plugin.json") or f.endswith(".disabled")): continue
        path = os.path.join(root, f)
        base = path[:-len(".plugin.json")] if f.endswith(".plugin.json") else path.rsplit(".", 1)[0]
        rel = os.path.relpath(base, top)
        st = os.lstat(path)
        rec = {}
        try: rec = json.load(open(base + ".json"))
        except Exception: pass
        if f.endswith(".disabled"):
            if os.path.exists(base + ".so") or os.path.exists(base + ".plugin.json"): continue
            state = "turned off"
        elif path in byfile:
            x = byfile[path]
            state = "loaded %s %s%s" % (x.get("kind", "?"), x.get("version", "?"), ", used" if x.get("used") else "")
        elif path in why: state = "NOT loaded: " + str(why[path])
        else: state = "?" if up else "(solwindd not running)"
        if not f.endswith(".disabled") and os.path.exists(base + ".disabled"): state += ", turned off"
        try: owner = "(yours)" if st.st_uid == os.getuid() else pwd.getpwuid(st.st_uid).pw_name
        except KeyError: owner = "uid %d" % st.st_uid
        if top == hdir:
            try: whence = "sha256 " + hashlib.sha256(open(path, "rb").read()).hexdigest()[:12]
            except OSError as e: whence = e.strerror
            rel += " (fan helper)"
        else:
            whence = "%s %s | installed %s, sdk %s" % (rec.get("source", "?"), (rec.get("commit") or "")[:12],
                                                       rec.get("installed", "?"), rec.get("sdk", "?"))
        rows.append("%s: %s | %s | mode %o %s" % (rel, state, whence, stat.S_IMODE(st.st_mode), owner))
        shown.add(path)
print("\n".join(rows) if rows else "none in %s or %s" % (pdir, hdir))
for x in failed:
    if x.get("file") not in shown: print("NOT loaded: %s: %s" % (x.get("file"), x.get("why")))
' "$pdir" "${up:-0}" "$hetc/plugins"
else
    for d in "$pdir" "$hetc/plugins"; do
        [ -d "$d" ] && run "$d" find "$d" \( -name '*.so' -o -name '*.json' -o -name '*.disabled' \) -printf '%P %m %u\n'
    done
fi

section "Fans"
if [ -n "$up" ]; then
    printf '%s\n' "$(dcall /solwind/Fans solwind.Fans StatusText | plain call)"
    printf 'Plugin: %s, sets speeds: %s, drives fans now: %s, safety limit: %s °C\n' \
        "$(dget /solwind/Fans solwind.Fans Plugin | plain prop)" "$(dget /solwind/Fans solwind.Fans CanSetSpeeds | plain prop)" \
        "$(dget /solwind/Fans solwind.Fans Controlling | plain prop)" "$(dget /solwind/Fans solwind.Fans Safety | plain prop)"
    dtext "Profiles" /solwind/Fans solwind.Fans ProfileList
    # (the kernel's readings, which the safety limit also watches: usage, and why one isn't read)
    dget /solwind/Sensors solwind.Sensors Readings | plain prop | python3 -I -c '
import json, sys
for l in sys.stdin:
    try: r = json.loads(l)
    except ValueError: continue
    u = r.get("usage")
    print("%s: %s%s" % (r.get("label"), "%s °C" % r["value"] if r.get("value") is not None else "no temperature",
                        ", usage %.0f%%" % u if isinstance(u, (int, float)) else "") + (" (%s)" % r["note"] if r.get("note") else ""))' 2>/dev/null
fi
hb=$rtdir/solwind/fan-hand-back
if [ -f "$hb" ]; then printf '\nHand-back after a crash: %s\n' "$(tr '\n' ' ' < "$hb")"
else echo; echo 'Hand-back after a crash: none recorded by solwindd (a plugin of the fan helper needs none: the helper does it)'; fi
# Who may write fan speeds, and which untested plugins may right now (their marks)
echo; echo "--- fan helper ($hetc)"
if [ -d "$hetc" ]; then
    printf 'helper.conf [%s]: %s\n' "$(stat -c '%a %U' "$hetc/helper.conf" 2>&1)" "$(rd "$hetc/helper.conf" | tr -s ' \n' ' ')"
    printf 'your uid: %s\n' "$(id -u)"
    # (a mark counts for 2 hours)
    find /run/solwind/testing -type f -mmin -120 -printf 'being tested: %P, since %TY-%Tm-%Td %TH:%TM\n' 2>/dev/null
else
    echo 'not installed'
fi
# Every hwmon driver: its temperatures and fan speeds, and the files a fan plugin writes (pwm<N>, fan<N>_target,
# fan<N>_boost, the points of a curve) with who may write them
echo; echo '--- hwmon (/sys/class/hwmon)'
for h in /sys/class/hwmon/hwmon*; do
    [ -r "$h/name" ] || continue
    n=$(rd "$h/name"); line=""
    # (a sleeping graphics card would be woken by the reads)
    case "$n:$(rd "$h/device/power/runtime_status")" in
        i915:suspended|xe:suspended|amdgpu:suspended|nouveau:suspended) printf '%s (%s): asleep\n' "${h##*/}" "$n"; continue ;;
    esac
    case "$n" in
        coretemp|k10temp|zenpower|acpitz|i915|xe|amdgpu|nouveau|hp|msi_wmi_platform|msi_ec|asus|asus_wmi_sensors|dell_smm|thinkpad)
            for f in "$h"/temp*_input; do
                [ -r "$f" ] || continue
                l=$(rd "${f%_input}_label")
                # (the CPU's package temperature only, not every core)
                case "$n:$l" in coretemp:Core*) continue ;; esac
                line="$line ${l:-${f##*/}}=$(rd "$f")"
            done ;;
    esac
    for f in "$h"/fan*_input; do [ -r "$f" ] && line="$line ${f##*/}=$(rd "$f")"; done
    for f in "$h"/pwm[0-9] "$h"/pwm[0-9]_enable "$h"/fan[0-9]_target "$h"/fan[0-9]_boost; do
        [ -e "$f" ] && line="$line ${f##*/}=$(rd "$f")[$(stat -c '%a %U' "$f" 2>/dev/null)]"
    done
    for f in "$h"/fan[0-9]_min "$h"/fan[0-9]_max "$h"/fan[0-9]_div; do [ -r "$f" ] && line="$line ${f##*/}=$(rd "$f")"; done
    for f in "$h"/pwm[0-9]_auto_point1_pwm; do
        [ -e "$f" ] || continue
        c=${f%1_pwm}; v=""
        for k in 1 2 3 4 5 6 7 8 9 10; do [ -e "$c${k}_pwm" ] && v="$v $(rd "$c${k}_temp"):$(rd "$c${k}_pwm")"; done
        line="$line ${c##*/}N(temp:pwm)=${v# }[$(stat -c '%a %U' "$f" 2>/dev/null)]"
    done
    [ -n "$line" ] && printf '%s (%s):%s\n' "${h##*/}" "$n" "$line"
done
if have nbfc && { [ -z "$up" ] || [ "$(dget /solwind/Fans solwind.Fans Plugin | plain prop)" = NBFC/nbfc ]; }; then
    # (its fans are in solwindd's text above when it runs: then only NBFC's own state)
    if [ -n "$up" ]; then run "NBFC $(nbfc --version 2>&1 | head -1)" nbfc status -s
    else run "NBFC $(nbfc --version 2>&1 | head -1)" nbfc status -a; fi
    have systemctl && printf 'nbfc_service: %s, %s\n' "$(systemctl is-active nbfc_service 2>&1)" "$(systemctl is-enabled nbfc_service 2>&1)"
    pgrep -af 'polkit.*agent|hyprpolkit|polkit-gnome|polkit-kde|lxpolkit' >/dev/null 2>&1 \
        && echo 'polkit agent: running (needed for the NBFC service buttons)' || echo 'polkit agent: none found (the NBFC service buttons need one)'
fi

section "Keyboard light"
if [ -n "$up" ]; then
    printf '%s\n' "$(dcall /solwind/Keyboard solwind.Keyboard StatusText | plain call)"
    # (its first lines, laptop, kernel, driver and light, are above already)
    dcall /solwind/Keyboard solwind.Keyboard InfoText | plain call | sed -n '5,$p'
    dtext "What solwindd found (raw)" /solwind/Keyboard solwind.Keyboard DetectionText
else
    for d in /sys/class/leds/*kbd*; do
        [ -e "$d" ] || continue
        printf '%s: driver %s\n' "${d##*/}" "$(basename "$(readlink -f "$d/device/driver" 2>/dev/null)" 2>/dev/null)"
        for f in brightness max_brightness multi_index multi_intensity multi_max_intensity kbd_rgb_mode; do
            [ -e "$d/$f" ] && printf '  %s = %s [%s]\n' "$f" "$(rd "$d/$f")" "$(stat -c '%a %U' "$d/$f" 2>/dev/null)"
        done
    done
    [ -d /sys/devices/platform/hp-wmi/rgb_zones ] && run "HP four-zone files (rgb_zones)" ls -ln /sys/devices/platform/hp-wmi/rgb_zones/
fi
# USB keyboard controllers whose colours the kernel doesn't expose (ASUS Aura 0b05, ITE / Lenovo Legion 048d)
for u in /sys/bus/usb/devices/*; do
    case "$(rd "$u/idVendor")" in 0b05|048d) ;; *) continue ;; esac
    printf 'USB %s:%s %s\n' "$(rd "$u/idVendor")" "$(rd "$u/idProduct")" "$(rd "$u/product")"
done

section "Drivers and permissions"
# The modules the plugins use: loaded or not, and whether it is the kernel's own (taint O = an extra module)
for m in hp_wmi msi_ec msi_wmi_platform asus_wmi asus_nb_wmi dell_smm_hwmon thinkpad_acpi acpi_call ec_sys; do
    [ -d "/sys/module/$m" ] || continue
    f=""; have modinfo && f=$(modinfo -F filename "$m" 2>/dev/null)
    printf '%s: loaded, taint "%s", %s%s\n' "$m" "$(rd /sys/module/$m/taint)" "${f:-?}" \
        "$([ -r /sys/module/$m/srcversion ] && printf ', srcversion %s' "$(rd /sys/module/$m/srcversion)")"
done
have dkms && run "DKMS" dkms status
for r in /etc/udev/rules.d/90-solwind.rules /etc/udev/rules.d/91-solwind-fans.rules /usr/lib/udev/rules.d/90-solwind.rules; do
    [ -f "$r" ] && run "$r" grep -v '^#' "$r"
done

section "Settings ($cfg)"
[ -r "$cfg" ] && cat "$cfg" || echo "(no settings file)"

section "Services"
if have systemctl; then
    for u in solwind.service solwind-tray.service solwind-dev.service; do
        s=$(systemctl --user show -p LoadState,ActiveState,SubState,Result,NRestarts,ExecMainStatus,ActiveEnterTimestamp,UnitFileState "$u" 2>/dev/null | tr '\n' ' ')
        case "$s" in *LoadState=not-found*|"") continue ;; esac
        printf '%s: %s\n' "$u" "$s"
    done
    # The fan helper is a system service: its state is there for everyone, its log only for who may read the system's
    for u in solwind-helper.socket solwind-helper.service; do
        s=$(systemctl show -p LoadState,ActiveState,SubState,Result,NRestarts,ExecMainStatus,ActiveEnterTimestamp,UnitFileState "$u" 2>/dev/null | tr '\n' ' ')
        case "$s" in *LoadState=not-found*|"") printf '%s: not installed\n' "$u" ;; *) printf '%s: %s\n' "$u" "$s" ;; esac
    done
    have journalctl && run "The fan helper's log since this boot (last 40 lines)" \
        journalctl -b -u solwind-helper.service -n 40 --no-pager -o short-monotonic
    have journalctl && run "solwindd's log since this boot (last 80 lines)" \
        journalctl --user -b -u solwind.service -u solwind-dev.service -u solwind-tray.service -n 80 --no-pager -o short-monotonic
fi

section "Window app"
have qs && printf 'Quickshell: %s\n' "$(qs --version 2>&1 | head -1)"
have pacman && printf 'Packages: %s\n' "$(pacman -Q quickshell quickshell-git caelestia-shell python-gobject 2>/dev/null | tr '\n' ' ')"
[ -d /usr/lib/qt6/qml/Caelestia ] && echo 'Caelestia QML plugin: found' || echo 'Caelestia QML plugin: NOT FOUND (/usr/lib/qt6/qml/Caelestia)'
have python3 && { python3 -I -c 'import gi; gi.require_version("Gio", "2.0")' 2>/dev/null && echo 'PyGObject: ok' || echo 'PyGObject: missing (no tray icon)'; }
# The newest log of the window app (an instance whose lock file names .../solwind/shell.qml); kept until reboot
rt=$rtdir/quickshell/by-id
found=""
if have qs && [ -d "$rt" ]; then
    for d in $(ls -dt "$rt"/* 2>/dev/null); do
        [ -f "$d/log.qslog" ] || continue
        tr -d '\000' < "$d/instance.lock" 2>/dev/null | grep -qiE 'solwind(-quickshell)?/shell\.qml' || continue
        found=1
        run "Window log ($(date -r "$d/log.qslog" '+%Y-%m-%d %H:%M'), last 80 lines)" qs log -t 80 "$d/log.qslog"
        break
    done
fi
[ -n "$found" ] || echo '(no window log found; they are cleared on reboot)'
echo; echo '(end of the report)'
} > "$out" 2>&1 || failed

# Terminal colour codes (qs log) out
sed -i 's/\x1b\[[0-9;]*m//g' "$out" || failed
# Privacy: home folder, user name and computer name out
host=$(cat /proc/sys/kernel/hostname 2>/dev/null)
user=$(id -un)
esc() { printf '%s' "$1" | sed 's/[][\.*^$/|&]/\\&/g'; }
sed -i "s|$(esc "$HOME")|~|g" "$out" || failed
[ ${#user} -lt 3 ] || sed -i "s|\b$(esc "$user")\b|<user>|g" "$out" || failed
[ ${#host} -lt 3 ] || sed -i "s|\b$(esc "$host")\b|<host>|g" "$out" || failed

t "Report saved: $out" "Rapor kaydedildi: $out"
t "Please read it before sharing; attach it to a GitHub issue: https://github.com/Solwind-app/Solwind/issues" \
  "Paylaşmadan önce göz at; GitHub'da bir issue'ya ekleyebilirsin: https://github.com/Solwind-app/Solwind/issues"
