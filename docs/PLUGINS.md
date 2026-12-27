# Writing a Solwind plugin

A plugin tells solwindd how one laptop family's drivers work: which files hold the fans' speeds, which keyboard light
is whose. Everything else comes from solwindd: curves, profiles, max fan, the safety limit, checking that a speed
took, handing the fans back when it quits or crashes, and the D-Bus API every UI uses.

## Which kind you need

Solwind doesn't talk to the hardware itself: it uses what a kernel driver offers in `/sys`. So the question is what
your laptop's driver offers:

| Your laptop has | You need |
|---|---|
| a fan driver in `/sys/class/hwmon/hwmon*/` with one of these: `pwm1` and `pwm1_enable`; `fan1_target`; `fan1_boost`; `pwm1_auto_point1_pwm` and `pwm1_enable` | **a JSON fan plugin**: one file, no code (*Ways to set a fan* below) |
| a keyboard light in `/sys/class/leds` (`*:kbd_backlight`, its zones `*:kbd_backlight_zone<N>`, `*:kbd_zoned_backlight-<N>`) | **a JSON keyboard plugin** |
| fans only in the embedded controller (no such files; most older laptops) | [NBFC](https://github.com/nbfc-linux/nbfc-linux) with a config for your laptop, and the `NBFC/nbfc` plugin. Nothing to write for Solwind |
| a USB keyboard with a protocol of its own | `OpenRGB/openrgb` if [OpenRGB](https://openrgb.org) supports it, else a C++ plugin |
| fans behind a program or service of their own, as NBFC's are | **a C++ fan plugin** that talks to it |
| fans set by other files (MSI's `cooler_boost`, a curve without a way back) | nothing yet: please open an issue |

A C++ fan plugin is no way around the last row. The fan files in `/sys` belong to root, only the
[fan helper](HELPER.md) writes them, and it runs JSON plugins only: no plugin's code ever runs as root. In C++ you can
read such fans, not set them.

## 1. Draft it from your laptop

```sh
solwind plugin probe --out ~/drafts          # only reads /sys; one draft per fan driver and keyboard light
solwind plugin check ~/drafts/ASUS/asus-fan.plugin.json
```

`probe` writes what the files say and lists apart what it couldn't know. Before you use a fan draft:

- **`minPercent`** is 100 in the draft, so the fans never run slower than full speed. Find the lowest speed your fans
  really run at (set a speed, watch the RPM) and lower it to that.
- **`auto`** (for `pwm<N>` files) is the mode file's value when you ran `probe`. Run it with nothing driving the fans (Solwind quit, no
  other fan program); otherwise it writes 2 and says so.
- **`rpm`** pairs `fan<N>_input` with `pwm<N>`, the usual pairing but not a rule: set one fan faster than the other
  and check which RPM follows.
- **`match`** names only your board; **`trust`** is `untested`.

If the kernel has a fan driver here that `probe` can't draft, it names it and says why; `solwind report` then collects
what an issue needs. For files other than `pwm<N>` it drafts only the drivers whose rules were read in the kernel's
sources: `asus_custom_fan_curve`, `lenovo_wmi_other`, `alienware_wmi`.

A keyboard draft takes the light Solwind's detection picks: colour if it has `multi_intensity` with red, green and
blue, brightness if it has `brightness`, only for its driver.

`check` reads a file the way solwindd does and says what it finds here: whether `match` fits, the driver folder (or
the files it lacks), the mode files and speeds now (a mode file that can only be written says so: Dell's), the lowest speed it would write, the trust on this board, whether
the fan helper has the same file; for a keyboard plugin, the lights it takes. Exit code 0: valid and its hardware is
here; 1: not valid (the message names the field); 3: valid, but not for this laptop.

## 2. The file

### A fan plugin

[`HP/hp-wmi-fan`](https://github.com/Solwind-app/Solwind-plugins/blob/main/HP/hp-wmi-fan/hp-wmi-fan.plugin.json),
the one that drives HP Victus / Omen fans:

```json
{
    "solwind": 1,
    "id": "HP/hp-wmi-fan",
    "kind": "fan",
    "version": "1.1.0",
    "module": "hp-wmi (Linux 7.3 or newer, or hp-wmi-fan-and-backlight-control)",
    "priority": 60,
    "description": "HP Victus and Omen fans through the hp-wmi driver's pwm1 and pwm2, on every board the driver has them for, without NBFC",
    "fan": {
        "trust": "writeTested",
        "testedBoards": ["8BBD"],
        "driverKnowsBoards": true,
        "hwmon": { "name": "hp" },
        "mode": { "file": "pwm1_enable", "manual": 1, "auto": 2 },
        "fans": [
            { "name": "CPU Fan", "pwm": "pwm1", "rpm": "fan1_input" },
            { "name": "GPU Fan", "pwm": "pwm2", "rpm": "fan2_input" }
        ],
        "pwmMax": 255,
        "minPercent": 42,
        "temperature": "cpu",
        "configId": "HP {board_name}",
        "conflicts": ["nbfc"]
    }
}
```

| Field | | |
|---|---|---|
| `solwind` | required | `1`, the schema version |
| `id` | required | `<Brand>/<name>`, the same as its place in the plugin folder: each part up to 64 letters, digits, `_`, `.`, `+` and `-`, starting with a letter or a digit and not ending in `.plugin` |
| `kind` | required | `fan` or `keyboard` |
| `version` | required | the plugin's own version |
| `description`, `module` | | one line; the driver it is for |
| `priority` | | lower is asked first (default 100); the first fan plugin that finds its hardware drives the fans. The fan helper's plugins are asked before all others, whatever their number |
| `fan.trust` | required | `readOnly`, `untested` or `writeTested` (see *Trust* below) |
| `fan.testedBoards` | with `writeTested` | the boards (`/sys/class/dmi/id/board_name`) it was tested on; on any other board it is `untested` (but for the next field) |
| `fan.driverKnowsBoards` | | (Solwind 1.3.0) `true`, with `writeTested`: the kernel driver has these speed files only on the boards it supports, so the driver's own list decides and the plugin writes on all of them. Only after reading that in the driver's source (`hp-wmi`: a list of boards; a driver that shows the files on any laptop is none of these). Every fan needs `rpm`, and the plugin fits only where those files are too: they show a fan that stands still. A board that ignores the speeds while its firmware keeps the fans turning doesn't show |
| `fan.match.dmi` | | `{ "<field>": ["<value>", ...] }`: only where `/sys/class/dmi/id/<field>` is one of the values; every field listed must match |
| `fan.hwmon.name` | required | the driver's hwmon name (`cat /sys/class/hwmon/hwmon*/name`) |
| `fan.hwmon.files` | | more files the driver must have |
| `fan.mode.file` | this or `zeroIsAutomatic` | the manual/automatic switch: `pwm1_enable` (one file for every fan) or `pwm{n}_enable` (one per fan: `{n}` is 1 for the first fan of the list, 2 for the second, so their speed files must be numbered the same) |
| `fan.mode.manual`, `fan.mode.auto` | with `mode` | its values (0–9) |
| `fan.mode.reset` | with a curve | the value that brings the firmware's own curve back and is automatic too (ASUS: 3) |
| `fan.zeroIsAutomatic` | instead of `mode` | `true`: there is no switch, 0 in the speed file is automatic. Only with `fan<N>_target` and `fan<N>_boost` |
| `fan.fans` | required | 1–8 fans: `name`, `pwm` (the speed file, see *Ways to set a fan*; nothing else can be written), `rpm` (`fan<N>_input`, optional but give it: a fan asked for half speed or more that reads 0 RPM for 15 s goes back to automatic and the user is told) |
| `fan.pwmMax` | | the speed file's top value (default 255). Not with `fan<N>_target`: the driver's `fan<N>_max` is |
| `fan.minPercent` | required | 0–100: no speed is written below this. `0` only if 0 is safe on this driver |
| `fan.temperature` | | `cpu` (coretemp / k10temp / zenpower, default) or a file in the driver's folder (millidegrees) |
| `fan.configId` | | the name fan settings are saved under (default: the id); `{board_name}` and other DMI fields are filled in |
| `fan.conflicts` | | `["nbfc"]`: no speeds while NBFC's service runs |
| `fan.firmwareTakesOver` | | `true`: when the mode file turns to `auto` by itself, the firmware took the fans on purpose (a power profile change); solwindd sets them to Auto and tells the user instead of writing again |

solwindd finds the first `hwmon<n>` with that name and those files, checks it again before every read and write (a
reloaded driver can come back as another number) and goes back to automatic whenever a write fails halfway. With one
mode file for all fans, a fan on Auto next to a driven one runs at the highest speed asked.

#### Ways to set a fan

The name of the speed file says which one it is; all fans of a plugin use the same.

| `pwm` | 60 % is written as | Back to automatic | Kernel driver |
|---|---|---|---|
| `pwm<N>` | `manual` to the mode file, then 60 % of `pwmMax` | `auto` to the mode file | most: hp-wmi, acer-wmi, thinkpad_acpi, cros_ec, dell_smm |
| `fan<N>_target` | 60 % of the driver's `fan<N>_max`, in RPM, never below its `fan<N>_min`, rounded up to a multiple of its `fan<N>_div` | 0 (`zeroIsAutomatic`), or a mode file | lenovo-wmi-other |
| `fan<N>_boost` | 60 % of `pwmMax`, *added* to the speed the firmware chose: `minPercent` 0 is as slow as automatic, never slower | 0 (`zeroIsAutomatic`) | alienware-wmi |
| `pwm<N>_auto_point{p}_pwm` | 60 % of `pwmMax` to every point of the firmware's curve (`{p}` = 1, 2, ...; the temperatures stay), then `manual` | `reset`, `manual`, `reset`: the factory curve is read, applied, and left to the firmware | asus-wmi |

Only the first one has run on a real laptop (HP). The others were written from the kernel's sources;
[`Lenovo/lenovo-wmi-fan`](https://github.com/Solwind-app/Solwind-plugins/blob/main/Lenovo/lenovo-wmi-fan/lenovo-wmi-fan.plugin.json),
[`Alienware/alienware-fan-boost`](https://github.com/Solwind-app/Solwind-plugins/blob/main/Alienware/alienware-fan-boost/alienware-fan-boost.plugin.json) and
[`ASUS/asus-fan-curve`](https://github.com/Solwind-app/Solwind-plugins/blob/main/ASUS/asus-fan-curve/asus-fan-curve.plugin.json) are `untested`: if you have such a laptop, a
test and a report is what they need.

A curve is only for a driver that can bring its factory curve back (`reset`): on others the points you write *are* the
firmware's curve from then on, and "automatic" would run your last speed at every temperature.

### A keyboard plugin

```json
{
    "solwind": 1,
    "id": "MSI/msi-ec-keyboard",
    "kind": "keyboard",
    "version": "1.0.0",
    "keyboard": { "backend": "led-mono", "lights": "named", "name": "msiacpi::kbd_backlight", "rgb": false }
}
```

| Field | | |
|---|---|---|
| `keyboard.backend` | required | the kind clients see as `Backend` (`led-rgb`, `led-mono`, ...: a-z, 0-9, -) |
| `keyboard.lights` | required | `single` (the one keyboard light found), `zoned` (the zone lights of one keyboard), `named` (the light called `name`) |
| `keyboard.name` | for `named` | the LED's name in `/sys/class/leds` |
| `keyboard.driver` | | only lights of this driver |
| `keyboard.rgb` | | `true`: colour through `multi_intensity`; `false` (default): brightness only |
| `keyboard.brightness` | | `false` if the light has no brightness file (default `true`) |
| `keyboard.tested`, `keyboard.effectsTested` | | the drivers it was tested with; software effects (they write many times a second) run only where `effectsTested` lists the driver |
| `keyboard.atStart` | | when the saved colour is written again at start: `never` (default), `whenStaticAndOn`, `always` |

More in [Solwind-plugins](https://github.com/Solwind-app/Solwind-plugins). No plugin comes with Solwind itself.

### Trust

| `trust` | solwindd |
|---|---|
| `readOnly` | only reads; every change is refused, saying so |
| `untested` | finished but never run on hardware: reads only, until `solwind helper test` lets it write for 2 hours on your laptop. solwindd says at every start that an untested plugin drives the fans |
| `writeTested` | writes on the boards in `testedBoards` and, with `driverKnowsBoards`, on every other board its driver supports. Only for a plugin someone ran and watched on at least one board, named in `testedBoards` |

## 3. Install and try it

**A keyboard plugin** goes to your home folder; writing it needs the keyboard permission
(`solwind kbd allow`):

```sh
mkdir -p ~/.local/share/solwind/plugins/MSI && cp msi-ec-keyboard.plugin.json ~/.local/share/solwind/plugins/MSI/
solwind restart
```

**A fan plugin** writes through the root fan helper ([HELPER.md](HELPER.md)). The fan files in `/sys` belong to
root, so in your home folder a plugin can only read them (unless something else made them writable; `solwind plugin
test <id> [off]` is the test mark there):

```sh
sudo systemctl enable --now solwind-helper.socket   # once
solwind helper allow                                # once
solwind helper install ./asus-fan.plugin.json
solwind helper test ASUS/asus-fan                   # untested: may write for 2 hours
solwind restart
```

If it isn't loaded: `busctl --user get-property --json=pretty solwind.Daemon /solwind solwind.Daemon PluginFailures`
says why.

**On the real laptop**, plugged in, watching the temperature and RPM (`sensors`, or `watch -n1 cat
/sys/class/hwmon/hwmon*/fan*_input`), check each:

1. `solwind fan all fixed 30`, then `fixed 80`: the RPM follows, both ways.
2. `solwind fan all auto`: the firmware takes over again.
3. `solwind quit`: back to automatic.
4. A crash: `kill -KILL $(pidof solwindd)`: back to automatic at once.

`solwind helper test <id> off` when you are done.

**Without real fans**, against a fake `/sys` and a D-Bus session of its own (in a Solwind-plugins checkout):

```sh
f=/tmp/fake; h=$f/sys/sys/class/hwmon/hwmon3
mkdir -p $h $f/plugins/HP $f/config $f/run $f/nbfc
echo hp > $h/name; echo 2 > $h/pwm1_enable; echo 0 > $h/pwm1; echo 0 > $h/pwm2
cp HP/hp-wmi-fan/hp-wmi-fan.plugin.json $f/plugins/HP/
touch $f/plugins/HP/hp-wmi-fan.testing         # what `solwind plugin test` makes: the plugin may write
dbus-run-session -- sh -c "env SOLWIND_SYS=$f/sys SOLWIND_PLUGIN_PATH=$f/plugins XDG_CONFIG_HOME=$f/config \
    SOLWIND_RUNTIME_DIR=$f/run SOLWIND_NBFC_ROOT=$f/nbfc /usr/local/lib/solwind/solwindd 2>/dev/null & sleep 2;
    busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetFan 'ia{sv}' 0 2 mode i 1 fixed d 0.6; sleep 1;
    paste -d' ' $h/pwm1_enable $h/pwm1; busctl --user call solwind.Daemon /solwind solwind.Daemon Quit; sleep 1;
    paste $h/pwm1_enable"
```

It prints `1 153` (manual, 60 % of 255) and, after quitting, `2` (automatic). The fake `/sys` has no CPU
temperature, so after 15 s the safety rule would run the fan at full speed.

## 4. Send it

As a pull request to [Solwind-plugins](https://github.com/Solwind-app/Solwind-plugins): the plugin, and a small file that
says which laptops it fits. [CONTRIBUTING.md](https://github.com/Solwind-app/Solwind-plugins/blob/main/CONTRIBUTING.md)
there has the steps and what a review looks at. An untested plugin is welcome too: it only reads until someone tests it.

### How a plugin gets to you

1. A maintainer approves the pull request and merges it.
2. A maintainer publishes the catalog: the list of every plugin with its exact commit. It is signed on their own computer
   with a key that isn't on GitHub, and pushed to the branch `catalog` of Solwind-plugins.
3. Your Solwind asks for it: `solwind plugins` and the window's Plugins page when the last answer is older than an hour,
   `solwind plugin update` every time, `solwind plugin install` and `solwind helper install` also when they don't know the
   name. solwindd itself never goes online. Then anyone installs the plugin by name: `solwind helper install <Brand>/<name>` for a JSON fan
   plugin, `solwind plugin install <Brand>/<name>` for the rest.

A JSON fan plugin the fan helper has is root's, so an update isn't put in by itself: `solwind plugins` and `solwind plugin
update` say when there is one, `solwind helper install <Brand>/<name>` installs it.

Solwind uses a published catalog only if

- it is signed (`ssh-keygen -Y`, OpenSSH 8.1 or newer) with a key in Solwind's `catalog-signers`, for this purpose. A key
  comes and goes only with a new Solwind;
- its number is higher than the one of the catalog here, so an old list can't be given out again.

It is kept in `~/.local/share/solwind/catalog.signed` and checked again at every use. If the server can't be reached or has
something that isn't right, Solwind says so and stays with the last good one; without any, with the catalog it came with.
A server that keeps answering with the same old, correctly signed list can't be told from one with nothing new: `solwind
plugins` shows the list's date.

If the newest version of a plugin needs a newer Solwind (`needs`), the one you have stays, and a new install gets the one
your Solwind came with, if it had it. A package that shouldn't go online for this ships an empty `catalog-signers`.

**A new Solwind release** takes the published `catalog.json` as its `plugin-catalog.json`, unchanged.

## C++ plugins

A folder `<Brand>/<name>/` in Solwind-plugins, its own CMake project:

```
HP/hp-wmi-rgb-zones/
    CMakeLists.txt       solwind_plugin(HP/hp-wmi-rgb-zones SOURCES HpWmiRgbZones.h HpWmiRgbZones.cpp)
    plugin.json.in       { "id", "brand", "module", "kind", "version", "priority", "description", "sdk": "@SOLWIND_SDK_ID@" }
    Plugin.cpp           the class solwindd loads (QObject + SolwindPlugin, Q_PLUGIN_METADATA)
    HpWmiRgbZones.h/.cpp the plugin itself
```

The SDK comes with Solwind: headers in `<prefix>/include/solwind`, the CMake package `SolwindSdk` (gives
`solwind_plugin()`), `libsolwind-sdk.so`.

```sh
cmake -S HP/hp-wmi-rgb-zones -B build -DCMAKE_PREFIX_PATH=/usr/local && cmake --build build
solwind plugin install --source . HP/hp-wmi-rgb-zones
```

The interfaces (each header explains every function):

- `plugins/SolwindPlugin.h`: the entry point: `createFan(host, parent)` (`nullptr` when this laptop doesn't have your
  hardware) and `keyboardPlugins()`.
- `plugins/FanPlugin.h`: reading (`fans()`, `temp()`, `running()`, `readOnly()`, a read every `interval()` ms, then
  `statusRead`) and three commands, `setPercent`, `setAuto`, `releaseAll`, done in order, each answering once.
  `trust()`, `blockedReason()`, `handBackCommand()` (what the service runs after a crash; no shell unless you call
  `sh`), the `handedBack` signal. `service()` for a fan service with configs (`plugins/FanService.h`, NBFC's).
- `plugins/KeyboardPlugin.h`: `match()` takes the lights detection found; `writable()`, `format()` / `colorValue()`
  say how a colour is written. solwindd does every write.
- `plugins/PluginHost.h`: `t("English text")` in the user's language; `paths()` (build `/sys` paths with
  `paths().sys("/class/hwmon")` so tests can use a fake `/sys`).
- `plugins/Sysfs.h`: `sysfs::readText`, `readInt`, `write`, `findHwmon`, `cpuTempFile`, `readMilliCelsius`,
  `allWritable`, `nbfcRuns`, `dmi`.

The rules:

- **Never block**: your functions run on solwindd's main thread. Programs and sockets go through `QProcess` / Qt
  sockets asynchronously (the SDK's `CommandQueue`).
- **Only your driver's files**, found under `paths()`; never a path from a setting or a client.
- **A lowest speed** safe for the hardware; never above the driver's top value.
- **Hand the fans back**: `releaseAll` and `handBackCommand` leave them on the firmware's automatic.
- **Report what really happens**: `autoControl` and `target` from the driver, not from what you sent.
- **Don't throw.**
- A comment at the top of the main file: what it writes and why that is safe.

Start from `HP/hp-wmi-rgb-zones` (a light with its own file format, ~30 lines) and `NBFC/nbfc`.

## Where plugins are loaded from

At start, by brand (`HP/hp-wmi-fan.so`, `ASUS/asus-fan.plugin.json`; the id is the path without its ending), in this
order: `/etc/solwind/plugins` (the fan helper's, JSON only), `<prefix>/lib/solwind/plugins`,
`~/.local/share/solwind/plugins`. The first copy of an id wins; a later one is reported as loaded already.
For the fans, the fan helper's plugins are asked first, whatever their `priority`: a fan plugin of your folder (NBFC's,
turned on again) only drives the fans when none of the helper's finds its hardware, even while the helper's can't
write yet (not allowed, untested: the fans stay with the firmware and `Fans.WriteBlocked` says what to do). To use
another fan plugin, take the helper's out: `solwind helper remove <Brand>/<name>`. `solwind plugins` says so.

A file is **not loaded** (and `PluginFailures` says why) if it is a link, if another user could change it or a
folder above it, if a C++ plugin was built for another Solwind (`solwind plugin update` builds it again), or if a JSON
plugin has a mistake. `solwind plugin disable <id>` turns one off. After any change: `solwind restart`.
