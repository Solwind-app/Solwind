# Solwind is built and installed with make, for the whole system (the only way to install it):
#   make                       builds the background service solwindd and its QML module for clients (CMake, Qt 6;
#                              without sudo, into build/)
#   sudo make install          installs under /usr/local (somewhere else: PREFIX=...)
#   sudo make uninstall        removes it, and the keyboard permission (your settings in ~/.config/solwind stay)
#   sudo make udev             keyboard light permission for you (optional; a window's "Grant permission" does the same)
#   sudo make uninstall-udev   removes that permission
#                              No plugin comes with Solwind (without one it only reads the sensors): solwind plugins
#                              lists them, solwind plugin install <name> downloads, builds and installs one (no sudo)
# Updating: git pull, make, solwind quit, sudo make install, solwind plugin update (a plugin is loaded only by the
# Solwind it was built for), then start it again (make install says how).
# Packaging: make DESTDIR=/package/root PREFIX=/usr install   (the checks against the running system are skipped)
# The window (menu entry, tray icon) is a separate app: https://github.com/Solwind-app/Solwind-quickshell

PREFIX  ?= /usr/local
DESTDIR ?=
# A trailing slash would end up in the paths written into the services ("DESTDIR=/" = none)
override PREFIX  := $(patsubst %/,%,$(PREFIX))
override DESTDIR := $(patsubst %/,%,$(DESTDIR))
# The recipes use the paths unquoted, so only plain absolute ones are accepted: a space would make "rm -rf" remove
# another folder. Checked in the shell, through the environment (exactly as given).
export SW_PREFIX  := $(PREFIX)
export SW_DESTDIR := $(DESTDIR)
CHECK_PATHS = case "$$SW_PREFIX" in /?*) ;; *) echo "PREFIX must be an absolute path (got: '$$SW_PREFIX')" >&2; exit 1 ;; esac; \
	case "$$SW_DESTDIR" in ""|/?*) ;; *) echo "DESTDIR must be empty or an absolute path (got: '$$SW_DESTDIR')" >&2; exit 1 ;; esac; \
	case "$$SW_PREFIX$$SW_DESTDIR" in *[!A-Za-z0-9_./+-]*) \
		echo "PREFIX and DESTDIR may only use letters, digits and _ . / + - (no spaces)" >&2; exit 1 ;; esac

# The build (make): solwindd and the QML module Solwind. build/, or BUILD=<folder> on the command line (not from the
# environment: BUILD is a common name)
BUILD := $(if $(filter command line,$(origin BUILD)),$(BUILD),build)
APPDIR  = $(DESTDIR)$(PREFIX)/share/solwind
# solwindd, its plugin SDK library, solwind-plugin and the QML module (the launcher finds them next to share/solwind:
# <prefix>/lib/solwind)
LIBDIR  = $(DESTDIR)$(PREFIX)/lib/solwind
# The plugin SDK for building plugins (solwind plugin install): its headers and its CMake package
INCDIR  = $(DESTDIR)$(PREFIX)/include/solwind
SDKDIR  = $(DESTDIR)$(PREFIX)/lib/cmake/SolwindSdk
BINDIR  = $(DESTDIR)$(PREFIX)/bin
APPSDIR = $(DESTDIR)$(PREFIX)/share/applications
ICONDIR = $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps
UNITDIR = $(DESTDIR)$(PREFIX)/lib/systemd/user
# solwind-helper's socket and service (root, docs/HELPER.md) and its folder in /etc (one place, whatever the prefix)
SYSUNITDIR = $(DESTDIR)$(PREFIX)/lib/systemd/system
# (there while systemd is the init, sd_booted(3))
SYSTEMD_RUNS = /run/systemd/system
HELPERETC  = $(DESTDIR)/etc/solwind
LICDIR  = $(DESTDIR)$(PREFIX)/share/licenses/solwind
# The keyboard rule has one place, whatever the prefix: solwindd's grant/remove (D-Bus) use the same file
UDEVDIR = $(DESTDIR)/etc/udev/rules.d
# Keyboard lights (their files go back to root when the permission is removed)
KBD_LEDS = /sys/class/leds/*:kbd_backlight /sys/class/leds/*:kbd_backlight_* /sys/class/leds/*:kbd_zoned_backlight-*
# HP four-zone colour files (older copies of the hp-wmi-fan-and-backlight-control module)
KBD_ZONES = /sys/devices/platform/hp-wmi/rgb_zones/zone*
# The rule gives access to one user: the one running "sudo make udev" (SUDO_UID), or UDEV_UID=<id>
UDEV_UID ?= $(SUDO_UID)

# Files needed at runtime (README, dist etc. are not installed; the license goes to share/licenses)
APP_FILES = VERSION plugin-catalog.json catalog-signers
APP_DIRS  = scripts

# Solwind 1.1.0 and older installed the window's menu entry, icon and tray icon unit; they are Solwind-quickshell's
# now (same file names). Removed only while they are still those old ones (they run solwind, not solwind-quickshell):
# the tray unit would run "solwind --background" for nothing at every start of the service
OLD_UI_CLEANUP = if grep -q '^Exec=\(.*/\)\?solwind$$' $(APPSDIR)/solwind.desktop 2>/dev/null; then \
		rm -f $(APPSDIR)/solwind.desktop $(ICONDIR)/solwind.svg; fi; \
	if grep -q '^ExecStart=.*/solwind --background$$' $(UNITDIR)/solwind-tray.service 2>/dev/null; then \
		rm -f $(UNITDIR)/solwind-tray.service $(UNITDIR)/solwind.service.wants/solwind-tray.service; fi; \
	rmdir $(UNITDIR)/solwind.service.wants 2>/dev/null || true

