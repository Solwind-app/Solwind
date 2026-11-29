# solwindd's D-Bus interface

solwindd (Solwind's background service) is on the **session bus** as `solwind.Daemon`. Everything Solwind's window and the `solwind` command do goes through this interface, so your own tools can do the same: a bar module, a widget, a script, a whole other app. This page is the reference; [BACKEND.md](BACKEND.md) is the guide (how to start, examples in several languages, what to watch out for).

- **State** is in properties. Every change is sent as `org.freedesktop.DBus.Properties.PropertiesChanged`, so you don't need to poll.
- **Changes** are methods. solwindd checks every argument. The safety limit, handing the fans back and the rest stay its own, whatever a client sends.
- **Texts** (status texts, messages, profile labels) are in the user's Solwind language (`Language`).
- Numbers that aren't known are `NaN` (a temperature while a sensor sleeps, a fan speed the driver doesn't report).
- solwindd isn't D-Bus activated. If nobody runs it, the name has no owner; `solwind start` (or `systemctl --user start solwind.service`) starts it. Watch `NameOwnerChanged` for `solwind.Daemon` to notice it starting and stopping.
- **Who may call:** any program of the same user on the session bus; there is no other check. The fan limits are solwindd's own: the safety limit (70–95 °C) runs every fan with a Fixed or Curve setting at 100% above it, and some fan plugins keep a lowest speed whatever is sent (HP: about 2000 RPM).
- **Several clients:** there is one state for everybody. The last change wins, and every client sees it through `PropertiesChanged`.
- **Out of range:** fan settings (`SetFan`, `SetGlobal`, ...) and `SetSafety` refuse a value out of range with `solwind.Error.Usage`. The keyboard's levels (`SetBrightness`, `SetSpeed`, `SetRange`, `SetThemeCount`, the `...F` and `...Raw` forms) are clamped into range; a value that isn't a number is refused.
- **Machine-readable:** [`docs/dbus/`](dbus/) has the introspection XML of every interface (for `gdbus-codegen`, `qdbusxml2cpp` and the like). A test checks it against solwindd, so it is always the current interface.

Signatures below are D-Bus types: `s` string, `b` boolean, `i` int32, `x` int64, `d` double, `as` string array, `a{sv}` a map, `aa{sv}` a list of maps.

## Errors

| Name | Meaning | `solwind` exit code |
|---|---|---|
| `solwind.Error.Usage` | A wrong argument (the message says which) | 2 |
| `solwind.Error.Failed` | Refused now (no fan plugin, NBFC not running or read-only, no keyboard light, no permission, quitting, ...) | 1 |
| `org.freedesktop.DBus.Error.InvalidArgs` | `Watch` / `Unwatch` with an unknown topic | 2 |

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
| `Plugins` | aa{sv} | The plugins solwindd loaded at start: `id` (`HP/hp-wmi-keyboard` ...), `brand`, `module`, `kind` (`fan` or `keyboard`), `version`, `description`, `file`, `format` (`so` a C++ plugin, `json` a [JSON plugin](PLUGINS.md); API 2), `testing` (API 2: `solwind plugin test` marks it), `used` (it drives the fans - only one fan plugin does - or it has keyboard lights to offer) |
| `PluginFailures` | aa{sv} | Plugin files it didn't load: `file`, `why` (built for another Solwind, others could change it, a link, ...) |

| Method | Arguments → answer | |
|---|---|---|
| `Status` | → a{sv} | `version`, `apiVersion`, `pid`, `mode`, `settingsPath`, `settingsLoaded`, `sysRoot`, `fanPollMs` (API 1: `nbfcPollMs`, still sent), `sensorsActive`, `sensorsFast` |
| `Watch` / `Unwatch` | s | What your client shows: `window` (solwindd reads faster) or `fans` (it reads the sensors). Forgotten by itself when your connection closes. |
| `SetNotify` | s key, b on | key: `enabled` or `profile` |
| `SetLanguage` | s | `tr`, `en`, or `""` |
| `SetUi` | s key, b on | key: `tray` |
| `Quit` | | Quits cleanly: fans back to automatic control, the keyboard light on its static color. The answer comes first. |
| `ProbePlugins` | → aa{sv} drafts, as notes | (API 2) What `solwind plugin probe` finds: a JSON plugin draft for every fan driver with speed files and for the keyboard light, each `id`, `kind` (`fan` / `keyboard`), `dir` (the hwmon or LED folder), `json` (the file's text, valid), `read` (what it read, in the user's language), `verify` (what the user must check before trusting it). `notes`: drivers it couldn't describe and why. Only reads; can take a moment (allow 10 s) |

