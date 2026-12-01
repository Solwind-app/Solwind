# Writing your own Solwind client

solwindd is Solwind's background service: it drives a laptop's fans and keyboard light. It has no UI of its own;
everything happens over D-Bus. Solwind's window ([Solwind-quickshell](https://github.com/Solwind-app/Solwind-quickshell),
a separate app), the `solwind` command and your program are all clients of the same interface, with the same rights. This page is how to write one; [DBUS.md](DBUS.md) lists every property, method
and signal.

```
your UI / script ─┐
Solwind's window ─┼─ session D-Bus, solwind.Daemon ─> solwindd ─> fan plugin ─> solwind-helper (root) ─> /sys
solwind command ──┘                                     │          (or NBFC's own service)
                                                        └─ keyboard plugins ─> /sys/class/leds, OpenRGB
```

- **solwindd** runs as the user, one per user, as the systemd user service `solwind.service`.
- **Plugins** know a laptop's drivers. Without one solwindd only reads the sensors ([PLUGINS.md](PLUGINS.md)).
- **Safety stays in solwindd**, whatever a client sends: the safety limit, a lowest speed per plugin, checking that a
  speed took, handing the fans back when it quits or crashes. Fans of JSON plugins are written by the root fan helper
  ([HELPER.md](HELPER.md)), NBFC's by NBFC's service. A client can't turn any of that off.
- **Settings** (`~/.config/solwind/settings.json`) are solwindd's. Change them over D-Bus, not in the file.

## Install the backend

```sh
git clone https://github.com/Solwind-app/Solwind && cd Solwind
make && sudo make install        # Qt 6 base and CMake
solwind plugins                  # which plugins fit this laptop
solwind plugin install <name>
solwind start                    # or at every login: systemctl --user enable --now solwind.service
```

A fan plugin that writes through the fan helper needs a one-time setup: see [HELPER.md](HELPER.md).

## Connect

1. **Wait for the name.** solwindd isn't D-Bus activated: if it doesn't run, calls fail with `ServiceUnknown`.
   Watch `NameOwnerChanged` for `solwind.Daemon` (Qt `QDBusServiceWatcher`, Gio `bus_watch_name`). If it isn't
   there, tell the user to run `solwind start`.
2. **Check the version.** Read `ApiVersion` on `/solwind` (missing = 1). Check for the feature you need in the
   "Versions" table of DBUS.md, not for a Solwind version.
3. **Say what you show.** Call `Watch("fans")` on `/solwind` while you show temperatures; otherwise the sensors may
   not be read (they are while Solwind drives fans or notifications are on). `Watch("window")` asks for faster readings while your window is open. Both end by themselves when your
   connection closes.
4. **Read once, then follow** `PropertiesChanged` (it carries the new values). Don't poll.

Examples that do all of this (they only read):

| | |
|---|---|
| [`examples/watch_fans.py`](examples/watch_fans.py) | Python, PyGObject's Gio |
| [`examples/qt-client/`](examples/qt-client/) | C++ with QtDBus (CMake) |
| [`examples/fans.qml`](examples/fans.qml) | QML with Solwind's QML module (`import Solwind`, installed in `<prefix>/lib/solwind/qml`): every object as bindable properties, `Solwind.call(...)` for methods, follows solwindd coming and going by itself |

A whole window built on that QML module: [Solwind-quickshell](https://github.com/Solwind-app/Solwind-quickshell).

[`dbus/*.xml`](dbus/) is the introspection XML for code generators (`qdbusxml2cpp`, `gdbus-codegen` and the like).
A test keeps it equal to what solwindd offers.

From a shell:

```sh
busctl --user get-property --json=pretty solwind.Daemon /solwind/Fans solwind.Fans Fans
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetFan 'ia{sv}' 0 2 mode i 1 fixed d 0.4   # fan 0 at 40%
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetFan 'ia{sv}' 0 1 mode i 0               # back to Auto
busctl --user call solwind.Daemon /solwind/Keyboard solwind.Keyboard SetColor s "#ff8800"
busctl --user monitor --match "type=signal,sender=solwind.Daemon"
```

## Building the pages

What a full UI shows, and where it comes from. Everything not listed here is in [DBUS.md](DBUS.md).

### Fans (`/solwind/Fans`)

| Show | From |
|---|---|
| each fan: speed %, RPM, automatic or driven | `Fans` (`id`, `name`, `current`, `target`, `rpm`, `auto`, `temp`) |
| does the plugin write at all | `Trust`: `writeTested` or `testing` write; `untested`, `readOnly` only read |
| what a Curve follows now | `Fans` `follows`: show it when it isn't the source the user chose (a `gpu` curve says `cpu` while the GPU can't be read). Max fan and `SafetyHeld` override the curve |
| a fan on Auto that isn't free | `Fans` `linked`: on automatic, but it runs at the highest speed asked of the other fans (one mode for every fan). Show "runs with the other fans", not plain "Auto" |
| temperatures | `Cpu`, `Gpu`, `Readings` on `/solwind/Sensors` |
| each fan's setting: Auto / Fixed % / Curve | `FanSettings` (same order as `Fans`); change with `SetFanById(id, setting)` (the format is under *A fan setting* in DBUS.md) |
| one setting for every fan | `Global`, `GlobalOn`; `SetGlobal`, `SetGlobalOn` |
| profiles | `Profiles`, `ActiveProfile` (`""`: changed by hand); `ApplyProfile` (built-in `auto`, `quiet`, `balanced`, `performance`, or a saved one), `SaveProfile`, `RemoveProfile` |
| max fan | `BoostUntil`, `BoostBlocked`; `SetBoost(minutes)` (< 0 until turned off, 0 off) |
| safety limit | `Safety`, `SafetyHeld`; `SetSafety(70–95)` |
| a 10 minute graph | `History` once, then the `Sampled` signal |
| **why nothing can be changed, and the fix** | `WriteBlocked` (below) |

