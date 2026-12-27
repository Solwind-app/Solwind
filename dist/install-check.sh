#!/bin/sh
# Checks for the Makefile, so make install / make uninstall never change the files of a running Solwind, install
# next to another copy or over another program's files, and the messages after them. Only reads, except that after
# an uninstall it offers to delete the user's own Solwind folders (only if asked, in a terminal). Not run for packaging
# (DESTDIR).
# Usage: sh dist/install-check.sh install|uninstall|installed|removed <prefix>
# As root the user is the one who asked for it (sudo: SUDO_USER, doas: DOAS_USER, pkexec: PKEXEC_UID): only their
# home folder is looked at.
set -u
mode=$1
prefix=$2
nl='
'
std=""; case "$prefix" in /usr|/usr/local) std=1 ;; esac
app=$prefix/share/solwind
unit=$prefix/lib/systemd/user/solwind.service
sysunits=$prefix/lib/systemd/system
sysenabled=/etc/systemd/system
helperplugins=/etc/solwind/plugins

user=""
if [ "$(id -u)" = 0 ]; then
    if [ -n "${SUDO_USER:-}" ]; then user=$SUDO_USER
    elif [ -n "${DOAS_USER:-}" ]; then user=$DOAS_USER
    elif [ -n "${PKEXEC_UID:-}" ]; then user=$(getent passwd "$PKEXEC_UID" | cut -d: -f1); fi
    home=""; [ -z "$user" ] || home=$(getent passwd "$user" | cut -d: -f6)
    data=$home/.local/share config=$home/.config      # (their XDG variables aren't known here)
else
    home=$HOME
    data=${XDG_DATA_HOME:-$HOME/.local/share} config=${XDG_CONFIG_HOME:-$HOME/.config}
fi

# Message language: SOLWIND_LANG, else the language chosen (settings.json), else the system locale
lang=${SOLWIND_LANG:-}
settings=$config/solwind/settings.json
if [ -z "$lang" ]; then
    grep -q '"lang": *"tr"' "$settings" 2>/dev/null && lang=tr
    grep -q '"lang": *"en"' "$settings" 2>/dev/null && lang=en
fi
[ -n "$lang" ] || case "${LC_ALL:-${LC_MESSAGES:-${LANG:-}}}" in tr*) lang=tr ;; *) lang=en ;; esac
t() { if [ "$lang" = tr ]; then printf '%s\n' "$2"; else printf '%s\n' "$1"; fi; }
real_path() { readlink -f "$1" 2>/dev/null || printf '%s\n' "$1"; }
# how to run this again, with the prefix if it isn't the default one
again="sudo make $mode"; [ "$prefix" = /usr/local ] || again="$again PREFIX=$prefix"

