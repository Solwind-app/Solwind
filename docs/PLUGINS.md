# Writing a Solwind plugin

A plugin is one JSON file, without code. It tells solwindd how one laptop family's drivers work: which files hold the
fans' speeds, which keyboard light is whose. Everything else comes from solwindd: curves, profiles, max fan, the safety limit, checking that a speed
took, handing the fans back when it quits or crashes, and the D-Bus API every UI uses.

Which plugins there are and which boards they work on: [HARDWARE.md](https://github.com/Solwind-app/Solwind-plugins/blob/main/HARDWARE.md).

## Which kind you need

Solwind doesn't talk to the hardware itself: it uses what a kernel driver offers, in `/sys` but for one. So the question is what
your laptop's driver offers:

| Your laptop has | You need |
|---|---|
| a fan driver in `/sys/class/hwmon/hwmon*/` with one of these: `pwm1` and `pwm1_enable`; `fan1_target`; `fan1_boost`; `pwm1_auto_point1_pwm` and `pwm1_enable` | **a fan plugin** (*Ways to set a fan* below) |
| `cooler_boost` in `/sys/devices/platform/<driver>` (msi-ec) | the same, with full speed only |
| a Clevo body (also sold as TUXEDO, Monster, ...) and `/dev/tuxedo_io` of the [tuxedo-drivers](https://gitlab.com/tuxedocomputers/development/packages/tuxedo-drivers) | the same, with `"interface": "clevo"` (*A Clevo* below). Not for Uniwill bodies, which have that device too |
| any other driver with a device in `/dev` and commands of its own (ioctl) instead of files | nothing yet: a plugin can't name a device or a command, each such driver has to be added to Solwind itself. Please open an issue with a link to its source |
| a keyboard light in `/sys/class/leds` (`*:kbd_backlight`, its zones `*:kbd_backlight_zone<N>`, `*:kbd_zoned_backlight-<name>`, `*:kbd_backlight-<name>`) | **a keyboard plugin** |
| fans only in the embedded controller (no such files; most older laptops) | [NBFC](https://github.com/nbfc-linux/nbfc-linux) with a config for your laptop, and the `NBFC/nbfc` plugin. Nothing to write for Solwind |
| a USB keyboard with a protocol of its own | the `OpenRGB/openrgb` plugin if [OpenRGB](https://openrgb.org) supports it. Nothing to write for Solwind |
| anything else (another fan service, a curve without a way back, files of another kind) | nothing yet: please open an issue. It needs an addition to Solwind itself, then a JSON plugin can use it |

The fan files in `/sys` belong to root and only the [fan helper](HELPER.md) writes them, by the same JSON file.

## 1. Draft it from your laptop

```sh
solwind plugin probe --out ~/drafts          # only reads /sys; one draft per fan driver and keyboard light
solwind plugin check ~/drafts/ASUS/asus-fan.plugin.json
```

`probe` writes what the files say and lists apart what it couldn't know. Before you use a fan draft:

- **`minPercent`** is 100 in the draft, so the fans never run slower than full speed. Leave it: `solwind plugin measure`
  finds the lowest speed your fans really run at, once the plugin is installed (*The lowest speed* below).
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
        "unsafeBoards": ["8A3D", "8C2F", "8D2F", "8DD0"],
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
| `fan.driverKnowsBoards` | | (Solwind 1.3.0) `true`, with `writeTested`: the kernel driver has these speed files only on the boards it supports, so the driver's own list decides and the plugin writes on all of them. Only after reading that in the driver's source (`hp-wmi`: a list of boards; a driver that shows the files on any laptop is none of these). Every fan needs `rpm` (in the same folder, so no `rpmHwmon`), and the plugin fits only where those files are too: they show a fan that stands still. A board that ignores the speeds while its firmware keeps the fans turning doesn't show |
| `fan.unsafeBoards` | | (1.3.0) boards it only reads on, tested or not: where the driver's own automatic is known to stop the fans, handing them back is not safe |
| `fan.match.dmi` | | `{ "<field>": ["<value>", ...] }`: only where `/sys/class/dmi/id/<field>` is one of the values; every field listed must match |
| `fan.hwmon.name` | required (or `platform` or `interface`) | the driver's hwmon name (`cat /sys/class/hwmon/hwmon*/name`) |
| `fan.hwmon.files` | | more files the driver must have |
| `fan.platform` | instead of `hwmon` | (1.3.0) the files are in `/sys/devices/platform/<name>`. Only with `cooler_boost` |
| `fan.interface` | instead of `hwmon` | (1.6.0) `clevo`, the only one: the fans have no files, Solwind knows how to reach them (*A Clevo* below) |
| `fan.rpmHwmon` | | (1.3.0) the `rpm` files are in the folder of this other hwmon driver (ASUS: the curves are in `asus_custom_fan_curve`, the speeds in `asus`) |
| `fan.mode.file` | this or `zeroIsAutomatic`; neither with `interface` | the manual/automatic switch: `pwm1_enable` (one file for every fan) or `pwm{n}_enable` (one per fan: `{n}` is 1 for the first fan of the list, 2 for the second, so their speed files must be numbered the same) |
| `fan.mode.manual`, `fan.mode.auto` | with `mode` | its values (0–9) |
| `fan.mode.reset` | with a curve | the value that brings the firmware's own curve back and is automatic too (ASUS: 3) |
| `fan.zeroIsAutomatic` | instead of `mode` | `true`: there is no switch, 0 in the speed file is automatic. Only with `fan<N>_target`, `fan<N>_boost` and `cooler_boost` (`off`) |
| `fan.fans` | required | 1–8 fans: `name`, `pwm` (the speed file, see *Ways to set a fan*; nothing else can be written), `rpm` (`fan<N>_input`, optional but give it: a fan asked for half speed or more that reads 0 RPM for 15 s goes back to automatic and the user is told), `optional` (1.3.0; `true`: only some laptops have this fan. The list ends at the first optional one that isn't there, so they come last) |
| `fan.pwmMax` | | the speed file's top value (default 255). Not with `fan<N>_target`: the driver's `fan<N>_max` is; not with `cooler_boost` |
| `fan.minPercent` | required, not with `cooler_boost` | 0–100: no speed is written below this. `0` only if 0 is safe on this driver |
| `fan.temperature` | | `cpu` (coretemp / k10temp / zenpower, default) or a file in the driver's folder (millidegrees) |
| `fan.configId` | | the name fan settings are saved under (default: the id); `{board_name}` and other DMI fields are filled in |
| `fan.conflicts` | | `["nbfc"]`: no speeds while NBFC's service runs |
| `fan.firmwareTakesOver` | | `true`: when the mode file turns to `auto` by itself, the firmware took the fans on purpose (a power profile change); solwindd sets them to Auto and tells the user instead of writing again |

solwindd finds the first `hwmon<n>` with that name and those files, checks it again before every read and write (a
reloaded driver can come back as another number) and goes back to automatic whenever a write fails halfway. With one
mode file for all fans, a fan on Auto next to a driven one runs at the highest speed asked.
A driver whose mode file says `auto` although it refused that write is not believed; only when solwindd died too, wrote the
fans itself (no fan helper) and the hand-back after it was refused three times, nothing remembers it.

#### Ways to set a fan

The name of the speed file says which one it is; all fans of a plugin use the same.

| `pwm` | 60 % is written as | Back to automatic | Kernel driver |
|---|---|---|---|
| `pwm<N>` | `manual` to the mode file, then 60 % of `pwmMax` | `auto` to the mode file | most: hp-wmi, acer-wmi, thinkpad_acpi, cros_ec, dell_smm |
| `fan<N>_target` | 60 % of the driver's `fan<N>_max`, in RPM, never below its `fan<N>_min`, rounded up to a multiple of its `fan<N>_div` | 0 (`zeroIsAutomatic`), or a mode file | lenovo-wmi-other |
| `fan<N>_boost` | 60 % of `pwmMax`, *added* to the speed the firmware chose: `minPercent` 0 is as slow as automatic, never slower | 0 (`zeroIsAutomatic`) | alienware-wmi |
| `cooler_boost` | nothing: it only knows full speed (`on`). Only max fan works: Fixed and Curve can't be set, and as Solwind drives no fan otherwise, its safety limit has nothing to act on | `off` (`zeroIsAutomatic`) | msi-ec, out of the kernel's tree |
| `pwm<N>_auto_point{p}_pwm` | 60 % of `pwmMax` to every point of the firmware's curve (`{p}` = 1, 2, ...; the temperatures stay), then `manual` | `reset`, `manual`, `reset`: the factory curve is read, applied, and left to the firmware | asus-wmi |
| `fan1` to `fan3`, with `"interface": "clevo"` | 60 % of 255, together with the other fans' speeds, never below 25 % | the driver's automatic command | tuxedo_io, out of the kernel's tree |

Only the first one has run on a real laptop (HP). The others were written from the kernel's sources;
[`Lenovo/lenovo-wmi-fan`](https://github.com/Solwind-app/Solwind-plugins/blob/main/Lenovo/lenovo-wmi-fan/lenovo-wmi-fan.plugin.json),
[`Alienware/alienware-fan-boost`](https://github.com/Solwind-app/Solwind-plugins/blob/main/Alienware/alienware-fan-boost/alienware-fan-boost.plugin.json),
[`MSI/msi-fan`](https://github.com/Solwind-app/Solwind-plugins/blob/main/MSI/msi-fan/msi-fan.plugin.json) and
[`ASUS/asus-fan-curve`](https://github.com/Solwind-app/Solwind-plugins/blob/main/ASUS/asus-fan-curve/asus-fan-curve.plugin.json) are `untested`: if you have such a laptop, a
test and a report is what they need.

A curve is only for a driver that can bring its factory curve back (`reset`): on others the points you write *are* the
firmware's curve from then on, and "automatic" would run your last speed at every temperature.

#### A fan service

`"fan": { "service": "nbfc" }` and nothing else in it: the fans are set through NBFC's own command and root service. That is
all of the `NBFC/nbfc` plugin; the code for it is in Solwind. It goes to your home folder (`solwind plugin install`), not to
the fan helper.

### A keyboard plugin

```json
{
    "solwind": 1,
    "id": "MSI/msi-ec-keyboard",
    "kind": "keyboard",
    "version": "2.0.0",
    "keyboard": { "backend": "led-mono", "lights": "named", "name": "msiacpi::kbd_backlight" }
}
```

| Field | | |
|---|---|---|
| `keyboard.backend` | required | the kind clients see as `Backend` (`led-rgb`, `led-mono`, ...: a-z, 0-9, -) |
| `keyboard.lights` | required | `single` (the one keyboard light found), `zoned` (the zone lights of one keyboard; tuxedo-drivers' three zone Clevo from Solwind 1.6.0), `named` (the light called `name`). Two that aren't in `/sys/class/leds`, each with no other field than `backend` and the one named here: `rgbZones` (with `driver`: the `rgb_zones` files of some hp-wmi modules) and `openrgb` (a keyboard of the OpenRGB server on this computer) |
| `keyboard.name` | for `named` | the LED's name in `/sys/class/leds` |
| `keyboard.driver` | | only lights of this driver |
| `keyboard.rgb` | | `true`: it has a colour, written to `multi_intensity` (unless `colorFormat` says otherwise); `false` (default): brightness only |
| `keyboard.colorFormat` | | (Solwind 1.6.0) `asus-mode`, with `rgb`: the colour of an ASUS TUF keyboard, written to its `kbd_rgb_mode` as `0 0 R G B 0` (apply, static; never saved to the BIOS). No `effectsTested` with it |
| `keyboard.brightness` | | `false` if the light has no brightness file (default `true`) |
| `keyboard.tested`, `keyboard.effectsTested` | | the drivers it was tested with; software effects (they write many times a second) run only where `effectsTested` lists the driver |
| `keyboard.atStart` | | when the saved colour is written again at start: `never` (default), `whenStaticAndOn`, `always` |

An `asus-mode` colour can't be read back: until you choose one, Solwind calls it unknown (give such a plugin `atStart`
`always`). On some TUF models the write is accepted and the light doesn't change, which Solwind can't see: their light is
another device ([asusctl#284](https://github.com/OpenGamingCollective/asusctl/issues/284),
[#470](https://github.com/OpenGamingCollective/asusctl/issues/470)).

An older Solwind doesn't load a plugin with a field it doesn't know; in the catalog, give it `"needs": "1.6.0"`.

More in [Solwind-plugins](https://github.com/Solwind-app/Solwind-plugins). No plugin comes with Solwind itself.

### Trust

| `trust` | solwindd |
|---|---|
| `readOnly`, or a board in `unsafeBoards` | only reads; every change is refused, saying so |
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

1. `solwind fan all fixed 30`, then `fixed 80`: the RPM follows, both ways. (Never below `minPercent`: with the draft's 100
   it can't follow. Measure first, *The lowest speed* below.)
2. `solwind fan all auto`: the firmware takes over again.
3. `solwind quit`: back to automatic.
4. A crash: `kill -KILL $(pidof solwindd)`: back to automatic at once.

`solwind helper test <id> off` when you are done.

#### A Clevo

```json
"fan": {
    "trust": "untested",
    "match": { "dmi": { "board_name": ["<yours>"] } },
    "interface": "clevo",
    "fans": [ { "name": "CPU Fan", "pwm": "fan1" }, { "name": "GPU Fan", "pwm": "fan2" } ],
    "minPercent": 100,
    "conflicts": ["nbfc"]
}
```

- It fits only where the driver itself says that the laptop is a Clevo.
- `match`, `minPercent`, `conflicts`, `configId` and `trust` are as everywhere; `hwmon`, `platform`, `mode`, `zeroIsAutomatic`, `pwmMax`,
  `temperature`, `firmwareTakesOver`, and a fan's `rpm` and `optional` are refused.
- Only the [fan helper](HELPER.md#a-clevos-fans) can read or write it: in your own plugin folder it shows nothing. Untested it
  only reads.
- A fan's speed is shown in percent, never in RPM: the driver tells none. So nobody notices a fan that stands still,
  `solwind plugin measure` refuses, and no source says which speed is slow enough and still safe: leave `minPercent` at
  100 until the laptop's maker or a test with your own eyes and ears says otherwise.
- On a board whose name starts with `V7`, but for `V7xxTUx`, or can't be read, it only reads: there may be a fourth fan the driver doesn't tell of
  ([why](HELPER.md#a-clevos-fans)).
- All fans run together: one on Auto beside a driven one runs at the highest speed asked.
- The temperature is the CPU's or the channel's own, whichever is higher.
- Don't run TUXEDO Control Center next to it: it writes the same fans, and Solwind doesn't notice it.

### The lowest speed

(Solwind 1.5.0) With the plugin installed for the helper and its test running (above):

```sh
solwind quit                                        # one program at a time drives the fans
solwind plugin measure ./asus-fan.plugin.json       # the file you installed
```

It says what it does and asks. Then all fans run at 100 %, and 10 % slower every 15 seconds, at the lowest down to 30 %, while
it reads their RPM; a single 0 RPM and that speed is out. The result is one step above the slowest speed at which all of them
turned, so never below 40. If automatic lets them stop, it also tries whether they start again at that speed. Where it didn't
see every fan start from a standstill, the result is at least 50: solwindd hands back a fan that stands still at 50 % or more,
and below that nobody would notice. At the end the result is held for 2 more minutes, for a fan that stops only after a
while; if one does, a step more is tried. After your yes it changes the number of `minPercent` in the file
and nothing else; `trust` stays `untested`. Install the file again for the helper to use it.

Leave the laptop plugged in, idle and awake for the 3 to 10 minutes, and listen: Ctrl+C gives the fans back at any time. If a
fan stops, all go to 100 % at once; at 75 °C too. The fan helper watches this by itself
([HELPER.md](HELPER.md#measuring-the-lowest-speed)); after a measurement it allows the next one a minute later.

There is no result when a fan doesn't follow the speeds, doesn't turn again, or its RPM can't be read. It works for `pwm<N>`
files with an `rpm` file of its own for every fan. Without `rpm` leave `minPercent` at 100: nobody would notice a fan that stands still.

**Without real fans**, against a fake `/sys` and a D-Bus session of its own (in a Solwind-plugins checkout):

```sh
f=/tmp/fake; h=$f/sys/sys/class/hwmon/hwmon3
mkdir -p $h $f/plugins/HP $f/config $f/run $f/nbfc
echo hp > $h/name; echo 2 > $h/pwm1_enable; echo 0 > $h/pwm1; echo 0 > $h/pwm2
cp HP/hp-wmi-fan/hp-wmi-fan.plugin.json $f/plugins/HP/
dbus-run-session -- sh -c "env SOLWIND_SYS=$f/sys SOLWIND_PLUGIN_PATH=$f/plugins XDG_CONFIG_HOME=$f/config \
    SOLWIND_RUNTIME_DIR=$f/run SOLWIND_NBFC_ROOT=$f/nbfc /usr/local/lib/solwind/solwindd 2>/dev/null & sleep 2;
    busctl --user call solwind.Daemon /solwind/Fans solwind.Fans SetFan 'ia{sv}' 0 2 mode i 1 fixed d 0.6; sleep 1;
    paste -d' ' $h/pwm1_enable $h/pwm1; busctl --user call solwind.Daemon /solwind solwind.Daemon Quit; sleep 1;
    paste $h/pwm1_enable"
```

(An untested plugin also needs `touch $f/plugins/<Brand>/<name>.testing`, what `solwind plugin test` makes.) It prints `1 153` (manual, 60 % of 255) and, after quitting, `2` (automatic). The fake `/sys` has no CPU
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
   name. `solwind plugin list --offline` never asks: it shows the list that is here. solwindd itself never goes online.
   Then anyone installs the plugin by name: `solwind helper install <Brand>/<name>` for a fan plugin,
   `solwind plugin install <Brand>/<name>` for the rest (NBFC's too).

A fan plugin the fan helper has is root's, so an update isn't put in by itself: `solwind plugins` and `solwind plugin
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

## Where plugins are loaded from

At start, by brand (`ASUS/asus-fan.plugin.json`; the id is the path without its ending), in this
order: `/etc/solwind/plugins` (the fan helper's), `<prefix>/lib/solwind/plugins`,
`~/.local/share/solwind/plugins`. The first copy of an id wins; a later one is reported as loaded already.
For the fans, the fan helper's plugins are asked first, whatever their `priority`: a fan plugin of your folder (NBFC's,
turned on again) only drives the fans when none of the helper's finds its hardware, even while the helper's can't
write yet (not allowed, untested: the fans stay with the firmware and `Fans.WriteBlocked` says what to do). To use
another fan plugin, take the helper's out: `solwind helper remove <Brand>/<name>`. `solwind plugins` says so.

A file is **not loaded** (and `PluginFailures` says why) if it is a link, if another user could change it or a
folder above it, or if it has a mistake. A plugin built by a Solwind before 1.3.0 (a `.so` file) isn't loaded either:
`solwind plugin update` replaces it with its JSON file. `solwind plugin disable <id>` turns one off. After any change: `solwind restart`.
