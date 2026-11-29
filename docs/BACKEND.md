# Using Solwind's backend in your own program

Solwind is two things: **solwindd**, a background service that drives a laptop's fans and keyboard light, and a window
that shows it (Quickshell / Caelestia). The window is only one client. Anything solwindd does can be done by your
program too, over D-Bus: a bar widget, a settings app, a script, another fan app that wants Solwind's plugins and
safety rules instead of writing its own.

This guide is the "how"; [DBUS.md](DBUS.md) is the reference of every property, method and signal, and
[PLUGINS.md](PLUGINS.md) is about adding support for a laptop.

## What runs where

```
your program ──┐
Solwind window ─┼── D-Bus (session bus, solwind.Daemon) ──> solwindd ──> fan plugin ──> solwind-helper (root) ──> /sys
solwind command ┘                                            │            │             (or NBFC's own service)
                                                             │            keyboard plugins ──> /sys/class/leds, OpenRGB
                                                             └ the safety limit, handing the fans back, settings
```

- **solwindd** runs as your user (never as root), one copy per user: the D-Bus name `solwind.Daemon` is the lock.
  It is a systemd user service (`solwind.service`).
- **Plugins** know a laptop's drivers: which files to read and write. solwindd loads them at start; one fan plugin
  drives the fans, every keyboard plugin may offer a light. Without a plugin solwindd only reads the sensors.
- **The rules stay in solwindd**, whatever a client sends: the safety limit (every fan with a Fixed or Curve setting
  runs at 100% above it, and also when no temperature can be read for 15 seconds), a lowest speed per plugin, checking
  that a speed took, and handing the fans back to the firmware when it quits or crashes.
- **solwind-helper** ([HELPER.md](HELPER.md)) is the only process that writes fan files: a small root service on a
  unix socket. It takes speeds from one allowed program at a time, through root-owned JSON plugins, and keeps its
  own rules (the plugin's lower limit, the fans back to automatic when that program goes or stops pinging, 100% at
  95 °C). Your program never talks to it: solwindd does.
- **Settings** (`~/.config/solwind/settings.json`) belong to solwindd. Read and change them through D-Bus; don't edit
  the file while it runs (it would write its own copy over yours).

## Installing only the backend

```sh
git clone https://github.com/kerimozgurtukenmez/Solwind && cd Solwind
make                      # needs CMake and Qt 6 (base); without sudo
sudo make install         # /usr/local; the window's files come along but need nothing unless you open the window
solwind plugins           # which plugins fit this laptop
solwind plugin install <name>
# fans written through the fan helper (once): see HELPER.md
sudo systemctl enable --now solwind-helper.socket
solwind helper allow
solwind helper install <Brand/name or file.plugin.json>
```

Quickshell and Caelestia are only needed for the window; `make install` says so if they are missing and goes on.

Start and stop:

```sh
solwind start                                   # the service alone, no window
systemctl --user enable --now solwind.service   # or: start it at every login
solwind quit                                    # quits; the fans go back to automatic first
solwind restart                                 # after installing or changing a plugin
solwind log -f                                  # its log
```

## Is it there?

solwindd isn't D-Bus activated: calling it while it doesn't run gives `org.freedesktop.DBus.Error.ServiceUnknown`.
Watch the name instead of polling for it:

```sh
busctl --user status solwind.Daemon >/dev/null 2>&1 && echo running
```

In code, watch `NameOwnerChanged` for `solwind.Daemon` (Gio's `bus_watch_name`, Qt's `QDBusServiceWatcher`); when it
appears, read what you need once and follow `PropertiesChanged` from then on. Read `ApiVersion` on `/solwind` to know
what it offers: a solwindd without that property is API 1 (Solwind 1.0.0). The "Versions" table in DBUS.md lists
what came in which version, so you can check for a feature instead of a Solwind version.

## First calls

