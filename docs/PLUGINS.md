# Writing a Solwind plugin

A plugin tells solwindd how one laptop family's drivers work: which files hold the fans' speeds and how they are
written, which keyboard light is whose. Everything else - curves, profiles, max fan, the safety limit, checking that a
speed took, handing the fans back when solwindd quits or crashes, the D-Bus API - is solwindd's and comes for free.

There are two kinds:

- **A JSON plugin**: one `.plugin.json` file that describes the driver's files. No C++, nothing to build. Enough for a
  fan driver with the usual hwmon files (`pwm1`, `pwm1_enable`, ...) and for keyboard lights of the kernel's LED class.
- **A C++ plugin**: a small shared library built against Solwind's SDK, for everything else (a service such as NBFC, a
  socket protocol such as OpenRGB, firmware curves, anything odd).

What JSON can't do yet: a JSON fan plugin needs a kernel driver that offers the fans as hwmon files (`pwm<N>`,
`pwm<N>_enable`). Many laptops have no such driver: their fans are set in the embedded controller (EC), and there the
NBFC plugin (with an NBFC config for the laptop) is the way. How many laptops that is, I haven't measured. Fan curves
kept by the firmware (`pwm<N>_auto_point*`) and on/off files (MSI's `cooler_boost`) aren't in JSON yet either.

Start with JSON; you can always move to C++ later, the id and the users' saved settings stay.

## Where plugins live

solwindd loads plugins at start from `/etc/solwind/plugins` (the fan helper's, see below), `~/.local/share/solwind/plugins`
and `<prefix>/lib/solwind/plugins`, by brand:
`HP/hp-wmi-fan.so`, `ASUS/asus-fan.plugin.json`. The id is that path without its ending (`ASUS/asus-fan`). A plugin
file is **not loaded** (and `PluginFailures` on D-Bus says why) when:

- it is a link, or another user could change it or a folder it is in;
- a C++ plugin was built for another Solwind (another SDK: `solwind plugin update` builds it again);
- a JSON plugin has any mistake: an unknown field, a missing one, a path where a file name belongs. The message names
  the field.

`solwind plugin disable <id>` turns one off without deleting it. Lower `priority` is asked first; the first fan plugin
that finds its hardware drives the fans, the others stay unused. After installing or changing a plugin, restart
solwindd (`solwind quit`, then `solwind start`).

## Trust levels

Every fan plugin says how far it was tried:

| `trust` | solwindd |
|---|---|
| `readOnly` | only reads (temperatures, speeds); every change is refused, saying so |
| `untested` | only reads, like `readOnly`: the plugin is finished, but nobody ran it on real hardware yet. A change is refused with how to test it. On your own laptop, `solwind helper test <id>` lets it write for 2 hours while you test it (`solwind plugin test <id>` for one outside the helper) |
| `writeTested` | writes, on the boards in `testedBoards` (untested on any other). Only for a plugin someone ran on that hardware and watched: the speeds took, automatic came back, the RPM followed |

Don't mark a plugin `writeTested` for a board you haven't tested it on; testing it is what `solwind helper test` is
for: it leaves the file as it is, asks for your password, and the helper lets it write for 2 hours, never past a
reboot (its mark is in `/run/solwind/testing`); `solwind helper test <id> off` ends it sooner. solwindd says at every
start (log and notification) that an untested plugin drives your fans. For a plugin outside the helper
`solwind plugin test <id>` marks it next to the file until `solwind plugin test <id> off` (or a new version of it is
installed: that one is untested again). A C++ plugin is tested this way only if it has a hand-back for a crash. Clients see it as `Trust` = `testing` on
`/solwind/Fans`. A plugin goes into the catalog as `untested` until someone with the hardware reports back.

## JSON plugins

### Starting from this laptop

```sh
solwind plugin probe --out ~/drafts     # a draft for every hwmon fan driver here: ~/drafts/<Brand>/<name>.plugin.json
solwind plugin check ~/drafts/HP/hp-fan.plugin.json
```

`probe` only reads `/sys`. It writes the draft from what the files say and the kernel's meaning of them
(`Documentation/ABI/testing/sysfs-class-hwmon`: `pwm<N>` 0–255, `pwm<N>_enable` 0 full speed, 1 manual, 2 and up
automatic), and lists apart what it couldn't know:

- `minPercent` is 100 in the draft: while Solwind drives them the fans never go below full speed. The lowest speed
  your fans really run at can't be read from the files; find it (watch the RPM) and lower it to that.
- `auto` is what the mode file says when you run it. Run it with nothing driving the fans (Solwind quit, no other fan
  program): otherwise it can't tell, writes 2, and says so.
- `match` names only your board; `trust` is `untested`.
- `rpm` is the `fan<N>_input` next to `pwm<N>`: the usual pairing, not a rule. Set one fan faster than the others and
  watch which RPM follows.

It also drafts the keyboard light Solwind's detection picks (`*:kbd_backlight`, such as `hp::kbd_backlight` or `rgb:kbd_backlight`, or the zone lights of one keyboard):
colour if it has `multi_intensity` with red, green and blue, brightness if it has `brightness`, only for its driver.
`tested` and `effectsTested` stay empty until you watched it work (software effects write many times a second). A
keyboard plugin goes into `~/.local/share/solwind/plugins/<Brand>/`, not to the fan helper; writing it needs the
keyboard permission (the Keyboard page's **Grant permission**). hp-wmi's `rgb_zones` and keyboards with a USB protocol
of their own can't be JSON (OpenRGB or a C++ plugin).

`check` reads a file the way solwindd does and says what it finds here: whether the match fits, the driver folder (or
which files it lacks), the mode files and speeds now, the lowest speed it would write, the trust on this board, and
whether the fan helper has the same file installed; for a keyboard plugin, the lights it takes here. Exit codes: 0
valid and it finds its hardware here, 1 not valid, 3 valid but not for this laptop.

### A fan plugin

[`examples/plugins/HP/hp-wmi-fan.plugin.json`](examples/plugins/HP/hp-wmi-fan.plugin.json) describes HP Victus /
Omen fans (the C++ plugin `HP/hp-wmi-fan` as JSON):

```json
{
    "solwind": 1,
    "id": "HP/hp-wmi-fan",
    "kind": "fan",
    "version": "1.0.0",
    "module": "hp-wmi (hp-wmi-fan-and-backlight-control)",
    "priority": 60,
    "description": "HP Victus and Omen fans through the hp-wmi driver's pwm1 and pwm2",
    "fan": {
        "trust": "untested",
        "hwmon": { "name": "hp" },
        "mode": { "file": "pwm1_enable", "manual": 1, "auto": 2 },
        "fans": [
            { "name": "CPU Fan", "pwm": "pwm1" },
            { "name": "GPU Fan", "pwm": "pwm2" }
        ],
        "pwmMax": 255,
        "minPercent": 42,
        "temperature": "cpu",
        "configId": "HP {board_name}",
        "conflicts": ["nbfc"]
    }
}
```

Every field:

| Field | | |
|---|---|---|
| `solwind` | required | `1`: the schema version |
| `id` | required | `<Brand>/<name>`, the same as its place in the plugin folder |
| `kind` | required | `fan` or `keyboard` |
| `version` | required | the plugin's own version |
| `description`, `module` | | one line; the driver it is for |
| `priority` | | lower is asked first (default 100) |
| `fan.trust` | required | see "Trust levels" |
| `fan.testedBoards` | with `writeTested` | the boards (`/sys/class/dmi/id/board_name`) it was tested on: `writeTested` there, `untested` on every other board. Not allowed with another trust |
| `fan.match.dmi` | | `{ "<field>": ["<value>", ...] }`: only on laptops whose `/sys/class/dmi/id/<field>` is one of the values (`sys_vendor`, `product_name`, `board_name`, ...). Every field listed must match |
| `fan.hwmon.name` | required | the driver's hwmon name (`cat /sys/class/hwmon/hwmon*/name`) |
| `fan.hwmon.files` | | more files the driver must have; the mode and pwm files are required anyway |
| `fan.mode.file` | required | the file that switches between manual and automatic: `pwm<N>_enable`, or `pwm{n}_enable` if every fan has its own (`{n}` = 1, 2, ...); with a fixed number, one file switches all fans |
| `fan.mode.manual`, `fan.mode.auto` | required | the values (0–9) for manual and automatic |
| `fan.fans` | required | 1–8 fans: `name`, `pwm` (the file with its speed: `pwm<N>` or `fan<N>_target`, the kernel's hwmon fan files; nothing else can be written), `rpm` (optional: its `fan<N>_input`. A fan asked for half its speed or more that reads 0 RPM for 15 s is put back on automatic and the user is told: the driver may not take speeds on that laptop, or the fan is stuck. Give it whenever the driver has one, after checking which fan it is) |
| `fan.pwmMax` | | the speed file's top value (default 255) |
| `fan.minPercent` | required | 0–100: a speed is never written below this. Find out the lowest speed your fans really run at; `0` only if 0 is safe on this driver |
| `fan.temperature` | | `cpu` (coretemp / k10temp, the default) or a file in the driver's folder (millidegrees) |
| `fan.configId` | | the name fan settings are saved under (default: the id); `{board_name}` and other DMI fields are filled in |
| `fan.conflicts` | | `["nbfc"]`: no speeds while the NBFC service runs (both would drive the same fans) |
| `fan.firmwareTakesOver` | | `true`: if the mode file reads `auto` by itself while Solwind set a speed (read well, and not on the first reading after the driver came back), the firmware took the fans on purpose (a power profile change, a key): solwindd sets them to Auto and tells the user instead of writing again. Default `false`: written again |

What solwindd does with it: it finds the first `hwmon<n>` with that name and every file, writes `manual` to the mode
file before a speed and `auto` to go back, and a speed as `percent × pwmMax / 100` (never below `minPercent`). With one
mode file for all fans, a fan set to Auto next to one with a speed runs at the highest speed asked (some firmwares stop
a fan left on its own there). The hand-back after a crash writes `auto` to every mode file, and a mode file left on
manual by a solwindd that died is set back to automatic at start (both only for `writeTested`: a plugin that only
reads never takes the fans, and a manual mode may be another program's). Before every write and every reading it
checks that the folder is still that driver's (its `name`): a reloaded driver can come back as another `hwmon<n>`,
and its old number can be another driver's.

### A keyboard plugin

```json
{
    "solwind": 1,
    "id": "MSI/msi-ec-keyboard",
    "kind": "keyboard",
    "version": "1.0.0",
    "keyboard": {
        "backend": "led-mono",
        "lights": "named",
        "name": "msiacpi::kbd_backlight",
        "rgb": false
    }
}
```

| Field | | |
|---|---|---|
| `keyboard.backend` | required | the kind of light clients see as `Backend` (`led-rgb`, `led-mono`, ...: a-z, 0-9, -) |
| `keyboard.lights` | required | which light: `single` (the one keyboard light found), `zoned` (several zone lights of one keyboard), `named` (the light called `name`) |
| `keyboard.name` | for `named` | the LED's name in `/sys/class/leds` |
| `keyboard.driver` | | only lights of this driver |
| `keyboard.rgb` | | `true`: colour through `multi_intensity` (red, green, blue); `false` (default): brightness only |
| `keyboard.brightness` | | `false` if the light has no brightness file (default `true`) |
| `keyboard.tested`, `keyboard.effectsTested` | | drivers it was tested with; software effects (breathing, colour cycle) write many times a second and run only where `effectsTested` lists the driver |
| `keyboard.atStart` | | when the saved colour is written again at start: `never` (default), `whenStaticAndOn`, `always` |

More in [`examples/plugins/`](examples/plugins/). A test reads every file there, so they are always valid.

### Trying it

1. Put the file in place and restart solwindd:

   ```sh
   mkdir -p ~/.local/share/solwind/plugins/ASUS
   cp asus-fan.plugin.json ~/.local/share/solwind/plugins/ASUS/
   solwind restart
   busctl --user get-property --json=pretty solwind.Daemon /solwind solwind.Daemon PluginFailures
   solwind status
   ```

   Or from a folder laid out like the plugin repository (`<folder>/ASUS/asus-fan/asus-fan.plugin.json`):
   `solwind plugin install --source <folder> ASUS/asus-fan` checks it the way solwindd will and copies it.

2. **Writing: through the fan helper.** Driver files in `/sys` belong to root, and Solwind doesn't give them to your
   user. A fan plugin writes only when it is installed for `solwind-helper` ([HELPER.md](HELPER.md)), the small root
   service that is the only writer: it checks the same file, keeps every speed at or above `minPercent`, takes the
   fans back to automatic as soon as solwindd goes or stops answering, and runs them at 100% at its temperature limit.
   A plugin in `~/.local/share/solwind/plugins` only reads (unless an older udev rule left the files to you).

   ```sh
   sudo systemctl enable --now solwind-helper.socket   # once
   solwind helper allow                                # once: your user may write through it
   solwind helper install ./asus-fan.plugin.json       # checked and copied to /etc/solwind/plugins, nothing built
   solwind restart
   ```

   `solwind helper remove ASUS/asus-fan` takes it away. Each of these asks for your password.

3. **Without touching real fans**, against a fake `/sys`, on a D-Bus session of its own (so it doesn't meet your
   running solwindd), with its own settings and runtime folders. In a Solwind checkout:

   ```sh
   f=/tmp/fake; h=$f/sys/sys/class/hwmon/hwmon3
   mkdir -p $h $f/plugins/HP $f/config $f/run $f/nbfc
   echo hp > $h/name; echo 2 > $h/pwm1_enable; echo 0 > $h/pwm1; echo 0 > $h/pwm2
   cp docs/examples/plugins/HP/hp-wmi-fan.plugin.json $f/plugins/HP/
   touch $f/plugins/HP/hp-wmi-fan.testing         # what `solwind plugin test` makes: the untested plugin may write
   dbus-run-session -- sh -c "env SOLWIND_SYS=$f/sys SOLWIND_PLUGIN_PATH=$f/plugins XDG_CONFIG_HOME=$f/config \
       SOLWIND_RUNTIME_DIR=$f/run SOLWIND_NBFC_ROOT=$f/nbfc /usr/local/lib/solwind/solwindd 2>/dev/null & sleep 2;
       busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetFan 'ia{sv}' 0 2 mode i 1 fixed d 0.6; sleep 1;
       paste -d' ' $h/pwm1_enable $h/pwm1; busctl --user call solwind.Daemon /solwind solwind.Daemon Quit; sleep 1;
       paste $h/pwm1_enable"
   ```

   It prints `1 153` (manual, 60% of 255) and, after quitting, `2`: the fans went back to automatic. (The fake `/sys` has
   no CPU temperature, so after 15 seconds the safety rule would run the fan at full speed: the try is shorter.)

4. **On the real laptop**, plugged in, with something to watch the temperature and RPM (`sensors`, `watch -n1 cat
   /sys/class/hwmon/hwmon*/fan*_input`): the plugin installed for the helper, `solwind helper test <id>` and
   `solwind restart`, then a fixed low speed, a fixed high one, Auto, `solwind quit` (back to automatic?), and a crash:
   `kill -KILL $(pidof solwindd)` (the helper sees the connection close and puts them back to automatic at once).
   `solwind helper test <id> off` when you are done. If everything did what it should, send it with what you saw and
   your board (`cat /sys/class/dmi/id/board_name`): then it can be `writeTested` with that board in `testedBoards`.

## C++ plugins

A plugin is a folder `<Brand>/<name>/` in the [Solwind-plugins](https://github.com/kerimozgurtukenmez/Solwind-plugins)
repository, its own CMake project:

```
HP/hp-wmi-keyboard/
    CMakeLists.txt       solwind_plugin(HP/hp-wmi-keyboard SOURCES HpWmiKeyboard.h HpWmiKeyboard.cpp)
    plugin.json.in       { "id", "brand", "module", "kind", "version", "priority", "description", "sdk": "@SOLWIND_SDK_ID@" }
    Plugin.cpp           the class solwindd loads (QObject + SolwindPlugin, Q_PLUGIN_METADATA)
    HpWmiKeyboard.h/.cpp the plugin itself
```

The SDK is installed with Solwind: headers in `<prefix>/include/solwind`, the CMake package `SolwindSdk`
(`find_package(SolwindSdk)` gives `solwind_plugin()`), the library `libsolwind-sdk.so`. Build by hand:

```sh
cmake -S HP/hp-wmi-keyboard -B build -DCMAKE_PREFIX_PATH=/usr/local && cmake --build build
solwind plugin install --source . HP/hp-wmi-keyboard
```

The interfaces (each header explains every function):

- `plugins/SolwindPlugin.h`: the file's entry point, `createFan(host, parent)` (return `nullptr` when this laptop
  doesn't have your hardware) and `keyboardPlugins()`.
- `plugins/FanPlugin.h`: reading (`fans()`, `temp()`, `running()`, `readOnly()`, a read every `interval()` ms with
  `statusRead` after it) and three commands: `setPercent`, `setAuto`, `releaseAll`, carried out in order, each
  answering once. `trust()`, `blockedReason()` (why speeds can't be written now, in the user's language),
  `handBackCommand()` (what the service runs after a crash: no shell unless you call `sh` yourself, so quote
  carefully), and the `handedBack` signal (the firmware took the fans back on purpose). Optional: `service()` for a
  fan service with configs (`plugins/FanService.h`, NBFC's).
- `plugins/KeyboardPlugin.h`: `match()` takes the lights detection found, `writable()`, `format()` / `colorValue()`
  for how a colour is written. solwindd does every write itself.
- `plugins/PluginHost.h`: `t("English text")` in the user's language, `paths()` (always build `/sys` paths with
  `paths().sys("/class/hwmon")`, so the tests' fake `/sys` works).
- `plugins/Sysfs.h`: what fan plugins need again and again: `sysfs::readText`, `readInt`, `write`, `findHwmon(paths,
  name, files)`, `cpuTempFile`, `readMilliCelsius`, `allWritable`, `nbfcRuns`, `dmi`.

The rules:

- **Never block.** Your functions run on solwindd's main thread. A driver file is fine; a program or a socket goes
  through `QProcess` / Qt's sockets asynchronously (the NBFC plugin uses the SDK's `CommandQueue` for that).
- **Only your driver's files**, found under `paths()`, never a path from a setting or a client.
- **Keep a lowest speed** that is safe for that hardware, and never write above the driver's top value.
- **Hand the fans back**: `releaseAll` and `handBackCommand` must leave them on the firmware's automatic.
- **Say what really happens**: `autoControl` and `target` from what the driver reports, not from what you sent, so
  solwindd notices a command that didn't take.
- **Don't throw.** An exception while the plugin is made marks it "not loaded"; later ones can't be caught.
- A header comment at the top of the main file: what it writes and why that is safe.

Look at `HP/hp-wmi-fan` (a hwmon driver, ~200 lines) and `HP/hp-wmi-keyboard` (a keyboard light, ~20 lines) first.

## Sending a plugin

1. Fork [Solwind-plugins](https://github.com/kerimozgurtukenmez/Solwind-plugins) and add your folder
   `<Brand>/<name>/`: for JSON, `<name>.plugin.json` alone (start from `solwind plugin probe`, then `solwind plugin
   check` it); for C++, the files above.
2. Open a pull request there. Say which laptops (model, board name: `cat /sys/class/dmi/id/board_name`), which kernel
   driver and version, what you tested and how (the steps in "Trying it"), and attach a `solwind report`. A plugin
   nobody ran on hardware is welcome too: as `untested` it only reads, and someone else can test it later.
3. Once it is merged, the catalog in the Solwind repository gets an entry (`plugin-catalog.json`), pinned to that
   commit, so `solwind plugin install <id>` finds it:

   ```json
   {
       "id": "<Brand>/<name>",
       "kind": "fan",
       "description": "<one line: whose fans, through which driver>",
       "tested": "<the model it was tested on>",
       "commit": "<the full commit id in Solwind-plugins>",
       "fits": { "vendors": ["<part of sys_vendor>"], "paths": ["/sys/devices/platform/<the driver's device>"] }
   }
   ```

   A JSON fan plugin from the catalog goes to the fan helper by its name: `solwind helper install <Brand>/<name>`
   downloads it as you at that commit, checks it (`solwind-plugin fetch`: JSON only, a fan plugin, valid) and gives
   only its text to the helper. A JSON keyboard plugin is `solwind plugin install <Brand>/<name>`, as any other.

   `fits` is how `solwind plugins` tells a user it fits their laptop. Every kind listed must match, one entry of each
   is enough: `vendors` (`/sys/class/dmi/id/sys_vendor` contains it, any case), `paths` (it exists, under `/sys/`),
   `programs` (it is on PATH), `leds` (a light whose name matches `name`, `*` allowed, and of `driver` if given).
   `tested` names what it was tested on; leave it out if nothing yet.

What a review looks at: that nothing outside your driver's files is written, the lowest speed, that every way out
(quit, crash, an error halfway) leaves the fans on automatic, that `trust` matches what was really tested, and that
the texts are plain.