## `/solwind/Fans` — `solwind.Fans`

The fans of the fan plugin solwindd loaded (one at a time; with none, there are no fans and every change is refused with `No fan plugin is installed`). NBFC's service and configs (the properties and methods marked *service*) are there only when `HasService` is true; without it those methods are refused and those properties stay empty.

| Property | Type | |
|---|---|---|
| `Plugin` | s | The fan plugin's id (`NBFC/nbfc`); `""` = none is installed |
| `CanSetSpeeds` | b | False: the fan plugin only does automatic and max fan (no Fixed, Curve or fan profiles) |
| `Trust` | s | (API 2) `writeTested`, `testing` (untested, being tried on this laptop: `solwind plugin test`): it writes; `untested`, `readOnly`: it only reads, and `SetFan`, `SetGlobal`, `SetGlobalOn`, `ApplyProfile`, `SetBoost` are refused with `solwind.Error.Failed`; `""` no fan plugin |
| `HasService` | b | It has a service and configs (NBFC) |
| `Running`, `ReadOnly` | b | The fan driver (or NBFC's service) answers; it takes no speeds now (NBFC's read-only mode, no write permission, ...) |
| `WriteBlocked` | a{sv} | (API 2) Why Solwind can't write the fans now, and what fixes it: `code` (`""` = it can; see *Why it can't write* below), `reason` (in the user's language), `command` (one the user can run, `""` if none), `action` (a method of `solwind.Fans` a client may call itself, `""` if none). It says what `SetFan` & co. would be refused with |
| `Temp` | d | The fan driver's own temperature (°C) |
| `Fans` | aa{sv} | One per fan: `name`, `temp`, `auto`, `critical`, `current`, `target` (%), `rpm` |
| `ConfigId`, `FileConfigId` | s | The config the fans belong to; *service:* the one selected in `/etc/nbfc/nbfc.json` |
| `NoConfig`, `ConfigPending` | b | *service:* none selected yet; selected, but used only after NBFC restarts |
| `Configs`, `Recommended` | as | *service:* known configs; the ones `Recommend` found |
| `ConfigList` | a{sv} | *service:* where the list came from: `dirs`, `fromDirs`, `fromCli`, `cliCode`, `cliLine` |
| `ConfigCurves` | aa{sv} | *service:* the selected config's threshold table per fan: `points` [{t, s}], `hyst`; `{}` if it has none |
| `BootEnabled` | b | *service:* NBFC's service starts at boot |
| `FanSettings` | aa{sv} | Solwind's setting per fan (see *A fan setting* below) |
| `Global`, `GlobalOn` | a{sv}, b | The setting written to every fan while `GlobalOn` |
| `Restored` | b | The saved settings of this config are applied |
| `Profiles` | aa{sv} | `name` (the id for built-ins), `label`, `builtin`, `icon` |
| `ActiveProfile` | s | Its name, `""` for own settings |
| `ReservedNames` | as | Names a user profile can't take (lower case) |
| `BoostUntil` | x | Max fan: 0 off, -1 until turned off, else its end (ms since the epoch) |
| `BoostBlocked` | s | Why max fan can't be turned on now (`""` = it can) |
| `Safety` | d | Fans in Fixed/Curve mode go to 100% at this temperature |
| `SafetyHeld` | ai | Fans held at 100% by it right now |
| `Controlling`, `Holding`, `AdminBusy` | b | Solwind drives fans; an NBFC action that handed them back runs; *service:* an action waits for the password dialog |
| `Message`, `MessageError` | s, b | *service:* what that action waits for, or why it failed |

| Method | Arguments → answer | |
|---|---|---|
| `SetFan` | i fan, a{sv} setting | |
| `SetGlobal` | a{sv} setting | |
| `SetGlobalOn` | b | |
| `ApplyProfile` | s name, b notify → s | Any name a profile answers to, in any case or language; notify: say so in a notification (if that's on). Answers `Applied: …` |
| `SaveProfile` / `RemoveProfile` | s | Save the current settings under a name (1–32 characters) / remove a user profile |
| `SetBoost` | x minutes | > 0 for that long, < 0 until turned off, 0 off |
| `SetSafety` | i | 70–95 °C |
| `StartService`, `StopService`, `RestartService` | | *service:* NBFC's service; asks for the admin password (pkexec) |
| `SetReadOnly`, `SetBoot` | b | *service:* same |
| `ApplyConfig` | s | *service:* selects a listed config and restarts NBFC (password) |
| `Recommend` | → b ok, as | *service:* `nbfc config -r` (can take a while: allow 30 s); without a service `false, []` |
| `History` | → aa{sv} | The last 10 minutes: `t` (ms), `cpu`, `gpu`, `fan` (average %) |
| `StatusText`, `ProfileList`, `CurrentProfile`, `BoostStatus` | → s | The texts of `solwind status`, `profiles`, `profile`, `boost` |

| Signal | | |
|---|---|---|
| `Sampled` | a{sv} | A new graph sample (`t`, `cpu`, `gpu`, `fan`) after every read of the fans |
| `HandedBack` | i fan, s reason | (API 2) The firmware took fans back on purpose (the fan plugin said so, e.g. after a power profile change). Their setting is Auto now and saved, so Solwind doesn't fight the firmware; `fan` -1 = all of them. A notification says it too. |

**Why it can't write** (`WriteBlocked.code`), in the order they are checked:

| code | | `command` / `action` |
|---|---|---|
| `no-plugin` | no fan plugin installed | `solwind plugin probe` |
| `quitting` | Solwind is quitting | |
| `untested` | the plugin isn't tested on hardware | `solwind helper test <id>` (a fan helper's plugin) or `solwind plugin test <id>` |
| `read-only-plugin` | the plugin only reads | |
| `fan-ids` | the plugin's fan ids can't be used | |
| `service-stopped` | NBFC's service isn't running | action `StartService` |
| `driver-missing` | the fan driver isn't there | |
| `nbfc-runs` | NBFC runs and drives these fans too | `sudo nbfc stop` |
| `no-permission` | a JSON fan plugin outside the fan helper: the files aren't writable | `solwind helper install <id>` |
| `no-helper` | the fan helper isn't running | `sudo systemctl enable --now solwind-helper.socket` |
| `helper-not-allowed` | the user isn't on the fan helper's list | `solwind helper allow` |
| `helper-no-session` | no active login session | |
| `helper-busy` | another program holds the fans (`reason` names it) | |
| `stale-plugin` | the plugin file changed since solwindd started | `solwind restart` |
| `helper-protocol` | the fan helper is another Solwind version's | `sudo systemctl restart solwind-helper` |
| `helper-connecting` | connecting to the fan helper (again) | |
| `helper-refused` | the fan helper refused for another reason (`reason`) | |
| `service-read-only` | NBFC's read-only mode | action `SetReadOnly` (false) |
| `read-only` | the fan plugin takes no speeds now (`reason`) | |

A client shows `reason`, offers `command` (to run in a terminal; it may ask for the password) and may call `action` itself. New codes may come; treat an unknown one as `read-only`.

**A fan setting** (a{sv}): `mode` 0 auto / 1 fixed / 2 curve, `fixed` 0–1, `curve` 2–12 points `{t, s}` with whole `t` 30–100 °C rising by at least 1 and whole `s` 0–100 %, `smooth` (b), `src` `cpu` / `gpu` / `max`, `hyst` 0–10 °C (how far it must cool down before slowing). Missing fields get defaults; unknown ones are refused.

## `/solwind/Sensors` — `solwind.Sensors`

Read while a client watches `fans`, while Solwind drives fans, or while notifications are on.

| Property | Type | |
|---|---|---|
| `Readings` | aa{sv} | One per tile: `label` (CPU, GPU, iGPU), `model`, `threads`, `value` (°C), `note` (`asleep`, `error`, `nosensor` or `""`), `usage` (%, NaN if not known) |
| `Cpu`, `Gpu`, `HasGpu` | d, d, b | |
| `Hardware` | a{sv} | `cpu`, `cores`, `gpu`, `igpu` (names) |
| `Rpms`, `RpmWorks` | ad, b | The first fan driver's fan speeds; it has reported one above 0 |

## `/solwind/Keyboard` — `solwind.Keyboard`

| Property | Type | |
|---|---|---|
| `Available`, `Ready` | b | A light was found; the first look is done |
| `Backend` | s | The kind of light (the keyboard plugin's): `led-rgb`, `hp-zoned`, `hp-rgbzones`, `led-mono`, `openrgb`, or `""` (none, or no plugin takes it) |
| `Name`, `Driver`, `Kernel`, `Zones` | s, s, s, i | |
| `Dmi` | a{sv} | `vendor`, `product`, `family`, `board` |
| `Notes` | as | `legion-usb`, `rog-usb`, `hp-none`, `no-plugin` (a light was found, but no installed plugin takes it; `NoteTexts` names it) |
| `Rgb`, `HasBrightness`, `EffectsAllowed`, `Tested` | b | What this light can do; effects only where tested |
| `Writable`, `RuleAt`, `RuleLegacy`, `RuleOld`, `PermBusy` | b, s, b, b, b | The write permission and its udev rule (`RuleOld` is always false since API 2) |
| `Error` | s | The last write error |
| `MaxBrightness`, `Brightness` | i | In the light's own steps |
| `Color`, `ColorF` | s, ad | The chosen color: `#RRGGBB`, and unrounded r, g, b (0–1) |
| `Effect`, `Source` | s | `static` / `breathing` / `cycle`; `single` / `multi` / `theme` |
| `Colors`, `ThemeColors`, `ThemeCount` | as, as, i | The color list; the Caelestia colors the effect uses; their number (3–6) |
| `Speed`, `Period`, `MinLevel`, `MaxLevel` | d | 0–1; seconds per breath or color; breathing levels 0–1 |
| `EffectActive`, `Paused`, `CycleIndex` | b, b, i | |
| `KindText`, `SupportText`, `NoPermissionText`, `NoteTexts` | s, s, s, as | Texts for a UI |

| Method | Arguments → answer | |
|---|---|---|
| `SetColor` | s → s | `#rrggbb` |
| `SetBrightness`, `SetSpeed` | i → s | Percent |
| `SetRange` | i low, i high → s | Percent |
| `SetEffect`, `SetSource` | s → s | |
| `SetThemeCount` | i → s | 3–6 |
| `SetColors` | as | 1–6 colors `#rrggbb` |
| `SetColorF`, `SetBrightnessRaw`, `SetSpeedF`, `SetRangeF` | ddd, d, d, dd | A UI's controls, unrounded (no answer text) |
| `GrantPermission`, `RevokePermission` | | The udev rule for the user; asks for the admin password |
| `Refresh` | | Look for the light again |
| `StatusText`, `InfoText`, `DetectionText` | → s | `solwind kbd`, `solwind kbd info`, the detection's raw lines |

## Examples

```sh
# Follow the fans
busctl --user monitor --match "type=signal,sender=solwind.Daemon,path=/solwind/Fans,member=PropertiesChanged"
# Read one value
busctl --user get-property solwind.Daemon /solwind/Fans solwind.Fans Temp
# Change something
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetBoost x 15
busctl --user call solwind.Daemon /solwind/Keyboard solwind.Keyboard SetColor s "#ff0000"
busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetFan 'ia{sv}' 0 2 mode i 1 fixed d 0.4
```

## Versions

`ApiVersion` goes up by one with every change to what clients can call or read; the list below says what came when. The interface only grows: nothing listed here is removed or changes its meaning under the same interface name. If that ever has to happen, it becomes a new interface (`solwind.Fans2`, ...) next to the old one. (One exception, before API 2 was released: the development-only observe mode went away, see below.)

| ApiVersion | Solwind | Changes |
|---|---|---|
| 1 | 1.0.0 | The interface as above, without `ApiVersion` |
| 2 | after 1.0.0 | `ApiVersion`; `apiVersion` and `fanPollMs` in `Status`; `format` and `testing` in `Plugins`; `Fans.Trust`, and changes refused while the fan plugin only reads (they were taken and did nothing before); the `HandedBack` signal; `Fans.WriteBlocked`; `Daemon.ProbePlugins`; `SetSafety` takes 70–95 °C (was 70–100: a saved higher limit reads as 95). The observe mode (`solwindd --observe`, for running next to Solwind 0.5's window) is gone: `Mode` is always `control`, `solwind.Error.Observe` is never sent, `RuleOld` (Ccenter's rule) is always false. |