> **Sensors are read only while someone needs them.** A client that shows temperatures calls `Watch("fans")` on
> `/solwind` first (`busctl --user call solwind.Daemon /solwind solwind.Daemon Watch s fans`); otherwise `Cpu`, `Gpu`
> and `Readings` stay where they were. It is forgotten by itself when your program's D-Bus connection closes.

```sh
# read
busctl --user get-property solwind.Daemon /solwind solwind.Daemon Version
busctl --user get-property --json=pretty solwind.Daemon /solwind/Fans solwind.Fans Fans
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans StatusText
# follow every change of the fans
busctl --user monitor --match "type=signal,sender=solwind.Daemon,path=/solwind/Fans"
# change
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetFan 'ia{sv}' 0 2 mode i 1 fixed d 0.4   # fan 0 at 40%
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetFan 'ia{sv}' 0 1 mode i 0               # back to auto
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans ApplyProfile sb quiet false
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetBoost x 15                              # max fan, 15 min
busctl --user call solwind.Daemon /solwind/Keyboard solwind.Keyboard SetColor s "#ff8800"
```

Working examples, all of them only read (they were run against a real solwindd):

- [`examples/watch_fans.py`](examples/watch_fans.py): Python with PyGObject's Gio (no extra package on most
  desktops). Waits for solwindd, prints the fans and every change, and the `HandedBack` signal.
- [`examples/qt-client/`](examples/qt-client/): C++ with QtDBus (CMake). Reading `aa{sv}` properties through
  `org.freedesktop.DBus.Properties.Get` and following `PropertiesChanged`.
- [`examples/fans.qml`](examples/fans.qml): QML with Solwind's own QML module (installed in
  `<prefix>/lib/solwind/qml`): `import Solwind`, then `Solwind.fans.Fans`, `Solwind.sensors.Cpu`, bindable, and
  `Solwind.call("fans", "SetBoost", "x", [15])`. It follows solwindd coming and going by itself.

`docs/dbus/*.xml` is the introspection XML of every interface, for code generators (`gdbus-codegen`,
`qdbusxml2cpp` and the like). A test keeps it equal to what solwindd really offers.

## The things a client works with

**Fans** (`/solwind/Fans`). `Fans` lists them with `current` and `target` speed (%), `temp`, `rpm` and `auto` (the
firmware decides the speed). Each fan has a setting (`FanSettings`): mode 0 Auto, 1 Fixed (`fixed` 0–1), 2 Curve
(`curve`: points of whole °C → %, with `smooth`, `src` cpu/gpu/max and `hyst`). `SetFan` changes one fan;
`SetGlobal` with `SetGlobalOn(true)` gives every fan the same setting. Settings are saved per `ConfigId` (the laptop /
NBFC config the fans belong to) and restored when solwindd starts; `Restored` is true once that happened, and changes
are refused before it (`Fans not read yet`).

**Profiles**: `ApplyProfile` takes a built-in (`auto`, `quiet`, `balanced`, `performance`) or a profile the user saved
(`SaveProfile`). `ActiveProfile` is `""` when the settings were changed by hand since.

**Max fan**: `SetBoost` (minutes; < 0 until turned off; 0 off); `BoostUntil` says how long. `BoostBlocked` says why it
can't be turned on now.

**Safety limit**: `Safety` (°C, 70–95, default 90), `SetSafety`; `SafetyHeld` lists the fans it holds at 100% now.
A client can't turn it off.

**What a fan plugin can do**: `Plugin` is its id (`""` = none installed: every change is refused, with that reason).
`Trust` says whether it writes at all: `writeTested` and `testing` (an untested plugin the user tries on this laptop,
`solwind helper test`) write; `untested` and `readOnly` only read, and a change is refused, saying so.
`CanSetSpeeds` false means only Auto and max fan (no Fixed, Curve or profiles). `ReadOnly` / `Running` say whether it
takes speeds now; when a change is refused, the error message says why in the user's language (for example the
missing write permission and the command that gives it).

