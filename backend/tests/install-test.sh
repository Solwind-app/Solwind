#!/bin/sh
# Installation test: make install / udev / uninstall into a throw-away DESTDIR, without root.
#   backend/tests/install-test.sh [<Solwind checkout>]     (default: the one this script is in)
# It builds with make into a temporary folder. SOLWIND_INSTALL_BUILD=<folder> takes (or makes) the build there instead.
# What must be installed is written out below (expected_files): a file that is missing, added or has other permissions
# fails the test. Not covered: everything make does only without a DESTDIR (dist/install-check.sh, systemctl, udevadm,
# permissions under /sys).
set -u

die() { echo "install-test: $*" >&2; exit 2; }

[ "$(id -u)" != 0 ] || die "run it as an ordinary user, never as root"
src=$(cd "${1:-$(dirname "$0")/../..}" && pwd) || die "no such checkout"
[ -f "$src/Makefile" ] || die "no Makefile in $src"

# Nothing from the caller may change where make writes, or reach the real settings
unset MAKEFLAGS MFLAGS MAKEOVERRIDES GNUMAKEFLAGS MAKEFILES DESTDIR PREFIX UDEV_UID SUDO_UID SOLWIND_DIR SOLWIND_LIB SOLWIND_RUNTIME_DIR
export CMAKE_BUILD_PARALLEL_LEVEL="${CMAKE_BUILD_PARALLEL_LEVEL:-4}"

work=$(mktemp -d "${TMPDIR:-/tmp}/solwind-install-XXXXXX") || die "no temporary folder: nothing done"
# Without a DESTDIR make writes to the real system: it has to be a folder inside the one just made
safe_destdir() {
    case "$work" in /?*/solwind-install-??????) ;; *) die "unexpected temporary folder '$work': nothing done" ;; esac
    case "$1" in "$work"/?*) [ -d "$work" ] ;; *) die "DESTDIR '$1' is not inside $work: nothing done" ;; esac
}
safe_destdir "$work/root"
trap 'rm -rf "$work"' EXIT
trap 'exit 130' INT TERM HUP

mkdir -p "$work/home" "$work/config" "$work/data" "$work/cache" || die "can't write in $work"
export HOME="$work/home" XDG_CONFIG_HOME="$work/config" XDG_DATA_HOME="$work/data" XDG_CACHE_HOME="$work/cache"
export SOLWIND_LANG=en LC_ALL=C

failures=0
fail() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }
# same <what> <expected file> <actual file>
same() {
    diff -u "$2" "$3" > "$work/diff" && return 0
    fail "$1"
    sed -n '3,$p' "$work/diff" >&2
}

# ---------- the build ----------

build=${SOLWIND_INSTALL_BUILD:-$work/build}
case "$build" in /?*) ;; *) die "SOLWIND_INSTALL_BUILD must be an absolute path" ;; esac
if [ ! -f "$build/.solwind-built" ]; then
    make -C "$src" BUILD="$build" > "$work/build.log" 2>&1 || { tail -n 40 "$work/build.log" >&2; die "make failed"; }
fi

# run_make <target> <destdir> <prefix>    (umask 077: the modes must come from the Makefile, not from the caller)
run_make() {
    safe_destdir "$2"
    (umask 077; make -C "$src" "$1" BUILD="$build" DESTDIR="$2" PREFIX="$3" UDEV_UID=1000) > "$work/make.log" 2>&1 && return 0
    fail "make $1 PREFIX=$3 failed"
    tail -n 20 "$work/make.log" >&2
    return 1
}

# ---------- what must be there ----------

# type (f file, d folder, l link), mode, path; P is the prefix
expected_files() {
    sed "s|P/|${1#/}/|" <<'EOF'
f 755 P/bin/solwind
f 755 P/lib/solwind/solwindd
f 755 P/lib/solwind/solwind-helper
f 755 P/lib/solwind/solwind-plugin
f 755 P/lib/solwind/qml/Solwind/libsolwindqml.so
f 644 P/lib/solwind/qml/Solwind/qmldir
f 644 P/lib/solwind/qml/Solwind/solwindqml.qmltypes
f 644 P/lib/systemd/system/solwind-helper.service
f 644 P/lib/systemd/system/solwind-helper.socket
f 644 P/lib/systemd/user/solwind.service
f 644 P/share/licenses/solwind/LICENSE
f 644 P/share/solwind/VERSION
f 644 P/share/solwind/catalog-signers
f 644 P/share/solwind/plugin-catalog.json
f 644 P/share/solwind/dist/90-solwind.rules
f 644 P/share/solwind/docs/examples/quickshell/HeldSlider.qml
f 644 P/share/solwind/docs/examples/quickshell/Solwind.qml
f 644 P/share/solwind/docs/examples/quickshell/shell.qml
f 755 P/share/solwind/scripts/kbd-rule-check.sh
f 755 P/share/solwind/scripts/report.sh
f 644 etc/solwind/helper.conf
EOF
}

