# solwindd's D-Bus interface

The reference. How to write a client is [WRITING-A-UI.md](WRITING-A-UI.md).

- **Bus and name:** session bus, `solwind.Daemon`. Not D-Bus activated: `solwind start` starts it; watch
  `NameOwnerChanged`.
- **State** is in properties, every change sent with `PropertiesChanged`. **Changes** are methods; solwindd checks
  every argument.
- **Texts** are in the user's language (`Language`). Unknown numbers are `NaN`.
- **Out of range:** fan settings and `SetSafety` are refused (`solwind.Error.Usage`); the keyboard's levels are clamped.
- **Who may call:** any program of the same user. One state for every client; the last change wins.
- **Machine-readable:** [`dbus/`](dbus/) has the introspection XML of every interface, kept equal to solwindd by a test.

Signatures below are D-Bus types: `s` string, `b` boolean, `i` int32, `x` int64, `d` double, `as` string array, `a{sv}` a map, `aa{sv}` a list of maps.

## Errors

| Name | Meaning | `solwind` exit code |
|---|---|---|
| `solwind.Error.Usage` | A wrong argument (the message says which) | 2 |
| `solwind.Error.Failed` | Refused now (no fan plugin, NBFC not running or read-only, no keyboard light, no permission, quitting, ...) | 1 |
| `org.freedesktop.DBus.Error.InvalidArgs` | `Watch` / `Unwatch` with an unknown topic | 2 |

An error carries its name and one text, ready to show. **Don't take the text apart to learn why** - ask:

### `LastRefusal` (API 5)

`LastRefusal` on `/solwind` (`solwind.Daemon`) → `a{sv}`: why the last `solwind.Error.Failed` **your connection** got was sent.

| key | |
|---|---|
| `code` | a word a program can act on (below) |
| `reason` | the error's text, exactly |

- `{}` if your connection was never refused. You never see another client's.
- It is one record, the newest; a call that is taken and `solwind.Error.Usage` don't change it. If you sent another call before asking, it may be about that one: compare `reason` with the error's text. Or send `LastRefusal` right behind each call - solwindd answers in order - as Solwind's own client library does.
- It belongs to the connection and goes with it. A command-line call (`busctl call`, `gdbus call`) is a connection of its own each time, so it can't ask about the one before: from a shell, read `WriteBlocked`, or use `solwind watch`, whose answers have the `code`.
- A solwindd before API 5 doesn't know the method (`org.freedesktop.DBus.Error.UnknownMethod`).

(It is a method, and not a second argument of the error, because some libraries lose the text of an error that has more than one: GLib 2.90 then only says `Error return with body of type “(ss)”`.)

```python
# PyGObject. bus: the connection the call is made on (Gio.bus_get_sync(Gio.BusType.SESSION))
def call(path, iface, method, args=None):
    return bus.call_sync("solwind.Daemon", path, iface, method, args, None, Gio.DBusCallFlags.NO_AUTO_START, 5000, None)

try:
    call("/solwind/Fans", "solwind.Fans", "SetBoost", GLib.Variant("(x)", (15,)))
except GLib.Error as e:
    if Gio.DBusError.get_remote_error(e) != "solwind.Error.Failed": raise
    why = call("/solwind", "solwind.Daemon", "LastRefusal").unpack()[0]
    print(why["code"], "-", why["reason"])  # e.g. service-stopped - The NBFC service is not running
```