# The HP and MSI fan permission of older versions (solwind fan-permission, now solwind-helper), if it was given: the fans
# on automatic, the files back to root
RESET_FAN_PERMS = for h in /sys/class/hwmon/hwmon*; do \
		if [ "$$(cat "$$h/name" 2>/dev/null)" = hp ] && [ -e "$$h/pwm1_enable" ]; then \
			echo 2 > "$$h/pwm1_enable"; chown 0 "$$h/pwm1" "$$h/pwm2" "$$h/pwm1_enable" || true; fi; \
		if [ "$$(cat "$$h/name" 2>/dev/null)" = msi_wmi_platform ]; then \
			for f in "$$h"/pwm[12]_enable; do [ -e "$$f" ] && { echo 2 > "$$f"; chown 0 "$$f" || true; }; done; \
			for f in "$$h"/pwm[12]_auto_point*_pwm; do [ -e "$$f" ] && { chown 0 "$$f" || true; }; done; fi; done; \
	e=/sys/devices/platform/msi-ec/cooler_boost; if [ -e "$$e" ]; then echo off > "$$e"; chown 0 "$$e" || true; fi

# The light files back to root (owner root, 0644; kbd_rgb_mode keeps its write-only mode); only as root, for a real
# system (no DESTDIR). Only files our rule (owner changed) or an older one (0666) touched: a permission another rule
# gave (a group, root-owned) stays.
RESET_PERMS = rp() { [ -e "$$1" ] || return 0; case "$$(stat -c "%u %a" "$$1")" in "0 666") ;; "0 "*) return 0 ;; esac; \
		chown root:root "$$1"; [ -z "$${2:-}" ] || chmod 0644 "$$1"; }; \
	for d in $(KBD_LEDS); do [ -d "$$d" ] || continue; rp "$$d/brightness" m; rp "$$d/multi_intensity" m; rp "$$d/kbd_rgb_mode"; done; \
	for f in $(KBD_ZONES); do rp "$$f" m; done; true
LIVE = [ -z "$(DESTDIR)" ] && [ "$$(id -u)" = 0 ]


.PHONY: all build help install uninstall udev uninstall-udev

all: build

