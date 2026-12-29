# Writing your own UI for Solwind

solwindd is Solwind's background service: it drives a laptop's fans and keyboard light. It has no UI of its own.
Solwind's window ([Solwind-quickshell](https://github.com/Solwind-app/Solwind-quickshell), a separate app), the `solwind`
command and your UI are all its clients, with the same rights.

**A UI only shows and asks.** solwindd reads the sensors, runs the curves, keeps the settings, checks every value, paces
the writes and says why something can't be done. If you find yourself working something out that solwindd should know,
that is a bug in Solwind: please report it.

## Pick a way in

| Your UI | Use |
|---|---|
| a Quickshell config, or anything that can start a process (AGS, Eww, Waybar, a script) | [`solwind watch`](#quickshell-one-file-to-copy): JSON lines, nothing to link or import |
| QML where you can set the import path (a Qt app, your own Quickshell window) | the [QML module](#the-qml-module), `import Solwind` |
| any language with D-Bus | the [D-Bus interface](#d-bus-directly) itself, [DBUS.md](DBUS.md) |

All three give the same objects, properties and methods under the same names, so [Building the pages](#building-the-pages)
below is for all of them, and [DBUS.md](DBUS.md) is the reference for all of them:

| Object | D-Bus | |
|---|---|---|
| `fans` | `/solwind/Fans` | the fans, their settings, profiles, max fan, the safety limit |
| `sensors` | `/solwind/Sensors` | temperatures |
| `keyboard` | `/solwind/Keyboard` | the keyboard light |
| `daemon` | `/solwind` | version, language, notifications, plugins, quit |

## Quickshell: one file to copy

Copy [`examples/quickshell/Solwind.qml`](examples/quickshell/Solwind.qml) into your config (an installed Solwind has it in
`/usr/local/share/solwind/docs/examples/quickshell/`). It is a singleton that needs only the `solwind`
command (1.2.0 or newer): no import path, and your config loads the same on a computer without Solwind.

```qml
Text { text: Solwind.connected ? "CPU " + Solwind.show(Solwind.sensors.Cpu, " °C") : Solwind.fans.WriteBlocked.reason }

Button { text: "Quiet"; onClicked: Solwind.send("fans.ApplyProfile", ["quiet", false]) }
```

[`examples/quickshell/shell.qml`](examples/quickshell/shell.qml) is a whole panel on it: fans with sliders, profiles, max
fan, keyboard colours, a graph, and every reason why something can't be changed. Try it:
`qs -p docs/examples/quickshell`. [`HeldSlider.qml`](examples/quickshell/HeldSlider.qml) next to it is a slider that
doesn't jump, to copy too.

| | |
|---|---|
| `connected` | solwindd runs, and everything below is its state |
| `installed` | false: no `solwind` command, or one that is too old. `fans.WriteBlocked` says which (`code` `not-installed` / `too-old`; `stopped`: `solwind watch` ended and starts again in 3 s). These few reasons are in English, in the file: translate them there. There is no command to offer; Solwind's page is https://github.com/Solwind-app/Solwind |
| `lookAgain()` | after an install: it is looked for by itself only every 5 minutes |
| `fans`, `sensors`, `keyboard`, `daemon` | the objects, with the property names of DBUS.md |
| `history` | the graph: `[{ t, cpu, gpu, fan }]`, the last 10 minutes |
| `send("fans.SetBoost", [15], r => ...)` | calls a method. The callback is optional and always comes (after 30 s at the latest): `r` is `{ ok, value, error }`, and the state already has the change then |
| `refused(call, error)` | a `send` without a callback that solwindd refused; `error` is ready to show |
| `show(number, unit)` | a rounded number, `–` if it isn't known |
| `pageOpen` | set it to true while your page is on screen: faster readings |

### What `solwind watch` says

For another toolkit, read it yourself. `solwind watch [fans] [sensors] [keyboard] [daemon] [history]` (without names: all
but `history`) writes one JSON object a line:

```
{"connected":true,"fans":{"Fans":[...],"WriteBlocked":{...},...},"sensors":{...},...}      first: every object asked for
{"connected":true,"sensors":{...}}                                                      then: the ones that changed, whole
{"connected":false,"fans":{"Fans":[],"WriteBlocked":{"code":"not-running",...},...},...}   solwindd stopped
```

Write a line to its standard input to call a method (`#0` here is the fan's `id`, taken from `Fans`):

```
{"call": "fans.ChangeFan", "args": ["#0", {"mode": 1, "fixed": 0.4}], "id": 7}
{"answer":7,"ok":true}                              the change is in a line before this one
{"answer":7,"ok":false,"error":"no fan #9","errorName":"solwind.Error.Usage","code":""}
{"answer":8,"ok":false,"error":"NBFC is in read-only mode, ...","errorName":"solwind.Error.Failed","code":"service-read-only"}
```

`code` says why a change was refused (`solwind.Error.Failed`), for your program to act on: DBUS.md "Errors".

It never ends by itself: it also waits for a solwindd that isn't running yet, and follows it when it comes back (a
`daemon.Watch` you sent is kept). It ends when nobody reads its output any more. A number that isn't known is `null`;
where a whole number is needed, 14.6 is taken as 15.

## The QML module

`import Solwind` gives the same as bindable properties, without a process in between. It is installed in
`<prefix>/lib/solwind/qml` (`/usr/local/lib/solwind/qml`), which has to be on the QML import path:

- Quickshell: `//@ pragma Env QML_IMPORT_PATH=/usr/local/lib/solwind/qml` at the top of `shell.qml`.
- Anything else: the environment variable `QML_IMPORT_PATH`, or `QQmlEngine::addImportPath`.

A file that imports a module that isn't there doesn't load. If your config must also run without Solwind, put the
`import Solwind` into a file of its own behind a `Loader` (its `status` is `Loader.Error` then), or use the file above.

| | |
|---|---|
| `Solwind.connected` | solwindd runs and all of its state is here |
| `Solwind.fans`, `.sensors`, `.keyboard`, `.daemon` | the objects: `Solwind.fans.Fans[0].current` |
| `Solwind.history` | the graph, as above |
| `Solwind.send(object, method, args, back)` | `Solwind.send("fans", "SetBoost", [15])`. Plain JavaScript values, the module knows the D-Bus types. It never waits. `back` (optional) gets `{ ok, value, values, error, errorName, code }` |
| `Solwind.refused(method, error, code)` | a `send` without `back` that was refused |
| `Solwind.watch("fans", true)` | see [Say what you show](#say-what-you-show); kept when solwindd restarts |

Every property is there from the start and after solwindd stopped, with an empty value (`[]`, `""`, `0`, `false`, `NaN`)
and never an old one, and `WriteBlocked` says that Solwind isn't running. So no binding needs a "is it there yet".

(`call` and `callLater` with a D-Bus signature, from Solwind 1.1.0, still work; `call` makes the UI wait for the answer.)

[`examples/fans.qml`](examples/fans.qml) is the smallest one. [Solwind-quickshell](https://github.com/Solwind-app/Solwind-quickshell)
is a whole window on the module.

## D-Bus directly

1. **Wait for the name** `solwind.Daemon` on the session bus. solwindd isn't D-Bus activated: if it doesn't run, calls
   fail with `ServiceUnknown`. Watch `NameOwnerChanged` (Qt `QDBusServiceWatcher`, Gio `bus_watch_name`); if it isn't
   there, tell the user to run `solwind start`.
2. **Check the version:** `ApiVersion` on `/solwind` (missing = 1). The "Versions" table of DBUS.md says what came when.
3. **Say what you show** (below).
4. **Read once, then follow** `PropertiesChanged`: it carries the new values. Don't poll.
5. **A refused call** is `solwind.Error.Failed` with a text to show. If your program must know why, call `LastRefusal`
   on `/solwind` on the same connection: DBUS.md "Errors" has the codes and a few lines of Python.

[`examples/watch_fans.py`](examples/watch_fans.py) (Python, PyGObject) and [`examples/qt-client/`](examples/qt-client/)
(C++, QtDBus) do all of this. [`dbus/*.xml`](dbus/) is the introspection XML for code generators. From a shell:

```sh
busctl --user get-property --json=pretty solwind.Daemon /solwind/Fans solwind.Fans Fans
# '#0': the fan's id as Fans has it (a JSON fan plugin's look like json:HP/hp-wmi-fan:platform/hp-wmi:pwm1)
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans ChangeFan 'sa{sv}' '#0' 2 mode i 1 fixed d 0.4
busctl --user monitor --match "type=signal,sender=solwind.Daemon"
```

## Say what you show

The sensors are read while somebody shows them. Call `Watch("fans")` on `/solwind` while you show temperatures or fans,
and `Watch("window")` while a page is open (faster readings); `Unwatch` when it closes. Both end by themselves with your
connection. `solwind watch` asks for `fans` itself. While nobody asked, the temperatures may be unknown or old (Solwind
reads them for itself only while it drives fans or notifications are on).

## Building the pages

### Can it be changed?

One look for the fans, `fans.WriteBlocked`, and one for the light, `keyboard.WriteBlocked`:

- `code`: `""` = yes. Else a word for each reason, listed in DBUS.md; treat one you don't know as "no".
- `reason`: why not, in the user's language. Show it.
- `command`: what the user can run in a terminal to fix it. Offer it to copy.
- `action`: a method of the same object you may call for them instead, e.g. from a button "Fix it": `StartService`,
  `SetReadOnly` (with `false`), `GrantPermission`. None but `SetReadOnly` takes an argument. The system asks for the
  password in its own window.

It covers everything from "Solwind isn't running" to a missing permission, and changes as soon as the cause goes. Max fan
has its own, `BoostBlocked` (a text, `""` = it can be turned on; turning it off always works).

Once `connected`, two more things can be missing: `CanSetSpeeds` false means the driver only knows automatic and max fan
(hide speeds, curves and profiles), and `HasService` false means there is no NBFC (hide its service and configs).

### A fan

Everything about a fan is in its entry of `fans.Fans`:

| Show | From |
|---|---|
| its name and speed | `name`, `current` (%), `rpm` (unknown if the driver gives none) |
| what it does | `state`: `auto`, `linked` (runs with the other fans), `fixed`, `curve`, `boost` (max fan), `safety` (too hot: 100 %) |
| the mode buttons, the slider, the curve | `setting`: `mode` 0 auto / 1 fixed / 2 curve, `fixed` 0–1, `curve` `[{ t, s }]` (°C, %), `smooth`, `src`, `hyst` |
| the marker on the curve | `followsTemp` (°C) |
| the slider's lower end | `min` (%) |

To change something, send only that. The rest stays as it is:

```js
Solwind.send("fans", "ChangeFan", [fan.id, { mode: 1, fixed: 0.4 }])     // 40 %
Solwind.send("fans", "ChangeFan", [fan.id, { mode: 2 }])                 // back to its curve
Solwind.send("fans", "ChangeAllFans", [{ mode: 0 }])                     // every fan
```

It works the same whatever ruled the fan before (a profile, the setting for all fans): this fan runs by the new setting,
the others keep what they had. If the driver has one mode for all of its fans, the others can't stay on automatic next to
a driven one; they say `linked` then.

**Lists that keep their items.** `Fans` is a new list with every reading. Give a `Repeater` the number, not the list
(`model: Solwind.fans.Fans.length`), and look the fan up by its index: otherwise every reading makes all items again, and
a slider disappears under the finger.

**A slider.** Send every step: solwindd takes them all, gives the fans the newest one every 250 ms and saves the last
one, so you need no timer for that. But answers to older steps still come in while you drag, so the slider must show the
finger, not the state, while it is held and a moment longer. [`HeldSlider.qml`](examples/quickshell/HeldSlider.qml) does
that for Qt Quick Controls:

```qml
HeldSlider {
    from: fan.min / 100
    setting: fan.setting.fixed ?? 0          // a binding that stays
    onMoved: Solwind.send("fans", "ChangeFan", [fan.id, { mode: 1, fixed: value }])
}
```

**A curve editor.** Draw `setting.curve`; when a point moves, send the whole new list. solwindd refuses a list that can't
be a curve (2–12 points, whole °C from 30 to 100 that rise, whole % from 0 to 100), so keep a moved point between its
neighbours. The marker is `followsTemp`; `follows` says which temperature that is right now (`cpu` for a `gpu` curve
while the GPU sleeps). `setting` has all of its fields in every mode, also the curve of a fan on Auto.

### Profiles, max fan, the safety limit

- **Profiles:** `Profiles` (`name`, `label` in the user's language, `builtin`, `icon`: a Material Symbols name). Built in
  are `auto`, `quiet`, `balanced` and `performance`. `ActiveProfile` is `""` with own settings, also after a fan was
  changed on top of a profile. `ApplyProfile(name, false)`, `SaveProfile(name)` (the current settings),
  `RemoveProfile(name)`.
- **Max fan:** `BoostUntil` is 0 (off), -1 (until turned off) or the end in ms since 1970, and goes to 0 by itself when
  the time is up. `SetBoost(minutes)`: negative = until turned off, 0 = off.
- **Safety limit:** `Safety` (°C), `SetSafety(70–95)`. Above it, fans that Solwind drives go to 100 %.
- **The graph:** one sample per reading, every 2 to 5 s, the oldest 10 minutes ago. It starts empty with solwindd. A
  bigger gap means nothing was read (the laptop slept): draw no line over it.
- **All fans together:** `GlobalOn` and `Global` are the setting for every fan (the built-in profiles use it).
  `ChangeAllFans` turns it on, `SetGlobalOn(false)` gives each fan its own setting back. You only need this if you want
  such a switch.

**`HandedBack(fan, reason)`** (a D-Bus signal): the laptop's firmware took fans back on purpose. solwindd has already set
them to Auto and told the user; there is nothing to do.

### The keyboard

| Show | From |
|---|---|
| is there a light, and can it be changed | `WriteBlocked` (`no-light`, `no-plugin`, `no-permission`, ...) |
| what it can do | `Rgb`, `HasBrightness`, `EffectsAllowed` |
| colour | `Color` (not the light's while `ColorKnown` is `false`); `SetColor("#rrggbb")`, or `SetColorF(r, g, b)` (0–1) for a colour wheel. While `Effect` is `cycle`, or `Source` isn't `single`, the light doesn't show it (it is kept): offer `SetEffect("static")` next to it |
| a color per zone | where `ZoneNames` isn't empty: one swatch per entry, in that order, with `ZoneColors` (empty: all are `Color`); `SetZoneColors([...])` takes all of them at once ([DBUS.md](DBUS.md#zones-api-6)) |
| brightness | `BrightnessPercent`; `SetBrightness(percent)` |
| effects | `Effect`, `Speed`, `Source`, `Colors`; `SetEffect("static" / "breathing" / "cycle")`, `SetSpeed`, `SetSource`, `SetColors` |
| colors of the desktop's theme | give them with `SetThemeColors` when they change ([THEMES.md](THEMES.md)); `SetSource("theme")` uses them, `ThemeColors` shows them |
| allow it (`no-permission`) | the action `GrantPermission`; `PermBusy` while the password is asked, `Error` if it failed |

### Settings and plugins

- `daemon.Language` / `SetLanguage`, `NotifyEnabled` / `SetNotify`.
- **Start, stop, start at login:** the `solwind start`, `solwind restart` and `solwind quit` commands (`Quit` over
  D-Bus), and `systemctl --user enable solwind.service`.
- **Plugins:** `daemon.Plugins` (loaded) and `PluginFailures` (not loaded, and why). The catalog, for a page that
  installs them: `solwind plugin list --json`, then `solwind plugin install <name>` and `solwind restart`. The list may go
  online for a newer catalog (if the last answer is older than an hour; up to 10 s without one), so don't wait for it in the UI's thread;
  `catalog.note` says why it may not be the newest, a plugin's `needs` that it needs a newer Solwind.
  `solwind plugin list --json --offline` never goes online: the same answer from the list that is here (the last published
  one kept, else the one Solwind came with; signatures are checked as always), with `catalog.note` empty. Use it for
  anything the user didn't ask for, such as suggesting a plugin when your window opens. An older `solwind` refuses
  `--offline` (exit code 2).
  One with `helper: true` is the root fan helper's: `solwind helper install <name>` and `solwind helper remove <name>` (they
  ask for the password) instead of `solwind plugin ...`.
- **Adding a laptop from your UI:** `ProbePlugins` returns the drafts `solwind plugin probe` makes: the JSON text, what
  was read, what the user must check. Show them, let the user fill in what must be checked (for fans the lowest speed),
  save the file and offer `solwind helper install <file>` and `solwind helper test <Brand>/<name>`.

## Rules

- **Texts are ready to show.** `reason`, errors and everything ending in `Text` are in the user's language. Don't take
  them apart: the same facts are in the other properties.
- **An unknown number is `NaN`** (`null` from `solwind watch`): a sleeping GPU, a fan without RPM. In JavaScript
  `Math.round(null)` is 0, so look before you round.
- **Show what solwindd says, not what you asked for.** A refused change then never looks done.
- **Know a fan by its `id`** if you keep something about it (a name the user gave, a chart). Compare ids, don't take
  them apart.
- **One state for everybody.** Every client sees every change. Two programs that both set speeds make the fans jump: if
  you have your own fan logic, send Fixed settings, or leave the fans to solwindd's curves.
- **Never drive the fans next to solwindd.** If your program must write them itself, call `Quit` first (the fans go
  back to the firmware) and tell the user. Better: make it a plugin and keep solwindd's safety rules.
- **Safety stays in solwindd**, whatever a client sends: the safety limit, the lowest speed of a plugin, checking that a
  speed took, handing the fans back when it quits or crashes.
- **Settings** (`~/.config/solwind/settings.json`) are solwindd's: change them through it, not in the file.

## When something doesn't work

`solwind status`, `solwind kbd info`, `solwind log -f`, `solwind report` (a text file for a bug report; nothing is sent
anywhere).

## Stability

From API 2 on, the interface only grows: what an `ApiVersion` has stays, with the same meaning. A change that can't keep
that becomes a new interface next to the old one. The lines of `solwind watch` and the QML module follow the same rule.
API 2 itself changed three things for safety that a Solwind 1.0.0 client can notice; [DBUS.md](DBUS.md) "Versions" lists
them and every addition.