**Why it can't write, and what to offer**: `WriteBlocked` (a{sv}, API 2) says it before the user tries anything:
`code` (`""` = it can; `untested`, `service-stopped`, `helper-not-allowed`, `nbfc-runs`, ...: the list is in
[DBUS.md](DBUS.md)), `reason` (in the user's language), `command` (what the user can run, e.g. `solwind helper
allow`) and `action` (a method you may call yourself, e.g. `StartService`). Show `reason`, offer the `command` or a
button for the `action`, and follow its `PropertiesChanged`: it changes as soon as the cause goes. A code you don't
know: treat it as read-only.

**Adding a laptop from your window**: `ProbePlugins` on `/solwind` gives the drafts `solwind plugin probe` makes
(the JSON text, what was read, what the user must check). Show them, let the user fill in what must be checked (for
fans the lowest speed), save the file and offer `solwind helper install <file>` and `solwind helper test <Brand>/<name>`
(they ask for the password). [PLUGINS.md](PLUGINS.md) explains the fields.

**The firmware taking the fans back**: some laptops reload their own fan curve on their own, for example when the power
profile changes. A plugin that knows this sends `HandedBack(fan, reason)`: solwindd sets those fans to Auto (saved)
instead of fighting the firmware, and shows a notification. Update what your program shows; don't set the speed
again by yourself.

**Sensors** (`/solwind/Sensors`): CPU, GPU and iGPU temperatures and usage. solwindd reads them only while someone
needs them: a client that shows them calls `Watch("fans")` on `/solwind` (and `Unwatch` when it stops); while Solwind
drives fans or notifications are on, they are read anyway. `Watch("window")` asks for faster readings while a window is
open. Both are forgotten by themselves when your program's D-Bus connection closes.

**Keyboard light** (`/solwind/Keyboard`): `Available` and `Backend` say whether a plugin drives a light; `Rgb`,
`HasBrightness` what it can do; `SetColor`, `SetBrightness`, `SetEffect` (`static`, `breathing`, `cycle`) change it.
`Writable` false means the user hasn't given the write permission yet (`GrantPermission` asks for the admin password
through polkit; `NoPermissionText` explains it).

**Texts**: properties and methods ending in `Text` (`StatusText`, `ProfileList`, `InfoText`, ...) are ready-made texts
in the user's language, for showing as they are. Don't parse them: the same facts are in the other properties.

## Rules of the road

- **Don't poll.** Read once, then follow `PropertiesChanged` (it carries the new values). `Sampled` on
  `/solwind/Fans` sends a graph sample after every reading; `History` gives the last 10 minutes.
- **There is one state for everybody.** The window, the `solwind` command and your program change the same fans; the
  last change wins and every client sees it. If your program has its own fan logic, use Fixed settings from it, or
  leave the fans to solwindd's curves: two programs writing speeds in turns makes the fans jump.
- **Check the answer.** `solwind.Error.Usage` is a wrong argument (show the message, it says which);
  `solwind.Error.Failed` is "not now" (no plugin, no permission, not read yet, quitting). Messages are in the user's
  language (`Language`).
- **Unknown numbers are NaN** (a sleeping GPU's temperature, a fan without an RPM reading).
- **Don't stop solwindd to take the fans over.** Two fan programs at once is the one thing that can really hurt a
  laptop. If yours must drive the fans directly, call `Quit` (the fans go back to the firmware first) and say so to
  the user; better, make it a plugin ([PLUGINS.md](PLUGINS.md)) and keep solwindd's safety rules.

## When something doesn't work

- `solwind status`, `solwind kbd info`: what solwindd sees.
- `busctl --user get-property --json=pretty solwind.Daemon /solwind solwind.Daemon PluginFailures`: plugin files it
  didn't load, and why (built for another Solwind: `solwind plugin update`; others could change the file; a JSON plugin
  with a mistake: the message names the field).
- `solwind log` and `solwind report` (a text file with everything useful for a bug report; nothing is sent anywhere).

## Stability

`ApiVersion` goes up with every change to the interface, and the interface only grows: what a version has stays, with
the same meaning. The "Versions" table in [DBUS.md](DBUS.md) lists the changes.