The codes are those of `WriteBlocked` wherever that says why (the two tables below: [the fans'](#why-it-cant-write), [the light's](#why-the-light-cant-be-changed); the same word means the same thing), and three for refusals it has no state for:

| code | refused because |
|---|---|
| `unsupported` | it can't be done here at all: a speed on a driver that only does automatic and max fan; a service method without a service; a color on a light without colors, a brightness on a light without one, an effect where effects aren't available; `GrantPermission` from a source folder |
| `no-colors` | `SetSource` `theme` before any theme colors were given, or `single` while the effect is `cycle` |
| `busy` | something is still being done, try again in a moment: `SetBoost` while a service action runs; the keyboard's permission is being given or taken back (the light's `WriteBlocked` says `busy` too) |

A code of the fans' table can come from any method of `solwind.Fans` that is refused, one of the light's from `solwind.Keyboard`; `SaveProfile` says `starting` (or why the fans can't be read) before they were read. New codes may come: treat one you don't know as "not now".

## `/solwind` — `solwind.Daemon`

| Property | Type | |
|---|---|---|
| `Version` | s | solwindd's version |
| `ApiVersion` | u | This interface's version (see "Versions" below). Missing in Solwind 1.0.0: read it as 1 then |
| `Mode` | s | Always `control` since API 2 (API 1 also had `observe`, removed) |
| `Language` | s | The language texts are in: `tr` or `en` |
| `SavedLanguage` | s | The saved choice: `tr`, `en`, or `""` (the system's) |
| `NotifyEnabled`, `NotifyProfile` | b | Notifications on; notify when a profile is changed from a terminal or keybind |
| `TrayEnabled` | b | The window app shows a tray icon |
| `Plugins` | aa{sv} | The plugins solwindd loaded at start: `id` (`HP/hp-wmi-keyboard` ...), `brand`, `module`, `kind` (`fan` or `keyboard`), `version`, `description`, `file`, `format` (always `json` since 1.3.0; `so` was a C++ plugin; API 2), `testing` (API 2: `solwind plugin test` marks it), `used` (it drives the fans - only one fan plugin does - or it has keyboard lights to offer) |
| `PluginFailures` | aa{sv} | Plugin files it didn't load: `file`, `why` (built by an older Solwind, others could change it, a link, ...) |

| Method | Arguments → answer | |
|---|---|---|
| `Status` | → a{sv} | `version`, `apiVersion`, `pid`, `mode`, `settingsPath`, `settingsLoaded`, `sysRoot`, `fanPollMs` (API 1: `nbfcPollMs`, still sent), `sensorsActive`, `sensorsFast` |
| `Watch` / `Unwatch` | s | What your client shows: `window` (solwindd reads faster) or `fans` (it reads the sensors). Forgotten by itself when your connection closes. |
| `SetNotify` | s key, b on | key: `enabled` or `profile` |
| `SetLanguage` | s | `tr`, `en`, or `""` |
| `SetUi` | s key, b on | key: `tray` |
| `Quit` | | Quits cleanly: fans back to automatic control, the keyboard light on its static color. The answer comes first. |
| `LastRefusal` | → a{sv} | (API 5) Why your last `solwind.Error.Failed` was sent: `code`, `reason`; `{}` if none (see [LastRefusal](#lastrefusal-api-5)) |
| `ProbePlugins` | → aa{sv} drafts, as notes | (API 2) What `solwind plugin probe` finds: a JSON plugin draft for every fan driver with speed files and for the keyboard light, each `id`, `kind` (`fan` / `keyboard`), `dir` (the hwmon or LED folder), `json` (the file's text, valid), `read` (what it read, in the user's language), `verify` (what the user must check before trusting it). `notes`: drivers it couldn't describe and why. Only reads; can take a moment (allow 10 s) |

## `/solwind/Fans` — `solwind.Fans`

The fans of the fan plugin solwindd loaded (one at a time; with none, there are no fans and every change is refused with `WriteBlocked`'s reason). NBFC's service and configs (the properties and methods marked *service*) are there only when `HasService` is true; without it those methods are refused and those properties stay empty.

| Property | Type | |
|---|---|---|
| `Plugin` | s | The fan plugin's id (`NBFC/nbfc`); `""` = none is installed |
| `CanSetSpeeds` | b | False: the fan plugin only does automatic and max fan (no Fixed, Curve or fan profiles; Auto and the profile `auto` work) |
| `Trust` | s | (API 2) `writeTested` (tested on this board, or its driver knows which boards it controls fans on), `testing` (untested, being tried on this laptop: `solwind plugin test`): it writes; `untested`, `readOnly`: it only reads, and `SetFan`, `SetGlobal`, `SetGlobalOn`, `ApplyProfile`, `SetBoost` are refused with `solwind.Error.Failed`; `""` no fan plugin |
| `HasService` | b | It has a service and configs (NBFC) |
| `Running`, `ReadOnly` | b | The fan driver (or NBFC's service) answers; it takes no speeds now (NBFC's read-only mode, no write permission, ...) |
| `WriteBlocked` | a{sv} | (API 2) Why Solwind can't write the fans now, and what fixes it: `code` (`""` = it can; see *Why it can't write* below), `reason` (in the user's language), `command` (one the user can run, `""` if none), `action` (a method of `solwind.Fans` a client may call itself, `""` if none). It says what `SetFan` & co. would be refused with |
| `Temp` | d | The fan driver's own temperature (°C) |
| `Fans` | aa{sv} | One per fan: `id` (API 2, see *Fan ids* below), `name`, `temp` (the temperature the driver or NBFC goes by for this fan, whatever its setting follows), `auto` (the driver or the firmware decides its speed), `critical` (the driver runs it at 100 % by itself, e.g. NBFC's critical mode), `current` (how fast it runs, %, as far as its driver tells; a driver without a `pwm<N>` that doesn't tell: what was asked, 0 on automatic), `target` (%; with a `fan<N>_boost` plugin a percentage of the boost, not of the speed), `rpm` (from the file its plugin names; a plugin that names none: the first fan driver's, if that has as many fans; `NaN`: none known for this fan, also while its driver has only ever said 0, and always on a Clevo, whose driver tells no RPM); (API 2) `follows`: the temperature its Curve setting follows right now, `cpu`, `gpu`, `max` or `none` (nothing can be read: 100 % after 15 s), `""` without a Curve setting. A Curve on `gpu` while the GPU can't be read says `cpu`, because that is what it follows then. It is the curve's source only: max fan (`BoostUntil`) and the safety limit (`SafetyHeld`) override the curve, and while the fans can't be written (`WriteBlocked`) nothing is. `linked` (b): it is on automatic, but its driver has one mode for every fan and another fan has a speed, so it runs at the highest speed Solwind asks of the others (JSON fan plugins; always false for the others). (API 3) `state`, `setting`, `followsTemp`, `min`: see *What a fan does* below |
| `ConfigId`, `FileConfigId` | s | The config the fans belong to; *service:* the one selected in `/etc/nbfc/nbfc.json` |
| `NoConfig`, `ConfigPending` | b | *service:* none selected yet; selected, but used only after NBFC restarts |
| `Configs`, `Recommended` | as | *service:* known configs; the ones `Recommend` found |
| `ConfigList` | a{sv} | *service:* where the list came from: `dirs`, `fromDirs`, `fromCli`, `cliCode`, `cliLine` |
| `ConfigCurves` | aa{sv} | *service:* the selected config's threshold table per fan: `points` [{t, s}], `hyst`; `{}` if it has none |
| `BootEnabled` | b | *service:* NBFC's service starts at boot |
| `FanSettings` | aa{sv} | Each fan's own setting (see *A fan setting* below), also while `GlobalOn` keeps it from being used: what a fan runs by is `Fans` `setting` |
| `Global`, `GlobalOn` | a{sv}, b | The setting every fan runs by while `GlobalOn`. The built-in profiles use it (all but `auto`) |
| `Restored` | b | The saved settings of this config are applied |
| `Profiles` | aa{sv} | `name` (the id for built-ins), `label`, `builtin`, `icon` |
| `ActiveProfile` | s | Its name, `""` for own settings (also after a fan was changed on top of a profile) |
| `ReservedNames` | as | Names a user profile can't take (lower case) |
| `BoostUntil` | x | Max fan: 0 off, -1 until turned off, else its end (ms since the epoch); 0 again when it is over |
| `BoostBlocked` | s | Why max fan can't be turned on now (`""` = it can) |
| `Safety` | d | Fans in Fixed/Curve mode go to 100% at this temperature |
| `SafetyHeld` | ai | Fans held at 100% by it right now, by their place in `Fans` (a client needs only `Fans` `state`) |
| `Controlling`, `Holding`, `AdminBusy` | b | Solwind drives fans; an NBFC action that handed them back runs; *service:* an action waits for the password dialog |
| `Message`, `MessageError` | s, b | *service:* what that action waits for, or why it failed |

| Method | Arguments → answer | |
|---|---|---|
| `ChangeFan` | s id, a{sv} changes | (API 3) **What a slider or a mode button calls.** Only the fields given change, the others stay as `Fans` `setting` says: `{mode: 1, fixed: 0.4}`. The fan runs by it from now on, whatever ruled it: while `GlobalOn` (a built-in profile, say) the Global setting goes off and the other fans keep it as their own, so nothing changes for them |
| `ChangeAllFans` | a{sv} changes | (API 3) The same for every fan at once: the Global setting, which goes on |
| `SetFan` | i fan, a{sv} setting | A fan's own setting as a whole (a field not given gets its default, the curve too), the fan by its place in `Fans` and `FanSettings`. While `GlobalOn` it is only saved: the fan uses it once the Global setting is off |
| `SetFanById` | s id, a{sv} setting | (API 2) The same, the fan by its `id`; an unknown id is `solwind.Error.Usage` |
| `SetGlobal` | a{sv} setting | The Global setting as a whole; used only while `GlobalOn` |
| `SetGlobalOn` | b | Off: each fan goes back to its own setting |
| `ApplyProfile` | s name, b notify → s | Any name a profile answers to, in any case or language; notify: say so in a notification (if that's on). Answers `Applied: …` |
| `SaveProfile` / `RemoveProfile` | s | Save the current settings under a name (1–32 characters) / remove a user profile |
| `SetBoost` | x minutes | > 0 for that long, < 0 until turned off, 0 off (this also while `BoostBlocked` says it can't be turned on) |
| `SetSafety` | i | 70–95 °C |
| `StartService`, `StopService`, `RestartService` | | *service:* NBFC's service; asks for the admin password (pkexec). Where systemd has `nbfc_service` it is started as that, so that systemd resets the fans if NBFC crashes; where it hasn't, `Message` says that nothing does |
| `SetReadOnly`, `SetBoot` | b | *service:* same |
| `ApplyConfig` | s | *service:* selects a listed config and restarts NBFC (password) |
| `Recommend` | → b ok, as | *service:* `nbfc config -r` (can take a while: allow 30 s); without a service `false, []` |
| `History` | → aa{sv} | The last 10 minutes: `t` (ms), `cpu`, `gpu`, `fan` (average %). One sample per read of the fans (every 2 to 5 s, also with no client), kept in memory: it starts empty with solwindd, and a gap means the driver didn't answer or the laptop slept |
| `StatusText`, `ProfileList`, `CurrentProfile`, `BoostStatus` | → s | The texts of `solwind status`, `profiles`, `profile`, `boost` |

| Signal | | |
|---|---|---|
| `Sampled` | a{sv} | A new graph sample (`t`, `cpu`, `gpu`, `fan`) after every read of the fans |
| `HandedBack` | i fan, s reason | (API 2) The firmware took fans back on purpose (the fan plugin said so, e.g. after a power profile change). Their setting is Auto now and saved, so Solwind doesn't fight the firmware; `fan` -1 = all of them. A notification says it too. |

#### Why it can't write

`WriteBlocked.code` (and [`LastRefusal`](#lastrefusal-api-5)), in the order they are checked:

| code | | `command` / `action` |
|---|---|---|
| `no-plugin` | no fan plugin installed, or the installed ones found no driver of theirs when solwindd started | `solwind plugins`; `solwind restart` (one is installed: its driver may have been loaded later) |
| `quitting` | Solwind is quitting | |
| `untested` | the plugin isn't tested on hardware | `solwind helper test <id>` (a fan helper's plugin); in the user's plugin folder `solwind helper install <id>` (JSON), or `solwind plugin test <id>` if it can write the driver's files; none if a test wouldn't let it write |
| `read-only-plugin` | the plugin only reads | |
| `fan-ids` | the plugin's fan ids can't be used | |
| `service-stopped` | NBFC's service isn't running | action `StartService` |
| `driver-missing` | the fan driver isn't there | |
| `nbfc-runs` | NBFC runs and drives these fans too | `sudo nbfc stop` |
| `no-permission` | a JSON fan plugin outside the fan helper: the files aren't writable | `solwind helper install <id>` |
| `no-helper` | the fan helper isn't running | `sudo systemctl enable --now solwind-helper.socket` |
| `helper-not-allowed` | the user isn't on the fan helper's list | `solwind helper allow` |
| `helper-no-session` | no active login session | |
| `unsafe-board` | on this board the driver's automatic can stop the fans, or (1.6.0, a Clevo) it may have a fan the driver doesn't tell of, so the plugin only reads (since 1.3.0) | |
| `helper-busy` | another program holds the fans (`reason` names it) | |
| `stale-plugin` | the plugin file changed since solwindd started | `solwind restart` |
| `helper-protocol` | the fan helper is another Solwind version's | `sudo systemctl restart solwind-helper` |
| `helper-connecting` | connecting to the fan helper (again) | |
| `helper-refused` | the fan helper refused for another reason (`reason`) | |
| `service-read-only` | NBFC's read-only mode | action `SetReadOnly`, called with `false` |
| `read-only` | the fan plugin takes no speeds now (`reason`) | |
| `starting` | (API 3) the fans weren't read yet, or another NBFC config was just chosen (`Restored` false): a moment later it can | |

A client shows `reason`, offers `command` (to run in a terminal; it may ask for the password) and may call `action` itself: a method of the same object, without arguments (but for `SetReadOnly`). New codes may come; treat an unknown one as `read-only`. Two are made by Solwind's own client library (the QML module, `solwind watch`), as solwindd can't say them: `not-running` (`solwind start`) and `old-solwindd` (Solwind was updated and the old solwindd still runs: `solwind restart`).

**Fan ids** (`Fans` `id`): a string that names one fan. Fan plugins give `json:<plugin id>:<device>:<speed
file>`, e.g. `json:HP/hp-wmi-fan:platform/hp-wmi:pwm1`, made when the driver is first found and kept for as long as
solwindd runs (also when the driver comes back as another hwmon number). After a restart it is the same unless the
driver's device or the plugin changed. A plugin that gives none (NBFC), or whose ids can't be used
(`WriteBlocked` code `fan-ids`), is known by its place: `#0`, `#1`, ... (stable within one `ConfigId`). Compare ids,
don't take them apart. `FanSettings` has no `id`: once `Restored`, its entries are in the same order as `Fans`.

**What a fan does** (API 3, in `Fans`):

| `state` | |
|---|---|
| `auto` | the laptop's own control drives it: its setting is Auto, or Solwind can't write now (`WriteBlocked`) |
| `linked` | on Auto, but it runs at the speed Solwind asks of the other fans (one mode for every fan) |
| `fixed`, `curve` | it runs by its setting |
| `boost` | max fan: 100 %, whatever its setting |
| `safety` | 100 %, whatever its setting: at the safety limit (`SafetyHeld` has it then), or no CPU temperature could be read for 15 s |

A setting changed while `boost` or `safety` holds the fan is taken and used afterwards. A new word may come: treat one you don't know as `auto`. `setting` is the setting it runs by (below; the Global one while
`GlobalOn`, else its own), `{}` until `Restored`, after that always with all of its fields, whatever the mode. `followsTemp` is the temperature its curve looks at, in °C, `NaN`
without a curve or a reading: the marker on a curve editor (`max`: the hotter of CPU and GPU). `min` is the lowest speed
the driver gets, in %: a lower one is taken and runs at `min` (0: none known; the highest is always 100 %).

**Dragging a slider** (API 3): call `ChangeFan` for every step. What clients read and what is saved follows at once; the
fans get the first step at once and then the newest one every 250 ms. Another mode, a profile or max fan never waits.

**A fan setting** (a{sv}): `mode` 0 auto / 1 fixed / 2 curve, `fixed` 0–1, `curve` 2–12 points `{t, s}` with whole `t` 30–100 °C rising by at least 1 and whole `s` 0–100 %, `smooth` (b), `src` `cpu` / `gpu` / `max`, `hyst` 0–10 °C (how far it must cool down before slowing). Any integer or double type will do for a number, `aa{sv}` or `av` for the curve. Unknown fields are refused.

## `/solwind/Sensors` — `solwind.Sensors`

Read while a client watches `fans`, while Solwind drives fans, or while notifications are on.

| Property | Type | |
|---|---|---|
| `Readings` | aa{sv} | One per tile: `label` (CPU, GPU, iGPU), `model`, `threads`, `value` (°C), `note` (`asleep`, `error`, `nosensor` or `""`), `usage` (%, NaN if not known; see below for the iGPU's) |
| `Cpu`, `Gpu`, `HasGpu` | d, d, b | |
| `Hardware` | a{sv} | `cpu`, `cores`, `gpu`, `igpu` (names) |
| `Rpms`, `RpmWorks` | ad, b | The first fan driver's fan speeds; it has reported one above 0 |

**The iGPU's `usage`** (up to Solwind 1.4.0 always `NaN`) is read only while a client watches `fans`, so it takes two
readings, a few seconds, to appear. It comes from the usage counters the kernel keeps per program that uses the card
(`/proc/<pid>/fdinfo`, drivers i915, xe and amdgpu), and it is that of the busiest of the card's engines (3D, copy, video
and so on; where a card has two video engines, one of them working flat out reads as 50 %). solwindd runs as you, without
extra privileges, so **it counts your own programs only**, and only those the kernel lets it look into: what other users'
programs, a login screen or a program with extra privileges do on the card is missing, and so is what a program did just
before it closed. The number can be lower than what a tool run as root shows. `NaN`: not known (nothing to compare with
yet, the card sleeps, or its driver doesn't say).

## `/solwind/Keyboard` — `solwind.Keyboard`

| Property | Type | |
|---|---|---|
| `Available`, `Ready` | b | A light was found; the first look is done |
| `Backend` | s | The kind of light (the keyboard plugin's): `led-rgb`, `led-zoned`, `asus-tuf`, `hp-zoned`, `hp-rgbzones`, `led-mono`, `openrgb`, or `""` (none, or no plugin takes it) |
| `Name`, `Driver`, `Kernel`, `Zones` | s, s, s, i | |
| `ZoneNames`, `ZoneColors` | as, as | (API 6) A color per zone, see [Zones](#zones-api-6): where each zone is, and its `#RRGGBB`. `ZoneNames` is empty where there is one color for the whole keyboard (one zone, not RGB, no light); `ZoneColors` is empty while every zone has `Color` |
| `Dmi` | a{sv} | `vendor`, `product`, `family`, `board` |
| `Notes` | as | `legion-usb`, `rog-usb`, `openrgb-down` (1.3.0: the OpenRGB plugin is there and OpenRGB's server doesn't answer; the user starts it), `hp-none`, `no-plugin` (a light was found, but no installed plugin takes it; `NoteTexts` names it) |
| `Rgb`, `HasBrightness`, `EffectsAllowed`, `Tested` | b | What this light can do; effects only where tested |
| `WriteBlocked` | a{sv} | (API 3) Why the light can't be changed now and what fixes it, as the fans' `WriteBlocked`: `code` (`""` = it can), `reason`, `command`, `action`. See *Why the light can't be changed* below |
| `Writable`, `RuleAt`, `RuleLegacy`, `RuleOld`, `PermBusy` | b, s, b, b, b | The write permission and its udev rule (`RuleOld` is always false since API 2) |
| `Error` | s | The last write error |
| `BrightnessPercent` | i | (API 3) 0–100, as `SetBrightness` takes it |
| `MaxBrightness`, `Brightness` | i | In the light's own steps (`SetBrightnessRaw`) |
| `Color`, `ColorF` | s, ad | The chosen color: `#RRGGBB`, and unrounded r, g, b (0–1). While `ZoneColors` isn't empty the static light shows those instead; effects still use it |
| `ColorKnown` | b | (API 7) `false`: `Color` is only the default. The light's color can't be read back (ASUS TUF) and none was chosen yet: don't show it as the light's |
| `Effect`, `Source` | s | `static` / `breathing` / `cycle`; `single` / `multi` / `theme` |
| `Colors` | as | The color list of `Source` `multi` |
| `ThemeColors`, `ThemeCount` | as, i | The desktop theme's colors as an effect shows them (empty: nobody gave any yet); how many of them it takes (3–6) |
| `Speed`, `Period`, `MinLevel`, `MaxLevel` | d | 0–1; seconds per breath or color; breathing levels 0–1 |
| `EffectActive`, `Paused`, `CycleIndex` | b, b, i | |
| `KindText`, `SupportText`, `NoPermissionText`, `NoteTexts` | s, s, s, as | Texts for a UI |

| Method | Arguments → answer | |
|---|---|---|
| `SetColor` | s → s | `#rrggbb`. The light shows it while `Effect` is `static`, and as the breath's color while `Source` is `single`; with `multi` or `theme` it is kept for later. A light that is off turns on. Every zone gets it: `ZoneColors` becomes empty (`SetColorF` too) |
| `SetZoneColors` | as → s | (API 6) One `#rrggbb` or `rrggbb` per zone, as many as `ZoneNames` and in that order, all at once. Kept over a restart. The light shows them while `Effect` is `static`; a light that is off turns on. Refused: `solwind.Error.Usage` for another number of colors or a wrong one, `solwind.Error.Failed` with `unsupported` where `ZoneNames` is empty |
| `SetBrightness`, `SetSpeed` | i → s | Percent |
| `SetRange` | i low, i high → s | Percent |
| `SetEffect`, `SetSource` | s → s | `theme` uses the colors `SetThemeColors` gave: refused (`solwind.Error.Failed`) before there are any |
| `SetThemeColors` | as → s | (API 4) Your desktop theme's colors, 1–32 `#rrggbb` or `rrggbb`, the main one first. Whoever has them (a window, a color system's hook: [THEMES.md](THEMES.md)) calls it when solwindd appears and whenever they change. Kept over a restart; it doesn't change `Source`, and works without a light too |
| `SetThemeCount` | i → s | 3–6 |
| `SetColors` | as | 1–6 colors `#rrggbb` |
| `SetColorF`, `SetBrightnessRaw`, `SetSpeedF`, `SetRangeF` | ddd, d, d, dd | The same for a UI's controls: unrounded, no answer text, refused as the others (API 2 took them also where the light can't show them) |
| `GrantPermission`, `RevokePermission` | | The udev rule for the user; asks for the admin password. It answers at once: `PermBusy` until it is over, then `Error` or a new `Writable` (`solwind kbd allow` / `deny` wait for that) |
| `Refresh` | | Look for the light again |
| `StatusText`, `InfoText`, `DetectionText` | → s | `solwind kbd`, `solwind kbd info`, the detection's raw lines |

#### Zones (API 6)

On an RGB light with more than one zone, `ZoneNames` says where each one is, and `ZoneColors` and `SetZoneColors` use the
same order: **left to right** where Solwind knows every zone's place, else as the lights were found. A name it doesn't
know is `""`. The kernel's `kbd_zoned_backlight-<name>` lights say their own name
([leds-class](https://docs.kernel.org/leds/leds-class.html)), and so do Casper Excalibur's `kbd_backlight-<name>` (API 7;
its `corners` has no place from left to right and comes last;
[driver](https://github.com/thekayrasari/excalibur/blob/12dc0240502065ee26aef4b7048b58362a1dd699/excalibur.c)). A three zone Clevo
through tuxedo-drivers is three lights of one name, which the kernel tells apart as `kbd_backlight`, `kbd_backlight_1` and
`kbd_backlight_2`: `left`, `center`, `right`
([driver](https://gitlab.com/tuxedocomputers/development/packages/tuxedo-drivers/-/blob/be20bb8a180ce265f0bf189e9f6e1046bdf908fb/src/clevo_interfaces.h)).
HP's numbered zones (`kbd_backlight_zone0`–`3`,
`rgb_zones/zone00`–`03`) don't; on HP's four-zone keyboards they are `left` (2), `wasd` (3), `center` (1) and `right` (0),
as the driver
[hp-wmi-fan-and-backlight-control](https://github.com/TUXOV/hp-wmi-fan-and-backlight-control/blob/0.0.4/hp-wmi.c) names
them and [victus-control](https://github.com/Batuhan4/victus-control/blob/8859f1b5a52166a687e49cc07d743ef0378b8b94/backend/src/effects.cpp)
orders them. **Not tried on a real four-zone keyboard.**

Effects color the whole keyboard at once; the zones' colors are back with `static`.

#### Why the light can't be changed

`WriteBlocked.code` (API 3) and [`LastRefusal`](#lastrefusal-api-5), in the order they are checked:

| code | | `command` / `action` |
|---|---|---|
| `quitting` | Solwind is quitting | |
| `starting` | the light wasn't looked for yet (`Ready` false) | |
| `no-plugin` | a light was found, but no installed plugin takes it | `solwind plugins` |
| `no-light` | no keyboard light (`reason` says more for laptops that need something else) | |
| `busy` | the permission is being given or taken back | |
| `no-permission` | the user may not write it yet | `solwind kbd allow` / action `GrantPermission` |

What this light can't do at all is in `Rgb`, `HasBrightness`, `EffectsAllowed` and `ZoneNames`. New codes may come, as for the fans.

Dragging a colour wheel or a slider needs no throttling: solwindd writes the light at most every 80 ms (one zone) or
250 ms (more), the newest value.

## Versions

`ApiVersion` goes up by one with every change to what clients can call or read; the list below says what came when.

**From API 2 on, the interface only grows:** nothing is removed or changes its meaning under the same interface name. If that ever has to happen, it becomes a new interface (`solwind.Fans2`, ...) next to the old one.

**API 2 broke that once, for safety.** A client written for Solwind 1.0.0 (API 1) can meet three changes:

- `SetSafety` takes 70–95 °C (was 70–100): a higher value is refused with `solwind.Error.Usage`, and a saved higher limit reads as 95.
- While the fan plugin only reads (`Trust` `untested` or `readOnly`, or its fan ids can't be used: `WriteBlocked` `fan-ids`), `SetFan`, `SetGlobal`, `SetGlobalOn`, `ApplyProfile` and `SetBoost` are refused with `solwind.Error.Failed`. In API 1 they were taken and did nothing.
- The observe mode is gone: `Mode` is always `control`, `solwind.Error.Observe` is never sent, `RuleOld` is always false.

| ApiVersion | Solwind | Changes |
|---|---|---|
| 1 | 1.0.0 | The interface as above, without `ApiVersion` |
| 2 | 1.1.0 | `ApiVersion`; `apiVersion` and `fanPollMs` in `Status`; `format` and `testing` in `Plugins`; `Fans.Trust`, and changes refused while the fan plugin only reads (they were taken and did nothing before); the `HandedBack` signal; `Fans.WriteBlocked`; `Daemon.ProbePlugins`; `id`, `follows` and `linked` in `Fans`, and `SetFanById`; `SetSafety` takes 70–95 °C (was 70–100: a saved higher limit reads as 95). The observe mode (`solwindd --observe`, for running next to Solwind 0.5's window) is gone: `Mode` is always `control`, `solwind.Error.Observe` is never sent, `RuleOld` (Ccenter's rule) is always false. |
| 3 | 1.2.0 | `state`, `setting`, `followsTemp` and `min` in `Fans`; `ChangeFan`, `ChangeAllFans`; a dragged setting reaches the fans at most every 250 ms. `Fans.WriteBlocked` `starting`; `Keyboard.WriteBlocked`, `BrightnessPercent`; `SetColors`, `SetColorF`, `SetBrightnessRaw`, `SetSpeedF`, `SetRangeF` and `GrantPermission` are refused when the light can't show them or there is none (they were taken, and saved, before) |
| 4 | 1.3.0 | `Keyboard.SetThemeColors`. solwindd doesn't read Caelestia's scheme file any more: `ThemeColors` is empty and `SetSource` `theme` is refused until somebody gives colors (before, they were Caelestia's, or its default ones on every other desktop). `Fans.WriteBlocked` `unsafe-board`; `openrgb-down` in `Keyboard.Notes`. Plugins are JSON files only (`format`) |
| 5 | 1.4.0 | `Daemon.LastRefusal`: why a `solwind.Error.Failed` was sent, as a code. The errors themselves are as before |
| 6 | 1.5.0 | A color per zone of an RGB keyboard: `Keyboard.ZoneNames`, `ZoneColors`, `SetZoneColors`. `Sensors.Readings` has the iGPU's `usage` (it was always `NaN`) |
| 7 | 1.6.0 | `Keyboard.ColorKnown`. Keyboard plugins can take an ASUS TUF keyboard's color (`colorFormat`) and lights named `kbd_backlight-<zone>` (Casper Excalibur) |