# Release build, without the tests. RPATH: solwindd only $ORIGIN (its libsolwind-sdk.so lies next to it); the QML
# module none (the system's Qt). Not as
# root: the build folder would belong to root.
build:
	@command -v cmake >/dev/null 2>&1 || { echo "cmake is needed to build Solwind (and Qt 6: base, declarative)" >&2; exit 1; }
	@[ "$$(id -u)" != 0 ] || { echo "Build without sudo: make   (then: sudo make install)" >&2; exit 1; }
	@# (CMAKE_SKIP_RPATH=OFF: a build folder of Solwind 1.0 has ON in its cache, and solwindd wouldn't find its SDK)
	cmake -S backend -B $(BUILD) -DCMAKE_BUILD_TYPE=Release -DSOLWIND_BUILD_TESTS=OFF -DCMAKE_SKIP_RPATH=OFF \
		$(if $(wildcard $(BUILD)/CMakeCache.txt),,$(if $(shell command -v ninja),-G Ninja,))
	cmake --build $(BUILD)
	@# (what make install compares the sources with: a build that had nothing to do still counts as up to date)
	@touch $(BUILD)/.solwind-built
	@echo; echo "Built. To install it: sudo make install   (then the plugins you need: solwind plugins)"

help:
	@echo "Solwind $$(cat VERSION)"
	@echo "  make                       build it (without sudo)"
	@echo "  sudo make install          install under $(PREFIX)"
	@echo "  sudo make uninstall        remove it (your settings stay)"
	@echo "  sudo make udev             keyboard light permission for you (optional)"
	@echo "  sudo make uninstall-udev   remove that permission"