# The folders of the files above (all 755), and the empty plugin folder of the fan helper
expected_tree() {
    expected_files "$1" > "$work/files"
    {
        cat "$work/files"
        { sed 's|^. ... ||' "$work/files"; echo etc/solwind/plugins/-; } | while IFS= read -r p; do
            while p=$(dirname "$p"); [ "$p" != . ]; do echo "d 755 $p"; done
        done
    } | sort -u
}

tree_of() { find "$1" -mindepth 1 -printf '%y %m %P\n' | sort -u; }
files_of() { find "$1" ! -type d -printf '%y %m %P\n' | sort; }

# What an uninstall may leave: folders that other programs share
shared_folders() {
    p=${1#/}
    {
        for d in "$p" "$p/bin" "$p/lib" "$p/lib/systemd/system" "$p/lib/systemd/user" "$p/share/licenses" etc/udev/rules.d; do
            while [ "$d" != . ]; do echo "d 755 $d"; d=$(dirname "$d"); done
        done
    } | sort -u
}

# ---------- the content of what was installed ----------

check_content() {
    r=$1 p=$2
    units="$r$p/lib/systemd/user/solwind.service $r$p/lib/systemd/system/solwind-helper.service $r$p/lib/systemd/system/solwind-helper.socket"
    for u in $units; do
        [ -f "$u" ] || continue     # (the listing has said so)
        ! grep -q '@[A-Z]*@' "$u" || fail "${u#"$r"}: a @...@ placeholder is left"
    done
    ! grep -rqF -- "$r" "$r" || fail "the DESTDIR is written into an installed file: $(grep -rlF -- "$r" "$r" | head -n 1)"

    # every path a unit names, against what the package holds
    unit_line "$r" "$p/lib/systemd/user/solwind.service" ExecStart "$p/lib/solwind/solwindd"
    unit_line "$r" "$p/lib/systemd/user/solwind.service" ExecStopPost "-$p/lib/solwind/solwindd --hand-back"
    unit_line "$r" "$p/lib/systemd/user/solwind.service" Environment "SOLWIND_APP_DIR=$p/share/solwind"
    unit_line "$r" "$p/lib/systemd/system/solwind-helper.service" ExecStart "$p/lib/solwind/solwind-helper"
    unit_line "$r" "$p/lib/systemd/system/solwind-helper.service" ExecStopPost "-$p/lib/solwind/solwind-helper --hand-back"
    unit_line "$r" "$p/lib/systemd/system/solwind-helper.socket" ListenStream /run/solwind/helper.sock

    printf '{\n    "allow": []\n}\n' > "$work/conf"
    same "a new helper.conf allows nobody" "$work/conf" "$r/etc/solwind/helper.conf"

    # the installed command finds its own files (share/solwind next to bin), and the programs are of this version
    version=$(cat "$src/VERSION")
    got=$(sh "$r$p/bin/solwind" --version 2>&1)
    [ "$got" = "solwind $version ($r$p/share/solwind)" ] || fail "installed 'solwind --version' says: $got"
    got=$("$r$p/lib/solwind/solwindd" --version 2>&1)
    [ "$got" = "solwindd $version" ] || fail "installed 'solwindd --version' says: $got"
    for f in "$r$p/lib/solwind/solwindd" "$r$p/lib/solwind/solwind-helper" "$r$p/lib/solwind/solwind-plugin" \
             "$r$p/lib/solwind/qml/Solwind/libsolwindqml.so"; do
        [ -f "$f" ] || continue
        readelf -d "$f" > "$work/elf" 2>&1 || { fail "readelf ${f#"$r"} failed"; continue; }
        ! grep -Eq 'R(UN)?PATH' "$work/elf" || fail "${f#"$r"} has an RPATH: $(grep -E 'R(UN)?PATH' "$work/elf")"
    done
}
unit_line() {
    grep -qxF -- "$3=$4" "$1$2" 2>/dev/null || fail "$2: expected '$3=$4', found: $(grep "^$3=" "$1$2" 2>/dev/null)"
}

# ---------- the runs ----------

for prefix in /usr/local /usr /opt/solwind; do
    echo "== PREFIX=$prefix"
    root=$work/root${prefix##*/}
    run_make install "$root" "$prefix" || continue
    expected_tree "$prefix" > "$work/expected"
    tree_of "$root" > "$work/actual"
    same "PREFIX=$prefix: installed files and modes (- expected, + found)" "$work/expected" "$work/actual"
    check_content "$root" "$prefix"

    # the keyboard permission, as sudo make udev would put it there
    if run_make udev "$root" "$prefix"; then
        rule=$root/etc/udev/rules.d/90-solwind.rules
        [ "$(stat -c %a "$rule" 2>/dev/null)" = 644 ] || fail "the keyboard rule isn't there with mode 644"
        sed 's/@UID@/1000/g' "$src/dist/90-solwind.rules" > "$work/rule"
        same "the keyboard rule is the template with the user's id" "$work/rule" "$rule"
    fi

    # uninstall (the keyboard rule included): no file and no folder of Solwind's stays
    run_make uninstall "$root" "$prefix" || continue
    shared_folders "$prefix" > "$work/expected"
    tree_of "$root" > "$work/actual"
    same "PREFIX=$prefix: what is left after uninstall (- expected, + found)" "$work/expected" "$work/actual"
done

# What make must refuse, with nothing written. (Every DESTDIR stays inside $work, also if the check were gone.)
echo "== refused"
# refused <what> <make arguments...>
refused() {
    what=$1
    shift
    safe_destdir "$work/refused/root"
    if make -C "$src" BUILD="$build" DESTDIR="$work/refused/root/" "$@" > "$work/make.log" 2>&1; then fail "$what was accepted"; fi
    [ ! -e "$work/refused" ] || fail "$what: something was written"
    rm -rf "$work/refused"
}
refused "install with a relative PREFIX" install PREFIX=usr
refused "install without a build" install BUILD="$work/nobuild"
refused "udev without a user id" udev
refused "udev with a user name as the id" udev UDEV_UID=somebody

# An update over an older install: its leftovers go, the administrator's helper.conf stays; Solwind-quickshell's files
# (same prefix) stay through install and uninstall
echo "== update over an older install"
prefix=/usr/local
root=$work/rootupdate
p=$root$prefix
# old <file> <content>
old() { mkdir -p "$(dirname "$1")" && printf '%s\n' "$2" > "$1"; }
old "$p/include/solwind/FanPlugin.h" x
old "$p/lib/cmake/SolwindSdk/SolwindSdkConfig.cmake" x
old "$p/lib/solwind/old-plugin.so" x
old "$p/share/solwind/shell.qml" x
# (Solwind 1.1.0's own menu entry, icon and tray unit)
old "$p/share/applications/solwind.desktop" 'Exec=solwind'
old "$p/share/icons/hicolor/scalable/apps/solwind.svg" x
old "$p/lib/systemd/user/solwind-tray.service" "ExecStart=$prefix/bin/solwind --background"
mkdir -p "$p/lib/systemd/user/solwind.service.wants"
ln -s ../solwind-tray.service "$p/lib/systemd/user/solwind.service.wants/solwind-tray.service"
old "$root/etc/solwind/helper.conf" '{ "allow": ["somebody"] }'
chmod 644 "$root/etc/solwind/helper.conf"
if run_make install "$root" "$prefix"; then
    expected_files "$prefix" | sort > "$work/expected"
    files_of "$root" > "$work/actual"
    same "update: files after installing over an old install" "$work/expected" "$work/actual"
    [ "$(cat "$root/etc/solwind/helper.conf")" = '{ "allow": ["somebody"] }' ] || fail "update: helper.conf was overwritten"
    for d in "$p/include/solwind" "$p/lib/cmake/SolwindSdk" "$p/lib/systemd/user/solwind.service.wants"; do
        [ ! -e "$d" ] || fail "update: ${d#"$root"} is still there"
    done
fi
old "$p/share/applications/solwind.desktop" 'Exec=solwind-quickshell'
old "$p/share/icons/hicolor/scalable/apps/solwind.svg" x
old "$p/lib/systemd/user/solwind-tray.service" "ExecStart=$prefix/bin/solwind-quickshell --background"
# (what an interrupted install or an older version's fan permission leaves)
old "$p/lib/solwind.new/solwindd" x
old "$p/share/solwind.old/VERSION" x
old "$root/etc/udev/rules.d/91-solwind-fans.rules" x
files_of "$root" | grep -E 'solwind\.(desktop|svg)$|solwind-tray\.service$' > "$work/expected"
if run_make uninstall "$root" "$prefix"; then
    files_of "$root" > "$work/actual"
    same "update: only Solwind-quickshell's files are left after uninstall" "$work/expected" "$work/actual"
fi

if [ "$failures" -gt 0 ]; then
    echo "install-test: $failures failure(s)" >&2
    exit 1
fi
echo "install-test: passed"
