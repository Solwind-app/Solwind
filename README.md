# Solwind

**Fan control and keyboard lighting for Linux laptops.**

Solwind is a background service, **solwindd**, that drives your laptop's fans and keyboard light, with:

- **a D-Bus API** anyone can build a UI on;
- **plugins** for each kind of hardware, each a single JSON file without code;
- **a window**, [Solwind-quickshell](https://github.com/Solwind-app/Solwind-quickshell), made with [Quickshell](https://quickshell.org) for [Caelestia dots](https://github.com/caelestia-dots), in its own repository (screenshots there). You don't need it: the service and the `solwind` command work without it.

> [!WARNING]
> **This is an early project, and by using it you accept the risks below.**
>
> I did everything I could to keep it from causing harm:
>
> - every fan Solwind drives goes to 100% above a safety limit;
> - fans go back to automatic when it quits or crashes;
> - speeds have a lower limit;
> - a plugin that can't be trusted isn't loaded.
>
> That still isn't a guarantee. I tested it on my own HP Victus 16-r0xxx and an old Acer Aspire E5-573G. The ASUS, Lenovo, Alienware, MSI and OpenRGB plugins have never run on real hardware.
>
> What could go wrong:
>
> - A bad fan setting, or a driver or firmware that behaves differently from mine, can make your laptop run hot or slow down.
> - Fans can stay at a fixed speed, or not spin when they should, until you quit Solwind or restart.
> - Your laptop can freeze or restart. One person reported this on an MSI with custom fan curves in another tool.
> - Heat over time can shorten the life of your hardware, and in the worst case damage it.
>
> Keep an eye on your temperatures at first. Solwind comes without any warranty (sections 15 and 16 of the [license](LICENSE)). If something breaks, I can't take responsibility for it, so if that's not okay with you, don't use it.

> [!NOTE]
> I used AI assistance while building this project. I reviewed parts of the code myself and tested the features my own laptops have before publishing it.

## What it does

- **Fans:** Auto, Fixed or Curve for each fan, following the CPU, the GPU or the hotter one, plus profiles, max fan and a 10-minute graph.
- **Safety:** every fan Solwind drives runs at 100% above the limit you set (70–95 °C, 90 by default). It does the same when no temperature can be read for 15 seconds. When Solwind quits, crashes or hangs, the fans go back to automatic. Fans of a kernel driver are written only by a small root helper with rules of its own; NBFC writes through its own service.
- **Keyboard:** color, brightness and effects. It only shows what your keyboard can do.
- **The rest:** temperatures and usage, notifications, terminal commands, English and Turkish. The window adds a tray icon.

## Developers

| You want to | Read |
|---|---|
| write your own UI, widget or script on top of Solwind | [docs/WRITING-A-UI.md](docs/WRITING-A-UI.md): for Quickshell it is [one file to copy](docs/examples/quickshell/Solwind.qml), with examples in QML, Python and C++ |
| look up a D-Bus property or method | [docs/DBUS.md](docs/DBUS.md) |
| add support for your laptop (a JSON file, no code) | [docs/PLUGINS.md](docs/PLUGINS.md) |
| know which boards each plugin and driver works on | [HARDWARE.md](https://github.com/Solwind-app/Solwind-plugins/blob/main/HARDWARE.md) in Solwind-plugins |
| know what the root fan helper does and allows | [docs/HELPER.md](docs/HELPER.md) |

## Supported laptops

What Solwind drives comes from plugins, one for each kind of hardware. **The list of boards and models, with known problems, is [HARDWARE.md](https://github.com/Solwind-app/Solwind-plugins/blob/main/HARDWARE.md).** "Tested" has three levels:

- **Tested:** someone ran it on that laptop and sent the RPM values ([hardware report](https://github.com/Solwind-app/Solwind/issues/new?template=hardware-report.yml)).
- **Driver only:** the kernel driver or NBFC config supports that laptop, but nobody tested Solwind on it yet. An untested fan plugin only reads until you try it with `solwind helper test`.
- **No:** never run on real hardware.

| Laptop | Fans | Keyboard | Tested |
|---|---|---|---|
| HP Victus 16-r0xxx (board 8BBD) | `NBFC/nbfc`, or `HP/hp-wmi-fan` with a driver patched for this board ([the public ones don't know it yet](#fans-through-a-kernel-driver)) | `HP/hp-wmi-keyboard`: color, brightness, effects | Tested |
| Acer Aspire E5-573G | `NBFC/nbfc` with the `Acer Aspire E5-575G` config | | Tested |
| Other laptops with an [NBFC](https://github.com/nbfc-linux/nbfc-linux) config | `NBFC/nbfc` | | Driver only |
| Other HP Victus / OMEN boards the [hp-wmi driver](#fans-through-a-kernel-driver) controls fans on, single-zone RGB | `HP/hp-wmi-fan` (or `NBFC/nbfc`) | `HP/hp-wmi-keyboard` | Driver only |
| HP Victus / OMEN, four-zone RGB | `HP/hp-wmi-fan` (or `NBFC/nbfc`) | `HP/hp-wmi-keyboard-zones`, or `HP/hp-wmi-rgb-zones` for other modules: one color, or one per zone with `solwind kbd zones` (not tried on a real one) | Fans: driver only; keyboard: no |
| ASUS laptops whose driver has custom fan curves (`asus_custom_fan_curve`) | `ASUS/asus-fan-curve`: automatic or full speed for now | | Driver only |
| Lenovo Legion with the kernel's `lenovo-wmi-other` driver (Linux 7.0 or newer) | `Lenovo/lenovo-wmi-fan` | | Driver only |
| Alienware and Dell G with the kernel's `alienware-wmi` driver (Linux 6.16 or newer) | `Alienware/alienware-fan-boost` | | Driver only |
| MSI, single color | `MSI/msi-fan`: full speed only | `MSI/msi-ec-keyboard`: brightness | No |
| MSI RGB (SteelSeries) | `MSI/msi-fan`: full speed only | `OpenRGB/openrgb`: one color, brightness | No |
| Other RGB keyboards [OpenRGB](https://openrgb.org) supports | | `OpenRGB/openrgb` | No |

**You tried it?** Send a [hardware report](https://github.com/Solwind-app/Solwind/issues/new?template=hardware-report.yml) with the RPM values: your laptop moves up to "Tested".

**Yours isn't listed?** Run `solwind plugin probe --out ~/drafts`. It only reads your laptop (it changes nothing) and drafts the plugins it can. [docs/PLUGINS.md](docs/PLUGINS.md) explains the rest. Laptops whose fans live only in the embedded controller need NBFC instead.

## Install

| Needed | For | Arch package |
|---|---|---|
| CMake, Qt 6.5 or newer, a C++20 compiler, git, libsystemd headers | building it | `cmake`, `qt6-base`, `qt6-declarative`, `base-devel`, `git` (`systemd` has the headers) |
| systemd, a polkit agent | the service, password dialogs | `systemd`, e.g. `hyprpolkitagent` |
| Optional | new plugins without a new Solwind | `openssh` (8.1 or newer: checks the signed plugin list) |
| Optional | NVIDIA readings, GPU names | `nvidia-utils`, `pciutils` |

```sh
git clone https://github.com/Solwind-app/Solwind.git
cd Solwind
make
sudo make install
```

Solwind installs under `/usr/local` and comes with no plugins. Install the ones for your laptop:

```sh
solwind plugins                   # lists them, and which fit this computer
solwind plugin install NBFC/nbfc
```

```sh
solwind start                     # start the service
```

To start it at every login, run `systemctl --user enable solwind.service`. Then follow the part for your laptop below.

**The window:** install [Solwind-quickshell](https://github.com/Solwind-app/Solwind-quickshell) after Solwind. It needs Quickshell and Caelestia shell.

## Setup for your laptop

### Fans through NBFC

Set NBFC up first ([guide](https://github.com/nbfc-linux/nbfc-linux#readme); on Arch it's `nbfc-linux` from the AUR):

```sh
sudo nbfc update                  # download the laptop configs
nbfc config -l                    # all configs: look for your exact model
sudo nbfc config -s "<config name>"
sudo nbfc start --read-only       # only reads: check that the fans and temperature look right
nbfc status -a
sudo nbfc stop && sudo systemctl enable --now nbfc_service
```

If no config fits, don't force one. Configs using ACPI methods need `acpi_call` (`acpi_call-dkms`).

**No config for your exact model?** A sibling model's config often fits, but check it first:

1. Compare the files in `/usr/share/nbfc/configs/`. A config that really fits uses the same registers (`ReadRegister`, `WriteRegister`, `RegisterWriteConfigurations`) and the same speed range.
2. Run `sudo nbfc restart --read-only` and put the laptop under load. The fan speed in `nbfc status -a` must rise with the temperature and fall after.
3. Only then switch read-only off. Plugged in, run `solwind boost 3` (the fans must speed up), then `solwind quit` (they must go back to automatic).

### HP keyboard lights

These need the module [hp-wmi-fan-and-backlight-control](https://github.com/TUXOV/hp-wmi-fan-and-backlight-control); the official kernel doesn't support them yet. (`HP/hp-wmi-rgb-zones` is for two other modules, see [HARDWARE.md](https://github.com/Solwind-app/Solwind-plugins/blob/main/HARDWARE.md#hp-keyboard-lights).) Remove older copies first (`dkms status`).

```sh
git clone https://github.com/TUXOV/hp-wmi-fan-and-backlight-control
cd hp-wmi-fan-and-backlight-control
make install-arch                 # other distros: make && sudo make install-dkms
```

After a reboot, `ls /sys/class/leds | grep hp::` lists the light. Install `HP/hp-wmi-keyboard`, then run `solwind kbd allow` (or use **Grant permission** on the window's Keyboard page). It lets your user, and nobody else, set the light without root; `solwind kbd deny` takes that back.

### Fans through a kernel driver

`HP/hp-wmi-fan`, `ASUS/asus-fan-curve`, `Lenovo/lenovo-wmi-fan`, `Alienware/alienware-fan-boost` and `MSI/msi-fan` need no NBFC. Solwind's fan helper (`solwind-helper`, a small root service) writes the driver's files. `solwind plugins` says which one fits your laptop, and [HARDWARE.md](https://github.com/Solwind-app/Solwind-plugins/blob/main/HARDWARE.md) what each needs. With HP's as the example:

```sh
solwind quit
sudo nbfc stop && sudo systemctl disable nbfc_service    # if you had NBFC: both can't drive the fans
solwind plugin disable NBFC/nbfc
sudo systemctl enable --now solwind-helper.socket
solwind helper allow
solwind helper install HP/hp-wmi-fan
solwind start
```

**All of them but HP's are untested:** they only read until you allow them to write for 2 hours, `solwind helper test ASUS/asus-fan-curve`. Watch the temperatures and the fans while you try it, and please send a [hardware report](https://github.com/Solwind-app/Solwind/issues/new?template=hardware-report.yml).

About HP:

- It uses the `pwm1` and `pwm2` of the hp-wmi driver: the official kernel's, from Linux 7.3 on, or the module above. Each has them only on the boards in its own list, so another kernel or the module can know a board the other doesn't.
- **On the boards 8A3D, 8C2F, 8D2F and 8DD0 it only reads:** there the driver's own automatic mode can leave the fans standing still under load ([more](https://github.com/Solwind-app/Solwind-plugins/blob/main/HARDWARE.md#hp-fans)). My own board does it too, for about two minutes after Solwind gives the fans back (`solwind quit`, all fans on Auto). So the helper watches them for three minutes and runs them at 100% if they stand still at 75 °C, until it is below 60 °C.
- I tested it on one board, my 8BBD, and with a patched module: neither public list has that board yet. The official driver works the same way in its source, but nobody told me of trying it. On your board, watch the temperatures and the fans at first, and please send a [hardware report](https://github.com/Solwind-app/Solwind/issues/new?template=hardware-report.yml).
- A fan that stands still although Solwind asks for half its speed or more goes back to automatic after 15 seconds, and Solwind tells you.
- Both fans share one mode, so a fan on Auto next to a driven one runs at that one's speed.
- The lowest speed Solwind writes is 42% of the range (about 2000 RPM on mine); only automatic control stops the fans.

To go back to NBFC:

```sh
solwind quit
solwind helper remove HP/hp-wmi-fan
solwind plugin enable NBFC/nbfc
sudo systemctl enable --now nbfc_service
solwind start
```

### MSI

Not tested on hardware. Solwind never writes the embedded controller itself.

| Your kernel has | You get |
|---|---|
| the [msi-ec](https://github.com/MControlSuite/msi-ec) module, on a laptop it supports | max fan (`cooler_boost`: full speed or automatic, nothing in between; on automatic the firmware alone cares for the heat, Solwind's safety limit doesn't act), and the brightness of single-color keyboards |
| only its own msi-ec (without the module) | nothing: it knows only the battery limits |

```sh
solwind helper install MSI/msi-fan          # the steps are under "Fans through a kernel driver"
solwind plugin install MSI/msi-ec-keyboard
```

One person reported hard resets on an MSI with custom curves in another tool; Solwind doesn't write curves there.

### RGB keyboards through OpenRGB

Install [OpenRGB](https://openrgb.org) and check that it sees the keyboard: `openrgb --list-devices`. Then `solwind plugin install OpenRGB/openrgb`.

- Solwind uses it only when no plugin takes a keyboard light of the kernel.
- Start its server yourself: `openrgb --server`, or OpenRGB's own autostart with the SDK server on. Solwind connects to it on 127.0.0.1:6742 and never starts it: OpenRGB looks for lights on the mainboard's buses too, and its README warns that this has damaged hardware before. The server has no password, so any program on this computer can use it.
- OpenRGB's udev rules give your user wide hardware access.
- Solwind sets one color on the whole keyboard.

### Keyboard colors from your theme

The light can follow your desktop's colors, whatever makes them: Caelestia, matugen, pywal or another one. It takes one command that runs when the theme changes: [docs/THEMES.md](docs/THEMES.md).

## Usage

The service keeps controlling the fans until `solwind quit` stops it; then the fans go back to automatic.

```sh
solwind status                    # fans, temperatures, active profile
solwind profile quiet             # apply a profile
solwind boost 15                  # max fan for 15 minutes (on / off)
solwind fan 1 fixed 40            # one fan: auto | fixed <%> | curve 45:20 60:50 80:100; all: every fan
solwind kbd color "#ff0000"       # also brightness, effect, speed, info
solwind log -f                    # the service's log
solwind watch                     # for scripts and UIs: everything as JSON lines, live
solwind --help                    # everything
```

Exit codes: 0 done, 1 error, 2 wrong usage, 3 already running, 4 not running. To bind a key in Hyprland, run `solwind profile performance` from it.

Fans back to automatic by hand: `solwind quit`; with NBFC also `nbfc set -a`.

## Update and uninstall

```sh
git pull && make
solwind quit
sudo make install
solwind plugin update
solwind start
```

`solwind plugin update` doesn't update a plugin installed from a local folder: install that one again from its folder.

**From Solwind 1.2.0 or older:** plugins are JSON files now; `solwind plugin update` replaces the built ones.

**From Solwind 1.1.0:** the window isn't part of Solwind any more. `sudo make install` removes the window files, menu entry and tray icon unit 1.1.0 installed; to keep the window, install [Solwind-quickshell](https://github.com/Solwind-app/Solwind-quickshell) after it.

**Uninstall:** run `systemctl --user disable solwind.service`, `solwind quit`, `sudo systemctl disable --now solwind-helper.socket` (if you enabled it) and `sudo make uninstall`. It removes the keyboard permission and asks whether to delete your settings and plugins; the answer is no unless you say yes. `/etc/solwind` (the fan helper's list and plugins) stays: `sudo rm -r /etc/solwind` removes it.

**Packaging:** `make DESTDIR=/package/root PREFIX=/usr install`.

## Security

- **Plugins** come from [Solwind-plugins](https://github.com/Solwind-app/Solwind-plugins). The catalog pins each one to an exact commit.
  - A plugin is a JSON file: it names a driver's files, nothing in it is ever run.
  - A plugin file someone else could change isn't loaded.
  - Every plugin gets in through a pull request that a maintainer approves.
  - A catalog newer than the one that came with Solwind is used only if it is signed with a key in `catalog-signers`. The key isn't on GitHub, so the GitHub account alone isn't enough to give you other plugins ([how it works](docs/PLUGINS.md#how-a-plugin-gets-to-you)).
  - The Solwind you install with git is as trustworthy as the Solwind-app GitHub organization.
- **Fans** of a kernel driver are written only by `solwind-helper` ([docs/HELPER.md](docs/HELPER.md)); NBFC writes through its own service.
  - It writes only through root-owned plugin files, for a user you allowed, one program at a time.
  - It never writes below a plugin's lowest speed, and runs the fans at 100% at 95 °C.
- **The keyboard permission** is a udev rule for your user only. `solwind kbd deny` (or **Remove permission** in the window) undoes it.
- **Passwords:** NBFC actions and `solwind helper` commands ask for your password every time. Solwind never sees it.
- **Other projects' files:** Solwind never edits NBFC's config files, and never reads or edits your desktop's.

## Reporting a problem

Run `solwind report` (or **Create report** in the window's Settings) and attach the file to a [GitHub issue](https://github.com/Solwind-app/Solwind/issues).

- It has versions, your laptop model (no serial numbers), what Solwind detected and recent logs.
- Your user and computer names are replaced, and nothing is sent anywhere.
- It covers this boot only, so make it before rebooting.

## Building and testing

```sh
cmake -S backend -B build -DSOLWIND_PLUGINS_DIR=../Solwind-plugins    # with Solwind-plugins cloned next to it
cmake --build build && ctest --test-dir build
```

The code is laid out like this:

- `backend/`: solwindd, `solwind-helper` and `solwind-plugin` (C++/Qt).
- `backend/src/fan/` and `backend/src/core/`: what the plugins' JSON files can say, NBFC and OpenRGB.
- `backend/translations.js`: the Turkish texts of solwindd, `solwind-plugin` and the plugins.
- `bin/solwind`: the terminal commands.

To run from the cloned folder, run `make`, then `./bin/solwind start`; quit the installed copy first.

## Thanks

Solwind only asks; these projects do the hard part of talking to the hardware:

- [NBFC-Linux](https://github.com/nbfc-linux/nbfc-linux), and everyone who made laptop configs for it.
- [hp-wmi-fan-and-backlight-control](https://github.com/TUXOV/hp-wmi-fan-and-backlight-control) by TUXOV, and the developers of the kernel's `hp-wmi` driver.
- [msi-ec](https://github.com/MControlSuite/msi-ec) by BeardOverflow and its contributors.
- [OpenRGB](https://openrgb.org).

And [Qt](https://www.qt.io).

## License

Copyright (C) 2026 Kerim Özgür Tükenmez

Solwind is free software under the **GNU General Public License version 3**, without any warranty; see [`LICENSE`](LICENSE).

Qt (LGPL-3.0), NBFC-Linux (GPL-3.0), OpenRGB, msi-ec and the HP module are separate and not included.

Solwind is an independent project, not made or supported by the developers of any project named here, or by any laptop maker.