install:
	@[ -x $(BUILD)/solwindd ] && [ -f $(BUILD)/libsolwind-sdk.so ] && [ -x $(BUILD)/solwind-plugin ] && [ -x $(BUILD)/solwind-helper ] && [ -f $(BUILD)/sdk-install/SolwindSdkConfig.cmake ] \
		&& [ -f $(BUILD)/qml/Solwind/qmldir ] && [ -f $(BUILD)/qml/Solwind/libsolwindqml.so ] \
		|| { echo "Not built yet: run make first (without sudo), then sudo make install" >&2; exit 1; }
	@# a build older than this tree (git pull without make) would put an old solwindd next to the new files
	@v=$$($(BUILD)/solwindd --version 2>/dev/null); [ "$$v" = "solwindd $$(cat VERSION)" ] \
		|| { echo "The build is of another version ($$v; this tree: $$(cat VERSION)): run make first (without sudo)" >&2; exit 1; }
	@[ -f $(BUILD)/.solwind-built ] || { echo "Not built with make yet: run make first (without sudo)" >&2; exit 1; }
	@n=$$([ ! -d backend ] || find backend -path backend/tests -prune -o -newer $(BUILD)/.solwind-built -type f -print 2>/dev/null | head -n 1); \
		[ -z "$$n" ] || { echo "The build is older than the source ($$n changed): run make first (without sudo)" >&2; exit 1; }
	@$(CHECK_PATHS)
	@[ -n "$(DESTDIR)" ] || sh dist/install-check.sh install "$(PREFIX)"
	@# the new copy is built next to the old one and swapped in only when complete (files of older versions go too)
	rm -rf $(APPDIR).new $(APPDIR).old
	install -d $(APPDIR).new/dist
	cp -r --no-preserve=ownership,mode $(APP_FILES) $(APP_DIRS) $(APPDIR).new/
	install -m 644 dist/90-solwind.rules $(APPDIR).new/dist/
	@# the JSON plugins that come with Solwind (solwind helper install <Brand>/<name>)
	install -d $(APPDIR).new/docs/examples
	@# and the Quickshell file to copy into a config of your own (docs/WRITING-A-UI.md)
	cp -r --no-preserve=ownership,mode docs/examples/plugins docs/examples/quickshell $(APPDIR).new/docs/examples/
	find $(APPDIR).new -type d -exec chmod 755 {} +
	find $(APPDIR).new -type f -exec chmod 644 {} +
	chmod 755 $(APPDIR).new/scripts/*.sh
	if [ -e $(APPDIR) ]; then mv $(APPDIR) $(APPDIR).old; fi
	mv $(APPDIR).new $(APPDIR)
	rm -rf $(APPDIR).old
	@# solwindd and the QML module, swapped in the same way
	rm -rf $(LIBDIR).new $(LIBDIR).old
	install -d $(LIBDIR).new/qml/Solwind
	install -m 755 $(BUILD)/solwindd $(LIBDIR).new/solwindd
	install -m 644 $(BUILD)/libsolwind-sdk.so $(LIBDIR).new/libsolwind-sdk.so
	install -m 755 $(BUILD)/solwind-plugin $(LIBDIR).new/solwind-plugin
	install -m 755 $(BUILD)/solwind-helper $(LIBDIR).new/solwind-helper
	install -m 755 $(BUILD)/qml/Solwind/libsolwindqml.so $(LIBDIR).new/qml/Solwind/
	install -m 644 $(BUILD)/qml/Solwind/qmldir $(BUILD)/qml/Solwind/solwindqml.qmltypes $(LIBDIR).new/qml/Solwind/
	if [ -e $(LIBDIR) ]; then mv $(LIBDIR) $(LIBDIR).old; fi
	mv $(LIBDIR).new $(LIBDIR)
	rm -rf $(LIBDIR).old
	@# the plugin SDK: the headers (by their path under backend/src) and the CMake package (SolwindSdkConfig.cmake)
	rm -rf $(INCDIR) $(SDKDIR)
	while read -r h; do install -Dm 644 backend/$$h $(INCDIR)/$${h#src/} || exit 1; done < $(BUILD)/sdk-install/headers.txt
	install -Dm 644 -t $(SDKDIR) $(BUILD)/sdk-install/SolwindSdkConfig.cmake $(BUILD)/sdk-install/SolwindPlugin.cmake
	install -Dm 755 bin/solwind $(BINDIR)/solwind
	@$(OLD_UI_CLEANUP)
	install -d $(UNITDIR)
	sed -e 's|@BINDIR@|$(PREFIX)/bin|g' -e 's|@LIBDIR@|$(PREFIX)/lib/solwind|g' -e 's|@APPDIR@|$(PREFIX)/share/solwind|g' \
		dist/solwind.service > $(UNITDIR)/solwind.service
	chmod 644 $(UNITDIR)/solwind.service
	@# the fan helper: its units (not enabled: sudo systemctl enable --now solwind-helper.socket), its plugin folder and
	@# an empty helper.conf (nobody may write until solwind helper allow); an existing helper.conf stays. System-wide
	@# only: as root or into a package (DESTDIR); an install as your user (PREFIX=~/.local) has no fan helper
	@if [ -n "$(DESTDIR)" ] || [ "$$(id -u)" = 0 ]; then \
		install -d $(SYSUNITDIR) && \
		sed 's|@LIBDIR@|$(PREFIX)/lib/solwind|g' dist/solwind-helper.service > $(SYSUNITDIR)/solwind-helper.service && \
		install -m 644 dist/solwind-helper.socket $(SYSUNITDIR)/solwind-helper.socket && \
		chmod 644 $(SYSUNITDIR)/solwind-helper.service && \
		install -d -m 755 $(HELPERETC) $(HELPERETC)/plugins && \
		{ [ -e $(HELPERETC)/helper.conf ] || { printf '{\n    "allow": []\n}\n' > $(HELPERETC)/helper.conf && chmod 644 $(HELPERETC)/helper.conf; }; } \
		|| exit 1; \
	else echo "(not root: the fan helper's units and /etc/solwind are not installed; fans are only read then)"; fi
	install -Dm 644 LICENSE $(LICDIR)/LICENSE
	@# a fan helper that runs is still the program that was replaced (root's, and it outlives solwindd): started again as
	@# this one. No fan is driven now (solwindd doesn't run, checked above), and a stopping helper hands them back anyway
	@if [ -z "$(DESTDIR)" ] && [ "$$(id -u)" = 0 ] && [ -d "$(SYSTEMD_RUNS)" ]; then \
		systemctl daemon-reload && systemctl try-restart solwind-helper.service \
		|| echo "(a running fan helper may still be the old one: sudo systemctl daemon-reload && sudo systemctl restart solwind-helper)"; fi
	@[ -n "$(DESTDIR)" ] || sh dist/install-check.sh installed "$(PREFIX)"

uninstall:
	@$(CHECK_PATHS)
	@[ -n "$(DESTDIR)" ] || sh dist/install-check.sh uninstall "$(PREFIX)"
	rm -rf $(APPDIR) $(APPDIR).new $(APPDIR).old $(LIBDIR) $(LIBDIR).new $(LIBDIR).old $(LICDIR) $(INCDIR) $(SDKDIR)
	@# the command only if it is Solwind's launcher (a 'solwind' of another program stays)
	if [ -f $(BINDIR)/solwind ] && head -n 2 $(BINDIR)/solwind | grep -q '^# Solwind launcher'; then rm -f $(BINDIR)/solwind; fi
	rm -f $(UNITDIR)/solwind.service $(SYSUNITDIR)/solwind-helper.service $(SYSUNITDIR)/solwind-helper.socket
	@# (Solwind-quickshell's menu entry and tray unit stay; Solwind 1.1.0's own go)
	@$(OLD_UI_CLEANUP)
	@# the fan helper's helper.conf and plugin folder: a package's go (only what install put there, by name; the folder
	@# only if empty), a system's stay (the administrator's)
	@if [ -n "$(DESTDIR)" ]; then rm -f $(HELPERETC)/helper.conf; rmdir $(HELPERETC)/plugins $(HELPERETC) 2>/dev/null || true; \
	elif [ -d $(HELPERETC) ]; then echo "(/etc/solwind - the fan helper's plugins and helper.conf - stays: sudo rm -r /etc/solwind removes it)"; fi
	@# the keyboard permission (one rule in /etc for every install): only as root, and not while another Solwind
	@# install is left that uses it
	@if [ -n "$(DESTDIR)" ]; then $(MAKE) --no-print-directory uninstall-udev; \
	elif [ "$$(id -u)" != 0 ]; then echo "(not root: the keyboard permission in $(UDEVDIR) is not touched)"; \
	elif [ -f /usr/share/solwind/plugin-catalog.json ] || [ -f /usr/local/share/solwind/plugin-catalog.json ]; then \
		echo "(the keyboard permission stays: another Solwind install uses it)"; \
	else $(MAKE) --no-print-directory uninstall-udev; fi
	@[ -n "$(DESTDIR)" ] || sh dist/install-check.sh removed "$(PREFIX)"

# Keyboard light permission: the rule for one user, applied right away (packagers: the rule needs a user id, so it
# can't be shipped in a package; users grant it from the app instead). The rendered rule is checked line by line
# before it is put in place.
udev:
	@$(CHECK_PATHS)
	@case "$(UDEV_UID)" in ""|*[!0-9]*) echo "Run it as: sudo make udev   (or UDEV_UID=<user id>)" >&2; exit 1 ;; esac
	install -d $(UDEVDIR)
	sed 's/@UID@/$(UDEV_UID)/g' dist/90-solwind.rules > $(UDEVDIR)/90-solwind.rules.new
	sh scripts/kbd-rule-check.sh $(UDEVDIR)/90-solwind.rules.new $(UDEV_UID) || { rm -f $(UDEVDIR)/90-solwind.rules.new; exit 1; }
	chmod 644 $(UDEVDIR)/90-solwind.rules.new
	@# earlier versions made the files writable for everyone (0666): reset them first
	@if $(LIVE); then $(RESET_PERMS); fi
	mv $(UDEVDIR)/90-solwind.rules.new $(UDEVDIR)/90-solwind.rules
	@if $(LIVE) && command -v udevadm >/dev/null; then \
		udevadm control --reload-rules && udevadm trigger --action=change --subsystem-match=leds \
			&& udevadm trigger --action=change --subsystem-match=platform --sysname-match=hp-wmi && udevadm settle; \
	fi

uninstall-udev:
	@$(CHECK_PATHS)
	@if $(LIVE) && [ -f $(UDEVDIR)/91-solwind-fans.rules ]; then $(RESET_FAN_PERMS); fi
	rm -f $(UDEVDIR)/90-solwind.rules $(UDEVDIR)/91-solwind-fans.rules
	@if $(LIVE); then command -v udevadm >/dev/null && udevadm control --reload-rules; $(RESET_PERMS); fi
