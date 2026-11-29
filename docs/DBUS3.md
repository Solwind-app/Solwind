# Solwind 2: a system service and API 3 (design draft)

Status: **draft, nothing of it is built yet.** It is written before the code so the API can be argued about while
nothing depends on it. Points marked *open* are not decided; points marked *checked* were verified (source named).

## Why

Today solwindd is a user service in the graphical session, on the session bus, and `solwind fan-permission` gives the
user's fan files to the user (udev chown). That has four consequences that a background service for other people's
programs can't have:

1. **The safety rules are advice.** Any program of the user can write `pwm1` itself, past the safety limit, the speed
   check and the hand-back.
2. **No session, no fan control.** At the login screen, in a TTY, after logging out, nothing drives the fans.
3. **Hardware per machine, settings per user.** Two users mean two daemons, each thinking it is the only one.
4. **The API carries one window's needs:** translated texts, Caelestia colours, `Watch("window")`, NBFC's configs in
   the general fan interface, fans known by their position.

## The parts

| Part | Runs as | Bus | Does |
|---|---|---|---|
| `solwind-hwd` | root, system service | system | The only part that touches hardware: fans, keyboard lights, sensors. The safety limit, hand-back, watchdog, profiles, max fan, state. API 3. |
| `solwind-session` | the user, user service | session | A translator for the existing clients: publishes today's `solwind.Daemon` (API 2) on the session bus and turns it into API 3 calls. Texts, translations, desktop notifications, Caelestia colours, the old settings import. **No safety rule lives here**: if it crashes, the fans are not affected. |
| `solwind` | the user | both | The command line, as today (talks to `solwind-session`, which keeps every command working). |
| The window | the user | session | Unchanged: it talks to `solwind-session` exactly as it talks to solwindd today. |

**Plugins.** `solwind-hwd` loads no code (no `dlopen`): the SDK, its ABI and the SDK id go. What a plugin does is built
in, as *providers*: `json` (a `.plugin.json` file, interpreted), `nbfc` (NBFC's service and configs), `openrgb`.
`.plugin.json` files are read only from root's folders: `/usr/share/solwind/plugins` (shipped with Solwind) and
`/etc/solwind/plugins` (installed). Never from a home folder: a root process interpreting a file the user can change
is a privilege escalation.

**Installing a plugin.** `solwind plugin install` sends the file's bytes to `InstallPlugin`; solwind-hwd checks the
schema itself and writes `/etc/solwind/plugins/<Brand>/<name>.plugin.json` (root, 0644). The checking is done by the
side that writes (no `pkexec cp`). Refused: more than 256 KiB, an id in the file that isn't the id asked for.

**Trust comes from the catalog, per board, never from the file.** A JSON plugin isn't built, so the catalog can pin
its bytes: an entry is `{ id, sha256, tested: [ { board_name, driver, kernel, report } ] }`. solwind-hwd's rule: the
file's SHA-256 is in the catalog and this laptop is in its `tested` list (its `board_name` matches and the entry's
driver module is loaded; kernel and BIOS versions are in the report for information) → `writeTested`; otherwise at most
`untested` (it only reads), and `testing` while the user tests it (`SetPluginTesting`).