# As root, the user's home must be known: an older copy in it would be missed (and keep being the one that runs)
need_home() {
    [ -n "$home" ] && [ -d "$home" ] && return 0
    t "Couldn't tell whose home folder to check for an older copy. Run it from your own user with sudo: $again" \
      "Eski bir kopya için hangi kullanıcı klasörüne bakılacağı anlaşılamadı. Kendi kullanıcınla sudo ile çalıştır: $again"
    exit 1
}
# Without root, the folders must be writable
need_rights() {
    [ "$(id -u)" = 0 ] && return 0
    _d=$prefix
    while [ ! -e "$_d" ]; do _d=$(dirname "$_d"); done
    [ -w "$_d" ] && return 0
    t "This changes files under $prefix: run it with sudo ($again)." "Bu, $prefix altındaki dosyaları değiştirir: sudo ile çalıştır ($again)."
    exit 1
}
# Is the installed app running (for any user)? Its solwindd (the background service: by the program's path), or the
# window of Solwind 1.1.0 and older, which ran from share/solwind (the folders qs was started with, -p): this install
# replaces that folder. Without pgrep it can't tell. (Solwind-quickshell runs from its own folder; it isn't checked)
running() {
    if ! command -v pgrep >/dev/null 2>&1; then echo "?"; return 0; fi
    _dwant=$(real_path "$prefix/lib/solwind/solwindd")
    for _p in $(pgrep -x solwindd 2>/dev/null); do
        # (a program replaced on disk while it ran shows as "<path> (deleted)")
        _e=$(readlink "/proc/$_p/exe" 2>/dev/null); _e=${_e% (deleted)}
        [ "$_e" = "$_dwant" ] && { printf '%s\n' "$prefix/lib/solwind"; return 0; }
    done
    _want=$(real_path "$app")
    for _p in $(pgrep -x 'qs|quickshell' 2>/dev/null); do
        tr '\0' '\n' < "/proc/$_p/cmdline" 2>/dev/null | awk 'prev == "-p" || prev == "--path" { print; exit } { prev = $0 }'
    done | while IFS= read -r _d; do
        _d=${_d%/}; _d=${_d%/shell.qml}
        [ "$(real_path "$_d")" = "$_want" ] && printf '%s\n' "$_d"
    done
    return 0
}
not_running() {
    _r=$(running)
    [ -z "$_r" ] && return 0
    if [ "$_r" = "?" ]; then
        t "pgrep (procps) is needed to check that Solwind isn't running; install it, then run $again again." \
          "Solwind'in çalışmadığını denetlemek için pgrep (procps) gerekli; kur, sonra $again komutunu yeniden çalıştır."
    else
        _r=$(printf '%s\n' "$_r" | head -n 1)
        t "Solwind is running from $_r. Quit it first (solwind quit), then run $again again." \
          "Solwind şu an $_r klasöründen çalışıyor. Önce kapat (solwind quit), sonra $again komutunu yeniden çalıştır."
    fi
    exit 1
}
# The package that owns a file, if a package manager knows it (a distro package must be removed with its tool)
package_of() {
    if command -v pacman >/dev/null 2>&1; then pacman -Qqo "$1" 2>/dev/null
    elif command -v dpkg >/dev/null 2>&1; then dpkg -S "$1" 2>/dev/null | cut -d: -f1
    elif command -v rpm >/dev/null 2>&1; then rpm -qf "$1" 2>/dev/null; fi
    return 0
}
# Your background service is on: its link points at this install's unit file
service_on() {
    for _l in "$config/systemd/user/"*.wants/solwind.service; do
        [ -L "$_l" ] && [ "$(readlink "$_l")" = "$unit" ] && return 0
    done
    return 1
}
# This install's fan helper runs, or its socket is on: its unit files are removed with the rest, and then nothing would
# hand the fans back if it died, nor could it be turned off any more
helper_on() {
    for _l in "$sysenabled"/*.wants/solwind-helper.socket; do
        [ -L "$_l" ] && [ "$(readlink "$_l")" = "$sysunits/solwind-helper.socket" ] && return 0
    done
    for _u in solwind-helper.socket solwind-helper.service; do
        [ "$(systemctl show -p FragmentPath --value "$_u" 2>/dev/null)" = "$sysunits/$_u" ] \
            && systemctl is-active --quiet "$_u" 2>/dev/null && return 0
    done
    return 1
}

case $mode in
install)
    need_rights
    [ "$(id -u)" != 0 ] || need_home
    not_running
    # Files of a distro package are not overwritten
    _pkg=$(package_of "$prefix/bin/solwind")
    if [ -n "$_pkg" ]; then
        t "Solwind under $prefix comes from the package $_pkg; make install would overwrite its files. Use the package, or another PREFIX." \
          "$prefix altındaki Solwind $_pkg paketinden geliyor; make install onun dosyalarının üzerine yazardı. Paketi kullan ya da başka bir PREFIX seç."
        exit 1
    fi
    # A 'solwind' command of another program is not overwritten
    if [ -e "$prefix/bin/solwind" ] && ! head -n 2 "$prefix/bin/solwind" 2>/dev/null | grep -q '^# Solwind launcher'; then
        t "$prefix/bin/solwind already exists and isn't Solwind's; it is not overwritten. Nothing was installed." \
          "$prefix/bin/solwind zaten var ve Solwind'in değil; üzerine yazılmaz. Hiçbir şey kurulmadı."
        exit 1
    fi
    # Another system-wide Solwind under the other standard prefix: two 'solwind' commands on PATH
    if [ -n "$std" ]; then
        for _p in /usr /usr/local; do
            [ "$_p" != "$prefix" ] && [ -f "$_p/share/solwind/plugin-catalog.json" ] || continue
            _pkg=$(package_of "$_p/bin/solwind")
            if [ -n "$_pkg" ]; then
                t "Solwind is also installed under $_p, from the package $_pkg. Remove that package first." \
                  "Solwind $_p altında da kurulu, $_pkg paketinden. Önce o paketi kaldır."
            else
                t "Solwind is also installed under $_p. Remove that one first: sudo make uninstall PREFIX=$_p" \
                  "Solwind $_p altında da kurulu. Önce onu kaldır: sudo make uninstall PREFIX=$_p"
            fi
            exit 1
        done
    fi
    ;;
uninstall)
    need_rights
    [ "$(id -u)" != 0 ] || need_home
    # Files of a distro package are removed with the package manager, not here
    _pkg=$(package_of "$prefix/bin/solwind")
    if [ -n "$_pkg" ]; then
        t "Solwind under $prefix comes from the package $_pkg: remove the package instead." \
          "$prefix altındaki Solwind $_pkg paketinden geliyor: onun yerine paketi kaldır."
        exit 1
    fi
    not_running
    # Without its file, a turned-on service can't be turned off cleanly any more (systemctl --user is yours, not root's)
    if service_on; then
        t "Your background service is on. Turn it off first: systemctl --user disable solwind.service, then run $again again." \
          "Arka plan servisin açık. Önce kapat: systemctl --user disable solwind.service, sonra $again komutunu yeniden çalıştır."
        exit 1
    fi
    # (stopping the socket stops the helper too, which hands the fans back first)
    if helper_on; then
        t "The fan helper is on. Turn it off first: sudo systemctl disable --now solwind-helper.socket, then run $again again." \
          "Fan yardımcısı açık. Önce kapat: sudo systemctl disable --now solwind-helper.socket, sonra $again komutunu yeniden çalıştır."
        exit 1
    fi
    ;;
installed)
    echo
    t "Solwind is installed under $prefix." "Solwind $prefix altına kuruldu."
    if [ -n "$std" ]; then
        t "  Start: solwind start   (every command: solwind help)" "  Başlatmak: solwind start   (bütün komutlar: solwind help)"
    else
        # (on the machine this was written on, systemd's user unit path, PATH and XDG_DATA_DIRS held /usr and
        # /usr/local but no other prefix; other systems may differ, hence "may not")
        t "  Start: $prefix/bin/solwind start" "  Başlatmak: $prefix/bin/solwind start"
        t "  $prefix isn't a standard place: the command may not be on PATH, and the" \
          "  $prefix standart bir yer değil: komut PATH'te olmayabilir ve"
        t "  background service can't be turned on (systemd doesn't look for services under $prefix)." \
          "  arka plan servisi açılamaz (systemd $prefix altında servis aramaz)."
    fi
    # No plugin comes with Solwind; the C++ ones of Solwind 1.2 and older aren't used any more. Yours, and the fan helper's (root's)
    if [ -n "$(find "$data/solwind/plugins" -name '*.so' 2>/dev/null | head -n 1)" ]; then
        t "  Your plugins are from an older Solwind and need their new version (without sudo): solwind plugin update" \
          "  Eklentilerin eski bir Solwind sürümünden, yenileri gerekiyor (sudo olmadan): solwind plugin update"
    elif [ -n "$(find "$data/solwind/plugins" "$helperplugins" -name '*.plugin.json' 2>/dev/null | head -n 1)" ]; then
        t "  Your plugins go on working. Whether a newer one is out: solwind plugins" \
          "  Eklentilerin çalışmaya devam eder. Daha yenisi var mı: solwind plugins"
    else
        t "  No plugin comes with Solwind. What there is for this laptop, and the command for each: solwind plugins" \
          "  Solwind eklentisiz gelir. Bu laptop için neler var ve her birinin komutu: solwind plugins"
        t "  Fan speeds are written by Solwind's fan helper (these ask for your password):" \
          "  Fan hızlarını Solwind'in fan yardımcısı yazar (bunlar şifreni sorar):"
        echo "    sudo systemctl enable --now solwind-helper.socket"
        echo "    solwind helper allow"
        t "    solwind helper install <name>" "    solwind helper install <ad>"
        t "  A keyboard light plugin (without sudo): solwind plugin install <name>" \
          "  Klavye ışığı eklentisi (sudo olmadan): solwind plugin install <ad>"
    fi
    if service_on; then
        t "  Your background service is on; it starts on your next login. To start it now:" \
          "  Arka plan servisin açık; sonraki oturum açılışında başlar. Şimdi başlatmak için:"
        echo "    systemctl --user daemon-reload && systemctl --user start solwind.service"
    elif [ -n "$std" ]; then
        t "  Start it on login (optional): systemctl --user enable --now solwind.service" \
          "  Oturum açılınca başlatmak (isteğe bağlı): systemctl --user enable --now solwind.service"
    fi
    t "  The window is a separate app: https://github.com/Solwind-app/Solwind-quickshell" \
      "  Pencere ayrı bir uygulama: https://github.com/Solwind-app/Solwind-quickshell"
    if [ ! -f /etc/udev/rules.d/90-solwind.rules ] && ls -d /sys/class/leds/*kbd_backlight* /sys/class/leds/*kbd_zoned_backlight* >/dev/null 2>&1; then
        t "  Keyboard light permission (optional), with Solwind running: solwind kbd allow (or Grant permission in Solwind-quickshell)" \
          "  Klavye ışığı izni (isteğe bağlı), Solwind çalışırken: solwind kbd allow (ya da Solwind-quickshell'de İzin ver)"
    fi
    ;;
removed)
    echo
    t "Solwind removed." "Solwind kaldırıldı."
    # What stays in the home folder: yours to keep or not. Asked only in a terminal, and "no" unless answered yes;
    # another Solwind install still uses these folders.
    _left=""
    [ -z "$home" ] || for _d in "$config/solwind" "$data/solwind" "$home/.cache/solwind"; do
        [ -d "$_d" ] && _left="$_left$_d$nl"
    done
    if [ -n "$_left" ]; then
        t "These stay in your home folder (settings, plugins, plugin build cache):" \
          "Bunlar ev klasöründe duruyor (ayarlar, eklentiler, eklenti derleme önbelleği):"
        printf '%s' "$_left"
        if [ -t 0 ] && [ ! -f /usr/share/solwind/plugin-catalog.json ] && [ ! -f /usr/local/share/solwind/plugin-catalog.json ]; then
            t "Delete them too? This can't be undone. [y/N]" "Bunlar da silinsin mi? Geri alınamaz. [e/H]"
            read -r _a || _a=""
            case "$_a" in
                y|Y|yes|YES|e|E|evet|EVET)
                    printf '%s' "$_left" | while IFS= read -r _d; do
                        case "$_d" in */solwind) rm -rf -- "$_d" && t "Deleted $_d" "Silindi: $_d" ;; esac
                    done ;;
                *) t "Kept." "Saklandı." ;;
            esac
        else
            t "Delete them by hand if you want." "İstersen elle sil."
        fi
    fi
    ;;
esac
exit 0