**Hide what the plugin can't do.** `Plugin` `""`: no fan plugin; offer `solwind plugin probe` or the catalog.
`CanSetSpeeds` false: only Auto and max fan (no Fixed, Curve or profiles). `HasService` true: NBFC's service and
configs (start / stop, config list) apply; otherwise leave that part out.

**`WriteBlocked`** tells you before the user tries anything why the fans can't be changed: `code` (`""` = they can),
`reason` (a sentence in the user's language), `command` (for the user to run in a terminal, it may ask for a password)
and `action` (a method you may call yourself, e.g. `StartService`). Show `reason`; offer the `command` to copy or a
button for the `action`. It changes as soon as the cause goes. Treat a code you don't know as read-only.

**`HandedBack(fan, reason)`**: the firmware took fans back on purpose (some laptops do on a power profile change).
solwindd has already set them to Auto; update your view, don't set the speed again.

### Keyboard (`/solwind/Keyboard`)

| Show | From |
|---|---|
| is there a light | `Available`, `Ready`, `Backend`, `Name` |
| colour | `Rgb`; `Color`; `SetColor("#rrggbb")` (or `SetColorF(r, g, b)` for a live colour picker) |
| brightness | `HasBrightness`, `Brightness`, `MaxBrightness`; `SetBrightness(%)` |
| effects | `EffectsAllowed`; `Effect`, `Speed`, `Colors`; `SetEffect("static" / "breathing" / "cycle")`, `SetSpeed`, `SetColors` |
| permission | `Writable` false: show `NoPermissionText` and a button for `GrantPermission` (polkit asks for the password) |
| no plugin for the light found | `Notes` contains `no-plugin`; `NoteTexts` says which light |

### Settings and plugins (`/solwind`)

`Language` / `SetLanguage`, `NotifyEnabled` / `SetNotify`, `Plugins` (loaded), `PluginFailures` (not loaded, and why),
`Quit`.

**Adding a laptop from your UI:** `ProbePlugins` returns the drafts `solwind plugin probe` makes: the JSON text, what
was read, what the user must check. Show them, let the user fill in what must be checked (for fans the lowest speed),
save the file and offer `solwind helper install <file>` and `solwind helper test <Brand>/<name>`.

## Rules

- **Texts are ready to show.** Everything ending in `Text`, `reason` and error messages are in the user's language
  (`Language`). Show them; don't parse them: the same facts are in the other properties.
- **Unknown numbers are NaN** (a sleeping GPU, a fan without an RPM reading).
- **Check every answer.** `solwind.Error.Usage`: a wrong argument (the message says which). `solwind.Error.Failed`: not
  now (no plugin, no permission, not read yet, quitting). Fan settings and profiles are refused until `Restored` is true.
- **Know a fan by its `id`**, not by its place: keep your own per-fan state (a chart, a name the user gave) under
  `ConfigId` + `id`, and change a fan with `SetFanById`. The id says the same fan even if the driver comes back as
  another hwmon number.
- **One state for everybody.** The window, the command and your program change the same fans, and every client sees
  every change. Two programs writing speeds in turns make the fans jump: if you have your own fan logic, send Fixed
  settings, or leave the fans to solwindd's curves.
- **Never drive the fans next to solwindd.** If your program must write them itself, call `Quit` first (the fans go
  back to the firmware) and tell the user. Better: make it a plugin and keep solwindd's safety rules.
- **Anyone of the same user may call** (the session bus has no other check); the limits above hold for everyone.

## When something doesn't work

`solwind status`, `solwind kbd info`, `PluginFailures`, `solwind log -f`, `solwind report` (a text file for a bug
report; nothing is sent anywhere).

## Stability

From API 2 on, the interface only grows: what an `ApiVersion` has stays, with the same meaning. A change that can't keep
that becomes a new interface next to the old one. API 2 itself changed three things for safety that a Solwind 1.0.0
client can notice; [DBUS.md](DBUS.md) "Versions" lists them and every addition.