**Testing never outlives the person watching.** The mark that an untested plugin may write lives in `/run/solwind`
(gone at every boot), not in the state, and ends by itself after 2 hours (`Alert testing` with `ended: true`). The 2
hours are counted on `CLOCK_BOOTTIME`, which goes on while the laptop sleeps (checked: glibc's `bits/time.h`,
"Monotonic system-wide clock that includes time spent in suspension"; `CLOCK_MONOTONIC` stops then), so a lid closed
for the night doesn't keep a test open; at waking up (SleepWatch) an expired test ends at once. At boot, before anyone
logs in, an untested plugin only reads. A `trust` field in the file can
only lower that (a plugin that says `readOnly` stays read only). The report of `solwind plugin verify` (a measured test:
speeds took, RPM followed, automatic came back, the hand-back after a kill) is what goes into `tested`. The catalog
solwind-hwd reads is the one installed with it (root's file), so a user can't widen it.

**One driver per fan.** The one thing that can really hurt a laptop is two programs driving the same fan, and two
providers can reach the same fan through different files (NBFC through the embedded controller, `json:HP/hp-wmi-fan`
through hwmon `pwm1`). So: at most one *writing* provider of laptop fans on the machine. A second one writes only if
both declare `claims` that don't overlap (`laptop-fans`, `gpu:<pci address>`, `usb:<vendor>:<product>:<serial>`); the
lower priority one is otherwise refused (`Conflict`, listed in `PluginFailures`, its fans read only). Two providers
naming the same driver files are refused too, whatever they claim.

Claims come from the core, not the plugin (a plugin that says `gpu:...` could drive the laptop's fans):
- json: from the matched hwmon folder's device (its `device` link resolved): a PCI display device → `gpu:<address>`,
  a USB device → `usb:<vendor>:<product>:<serial>`, anything else (a platform device: hp-wmi, acer-wmi, thinkpad) →
  `laptop-fans`. A JSON plugin's files can't leave that folder, so this can't be faked.
- nbfc: always `laptop-fans`.
- A plugin may ask for a wider claim than the one derived (`laptop-fans` for a GPU), never a narrower one.

**State.** One per machine: `/var/lib/solwind/state.json` (systemd `StateDirectory=solwind`): fan settings by fan id,
safety limit, profiles, the active profile. (Plugins being tested: `/run/solwind`, `RuntimeDirectory=solwind`, see
above.) Saved Fixed/Curve settings are applied at boot,
before anyone logs in (new: documented as such). Per user, in `solwind-session`: language, notifications, the
keyboard's colour source preference (`~/.config/solwind/ui.json`).

**Sandboxing of solwind-hwd** (checked: systemd.exec(5) on systemd 262):
- `ProtectSystem=strict` (everything read-only except `/dev`, `/proc`, `/sys`), `StateDirectory=solwind`,
  `ProtectHome=yes`, `NoNewPrivileges=yes`, `PrivateTmp=yes`, `RestrictAddressFamilies=AF_UNIX AF_INET` (OpenRGB is
  on 127.0.0.1), `WatchdogSec=30`.
- **Not** `ProtectKernelTunables=yes`: it makes `/sys` read-only, and the fan and LED files are there.
- *open:* whether `nbfc` (run by the `nbfc` provider) works inside this sandbox; whether `CapabilityBoundingSet=` can
  be empty (writing a root-owned sysfs file needs no capability as root; `nbfc` and `acpi_call` might).

## Authorisation (polkit)

Every action: `allow_any=no`, `allow_inactive=no`. The subject is the caller's bus name (`system-bus-name`), not its
PID (a PID can be reused). User interaction (the password dialog) only when the client asks for it with a flag.

*checked (polkit 128, Arch, 2026-11-29):* solwind-session runs as a user service (`user@<uid>.service`, not in the
login session's `session-N.scope`); polkit still counts such a process as in the user's active session. `pkcheck
--process` of a process in `user@1000.service/app.slice/...` and of a transient `systemd-run --user` service: an
`allow_active=yes` action → authorized (exit 0), an `allow_active=auth_admin` one → authentication needed (exit 2), an
all-`no` one → not authorized (exit 1). So the bridge's calls get the active session's defaults while the user is
logged in and active. *Not checked:* what polkit answers while that session is inactive (expected: refused; to measure
from a TTY on another VT, where the graphical session goes inactive), whether a locked screen makes it inactive, how
polkit ties a user unit to the session, other polkit versions.

| Action | Methods | Default (active session) |
|---|---|---|
| (none) | every property, `History`, `Readings` | anyone may read |
Action ids start with the bus name's prefix (`<prefix>.` below = `io.github.solwind_app.solwind.`, see Names).
An action has one default, so lowering and raising the safety limit are two actions: solwind-hwd compares the value
asked with the current one and asks for the matching action.

| Action | Methods | Default (active session) |
|---|---|---|
| `<prefix>fans.control` | `Fan.SetSetting`, `SetGlobal`, `ApplyProfile`, `SetBoost`, `SaveProfile`, `RemoveProfile` | `yes` |
| `<prefix>keyboard.control` | every `Light` setter | `yes` |
| `<prefix>safety.lower` | `SetSafetyLimit` to a lower value | `yes` |
| `<prefix>safety.raise` | `SetSafetyLimit` to a higher value | `auth_admin_keep` |
| `<prefix>plugins.manage` | `InstallPlugin`, `RemovePlugin`, `SetPluginEnabled` | `auth_admin_keep` |
| `<prefix>plugins.test` | `SetPluginTesting` | `auth_admin` (every time) |
| `<prefix>provider.nbfc` | NBFC's service actions | `auth_admin_keep` |
| `<prefix>settings.import` | `ImportSettings` | `yes` |

## Names

*decided (2026-11-29):* the bus name is `io.github.solwind_app.Solwind1`: reverse DNS of the project's GitHub
organization, github.com/Solwind-app (`-` becomes `_`; lower case as domain names are written). *checked:* GLib's
`g_dbus_is_interface_name` refuses `io.github.solwind-app.Solwind1` and accepts `io.github.solwind_app.Solwind1` (a bus name
and an interface name); the D-Bus specification's revision 0.32 "deprecate[s] hyphen/minus in bus names, with underscore as
the recommended replacement"; polkit 128 accepts action ids with `_`, the pattern Flatpak uses for apps hosted on GitHub; the `1` is the interface's major
version. Objects under `/io/github/solwind_app/Solwind1`, interfaces `io.github.solwind_app.Solwind1.Manager`, `.Fan`,
`.Light`, `.Nbfc`; polkit actions `io.github.solwind_app.solwind.*`. The name belongs to the organization: if it is
renamed or deleted, the name has no owner any more. It must not change after this. Short forms below: `S1.Manager`, ... *(to check: GNOME's D-Bus API design guidelines on the major version
in the bus name, interface and path.)*

A breaking change later gets `Solwind2` next to `Solwind1`; within `Solwind1`, `ApiVersion` counts additions.

## API 3

General rules:
- **No texts for people.** Properties and answers are data: numbers, enums as lower-case strings, ids. Error messages
  are English, for logs; a client shows its own text for the error *name*.
- **Fans and lights are objects with stable ids**, not positions. The core sets the id's form, the provider only fills
  in its parts:
  - json: `json:<plugin id>:<device>:<speed file>`, where `<device>` is the name of the device's subsystem and of its
    folder, as the hwmon folder's `device` link leads there (`platform/hp-wmi`, `pci/0000:01:00.0`): not `hwmon<n>`
    (which changes) and not the whole path (that has the PCI bridges in it too). An id is opaque: compared, never taken
    apart. Two hwmon folders with the same name (two
    amdgpu) get two ids instead of "the first one".
  - nbfc: `nbfc:<config name>:<fan index>`; a name with other than printable ASCII, a `%` or a space at an end has
    those bytes as `%XX`, a very long one is cut and ends in `~<hash>`, so every config gets an id. The config is in the id, so another config's settings never apply to these
    fans (what `configId` and `forgetFans` do today; whether they can go then is to check while building it).
  - The core checks every id (core/FanId): printable ASCII (an NBFC config name has spaces), 1 to 200 characters, no
    space at either end, not starting with `#` (the core's own key for a fan known only by its position), unique (a
    provider giving one twice is refused). A provider's list is all ids or none: if any id is wrong, missing or given
    twice, all its fans are known by position and nothing but "back to automatic" is written (logged; `WriteBlocked`).
  - When the fans of a config go (another config is loaded), every fan goes back to automatic in one command and each
    is checked as it goes back, whether the provider's list is still the old config's or already the new one's: when
    the config-change signal comes relative to the list's update is not part of the provider contract.
  - If the ids become unusable while Solwind drives fans, every fan goes back to automatic the same way, and the
    hand-back is still checked; no speed is written until they are usable again (then the settings kept by id apply),
    except 100 % to a fan that stays manual while hot or without a temperature for long (a command goes to a position,
    and 100 % is safe for whichever fan is there). Max fan ends then.
  - A fan Solwind drives that is gone from a usable list for 3 reads in a row: every fan goes back to automatic once
    (the gone one may still be manual with nothing watching it; the others get their settings again next round), and
    its setting applies again when it comes back.
  - **Commands go to a fan by its id**, not its position, in solwind-hwd's provider interface (today's plugins take a
    position): a list reordered while a command waits must not send one fan's speed to another. Settings are stored by id. A fan that is gone keeps its setting (unowned); when it comes back, the
    setting applies again.
- **Object paths come from the id**, escaped as systemd's `sd_bus_path_encode` does (every byte outside
  `[A-Za-z0-9]` becomes `_` and two hex digits): `/…/Solwind1/fan/json_3aHP_2fhp_2dwmi_2dfan_3a…`. Clients may keep a
  path.
- **The root object has `org.freedesktop.DBus.ObjectManager`**: `GetManagedObjects`, `InterfacesAdded` /
  `InterfacesRemoved` when a fan or a light comes or goes (a driver reloaded, a USB keyboard). QtDBus has no ready
  implementation: it is written by hand (planned).
- **Several providers at once** under the rule of "One driver per fan" above.
- **Every change can fail with a named error**, never only "Failed". Why a fan can't be written now is a property too
  (`WriteBlocked`), with the same names.
- **Alerts and enums grow**: a client ignores an `Alert` kind or an enum value it doesn't know.

### `/…/Solwind1` — `S1.Manager`

| Property | Type | |
|---|---|---|
| `Version` | s | solwind-hwd's version |
| `ApiVersion` | u | additions within Solwind1 |
| `Providers` | aa{sv} | loaded plugins: `id`, `provider` (json, nbfc, openrgb), `version`, `trust` (readOnly, untested, testing, writeTested: from the catalog, see above), `claims` (as), `enabled`, `file`, `sha256` |
| `PluginFailures` | aa{sv} | `file`, `error` (an error name: `InvalidArgument`, `Conflict`, ...), `detail` (English) |
| `LegacyFans` | aa{sv} | for the old settings import: per provider `legacyConfigId` (the `configId` of Solwind 1.x) and `fans` (as: the fan ids in the old order) |
| `SafetyLimit` | d | °C, 70–95 |
| `Boost` | a{sv} | `active` (b), `remaining` (x ms; -1 until turned off), `until` (x, ms since the epoch, for showing only; the timer runs on the monotonic clock) |
| `Profiles` | aa{sv} | `id`, `builtin` (b), `name` (user profiles only; built-ins are named by the client) |
| `ActiveProfile` | s | id, `""` = own settings |
| `Global` | a{sv} | `on` (b), `setting` (a fan setting): one setting for every fan (see "Global and profiles") |
| `Readings` | aa{sv} | `id` (cpu, gpu, igpu), `model`, `temperature` (d °C, NaN), `usage` (d %, NaN), `state` (ok, asleep, nosensor, error) |
| `SensorsActive` | b | readings are being taken |

| Method | Arguments → answer | |
|---|---|---|
| `WatchReadings` / `UnwatchReadings` | | the caller wants readings (forgotten when it leaves the bus); while fans are driven they are read anyway |
| `SetGlobal` | a{sv} setting, b on | |
| `ApplyProfile` | s id | |
| `SaveProfile` | s name → s id | |
| `RemoveProfile` | s id | |
| `SetBoost` | x minutes | > 0, < 0 until off, 0 off |
| `SetSafetyLimit` | d | |
| `History` | → aa{sv} | the last 10 minutes: `t`, `cpu`, `gpu`, `fan` |
| `InstallPlugin` | s id, ay file | |
| `RemovePlugin`, `SetPluginEnabled`, `SetPluginTesting` | s id (, b) | |
| `ImportSettings` | a{sv} | once, while the state is empty: `fans` (a{sv}: fan id → setting), `global`, `safety`, `profiles`, `active`. Typed values only: solwind-session reads the old file (and maps its `configId` + position to fan ids with `LegacyFans`); solwind-hwd never parses it. At most 1 MiB; after the first import `NotSupported` |

| Signal | | |
|---|---|---|
| `Sampled` | a{sv} | a graph sample after every reading of the fans |
| `Alert` | s kind, a{sv} details | the kinds and their keys are part of the API: `criticalTemperature` (`temperature` d, `source` s, `limit` d, `fansAtFull` b), `providerStopped` (`provider` s), `speedFailed` (`fan` s, `error` s), `handBackFailed` (`fan` s, `error` s), `fixedSpeedsSaved` (`provider` s), `boostEnded`, `handedBack` (`fans` as, `provider` s), `testing` (`plugin` s, `ended` b, `remaining` x ms; `until` x for showing only). A client ignores a kind it doesn't know. solwind-session turns them into notifications. |

### Global and profiles

- Every fan has its own setting; `Global` is one setting for all of them, on top. While Global is on, the fans run on
  it and their own settings are kept underneath; Global off brings each fan's own back. A fan that appears while
  Global is on gets Global.
- `Fan.SetSetting` while Global is on changes the fan's own setting (kept, used once Global is off); it doesn't turn
  Global off. (Today's behaviour, kept.)
- A profile is a whole state: every fan's own setting (a fan it doesn't name: Auto) and Global. `ApplyProfile`
  replaces both; any change afterwards makes the active profile `""`. The built-ins: `auto` (every fan Auto, Global
  off); `quiet`, `balanced`, `performance` (Global on with a fixed curve on the hotter of CPU and GPU, every fan's own
  setting Auto). The curves are in the code (FanState::builtins) and documented with it.

### `/…/Solwind1/fan/<escaped id>` — `S1.Fan`

| Property | Type | |
|---|---|---|
| `Id` | s | stable, see above |
| `Name` | s | as the provider names it ("CPU Fan") |
| `Provider` | s | the plugin's id |
| `Temperature` | d | the temperature the driver uses for it |
| `Speed`, `TargetSpeed` | d | % |
| `Rpm` | d | NaN if the driver has none |
| `Control` | s | `firmware`, `solwind`, `critical` (the firmware's own full speed) |
| `Setting` | a{sv} | `mode` (`auto`, `fixed`, `curve`), `fixed` (0–1), `curve` (aa{sv} `t`, `s`), `smooth` (b), `source` (`cpu`, `gpu`, `max`), `hysteresis` (0–10) |
| `SafetyHeld` | b | |
| `CanSetSpeed` | b | false: only auto and max fan |
| `WriteBlocked` | s | `""` (it is written), else why not: `notTrusted`, `driverDown`, `readOnly`, `busy`, `notReady`, `conflict`, `badIds` (the provider's ids can't be used) |

| Method | | |
|---|---|---|
| `SetSetting` | a{sv} | the whole setting; missing fields get defaults |

### `/…/Solwind1/light/<escaped id>` — `S1.Light`

`Id`, `Name`, `Provider`, `Driver`, `Kind` (`rgb`, `mono`), `Zones` (u), `Brightness` (d 0–1), `Color` (s `#rrggbb`),
`Effect` (`static`, `breathing`, `cycle`), `Colors` (as), `Speed` (d 0–1), `Range` (dd), `EffectsAllowed` (b),
`WriteBlocked` (s, as for fans). Methods: `SetColor(s)`, `SetBrightness(d)`, `SetEffect(s effect, a{sv} params)` (`colors`, `speed`,
`range`), `Refresh()`. The colours of a theme come from the client (solwind-session follows Caelestia's file as the
user and sends them); solwind-hwd knows nothing of desktop themes.

### `/…/Solwind1/providers/nbfc` — `S1.Nbfc` (only while the NBFC provider is loaded)

`Running`, `ReadOnly`, `Config`, `FileConfig`, `ConfigPending`, `Configs`, `Recommended`, `BootEnabled`,
`ConfigCurves`; methods `Start`, `Stop`, `Restart`, `SetReadOnly(b)`, `SetBoot(b)`, `ApplyConfig(s)`,
`Recommend() → as`.

### Errors (`io.github.solwind_app.Solwind1.Error.*`)

| Name | When |
|---|---|
| `InvalidArgument` | a wrong value (the message says which) |
| `NotAuthorized` | polkit said no |
| `NotFound` | no such fan, light, profile, plugin |
| `NoProvider` | nothing drives fans / this light |
| `NotTrusted` | the provider only reads (untested, readOnly) |
| `NotReady` | the fans' saved settings aren't restored yet (first reading pending) |
| `DriverDown` | the driver / service doesn't answer |
| `ReadOnly` | it answers but takes no speeds now |
| `NotSupported` | the driver can't do it (Fixed on a driver with only auto and max) |
| `Busy` | an admin action of the provider is running |
| `Conflict` | another provider drives these fans (or claims them) |
| `Quitting` | solwind-hwd is stopping |

## Moving over (from Solwind 1.x)

The one thing that can really hurt a laptop is two programs driving the fans at once. So:
- `make install` stops and disables the old user service for the user who runs it
  (`systemctl --user -M "$SUDO_USER@" disable --now solwind.service`; checked: systemctl(1), `--machine=user@`
  means that user's manager on this host) and removes the old unit, before solwind-hwd is enabled.
- solwind-hwd has a new unit name and a new bus name; the old `solwind.Daemon` name is only ever owned by
  solwind-session, which drives nothing.
- `solwind fan-permission` and the udev chown rules go; `make install` removes `91-solwind-fans.rules` and
  `90-solwind.rules` and gives the files back to root.
- solwind-session imports `~/.config/solwind/settings.json` once: it reads it (the JavaScript-compatible reading,
  JsCompat, lives there only), maps the old `configId` + fan position to fan ids with `LegacyFans`, sends typed values
  to `ImportSettings`, renames the file `settings.json.migrated`, and keeps the user's own parts (language,
  notifications) in `ui.json`. JsCompat goes with the import code later.

## Accepted when

- **Commands by id:** a command waiting in a provider's queue while it lists its fans in another order reaches the
  fan it was meant for.
- **Fan ids:** the key of both the stored settings and the control loop's state, in the same change; tests show each
  setting staying with its fan when the provider lists fans in another order, and the ids staying the same over a
  restart, a driver reload (another `hwmon<n>`) and a kernel update (the fake /sys of each).
- **The control loop:** tst_controlgolden still passes, or each changed scenario is explained in the commit.
- **API 2 kept:** today's tst_daemon and tst_controld pass **unchanged** against solwind-session + solwind-hwd (the
  real proof that the frozen window keeps working).
- **End to end:** a private system bus (dbus-daemon with its own config) and a fake /sys run solwind-hwd and
  solwind-session; polkit is a fake authority.
- **polkit:** with the fake authority saying no to an action, its methods answer `NotAuthorized` and no file is
  written.
- **Crash:** `kill -KILL` of solwind-hwd on the fake /sys → the unit's hand-back puts the fans on automatic within a
  set time; at the next start a manual mode left behind is reset.
- **Conflict:** two writing providers with overlapping claims → the second is refused (`Conflict`), its fans read only;
  a JSON plugin declaring a narrower claim than its device's gets the derived one.
- **Testing:** after a restart, and 2 hours after `SetPluginTesting` (sleep included: a fake clock jumping over a
  suspend), a plugin that was being tested only reads.
- **Moving over:** with the old user unit turned on, installing and starting solwind-hwd never ends with both driving
  the fans.
- **solwind-session killed:** the fans keep their settings and the safety limit keeps working.
- **Hardening:** `systemd-analyze security solwind-hwd` below a threshold set when it is first built; the score goes
  into the commit message.
- **Interface:** the introspection XML is kept equal to the code by a test (as today).
- **Real machine (the user, by hand, with consent):** before anyone logs in (TTY or login screen) a saved Fixed
  setting is applied and the safety limit acts. Measured first, not assumed: `nbfc` and `acpi_call` inside the sandbox
  (`systemd-run --wait --pipe -p ProtectSystem=strict -p ProtectHome=yes -p NoNewPrivileges=yes
  -p CapabilityBoundingSet= nbfc status`, then `nbfc set -s 50` plugged in while watching the temperature, then
  `nbfc set -a`), and each further hardening option (`ProtectKernelModules`, `ProtectControlGroups`,
  `RestrictNamespaces`, `LockPersonality`, `SystemCallFilter=@system-service`, `MemoryDenyWriteExecute` (PCRE2's JIT
  in QRegularExpression may need writable+executable memory), `AF_INET6` for OpenRGB on `::1`, `AF_NETLINK` for
  uevents).
