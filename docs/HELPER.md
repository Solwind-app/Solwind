# solwind-helper: the fan helper

`solwind-helper` is the only Solwind process that writes fan files. It is a small root service, started by systemd
when solwindd first connects to its socket. solwindd (your user) tells it the speeds; the helper keeps its own rules
whatever it is told. Clients never talk to it: they talk to solwindd over D-Bus ([WRITING-A-UI.md](WRITING-A-UI.md)).

NBFC is not involved: it has its own root service. Keyboard lights are written by solwindd after a udev rule
(`solwind kbd allow`), not by the helper.

## Its rules

1. **Only the plugin's files and values.** Only the files a root-owned fan plugin in `/etc/solwind/plugins`
   names, in its driver's folder (checked again before every write). Speeds only as a percentage of the file's top
   value (`pwmMax`, or the driver's `fan<N>_max` for an RPM target), never below the plugin's `minPercent` or the
   driver's `fan<N>_min` (one exception: *Measuring the lowest speed* below); a value that means automatic is never written as a speed. Mode files only its `manual` /
   `auto` / `reset`. A plugin with `"interface": "clevo"` names no file: see *A Clevo's fans* below.
2. **The fans go back when the client goes.** The writing connection holds a *lease*. When it closes (the kernel
   closes it however the process dies) or sends no ping for 15 s, every fan goes back to automatic. solwindd pings only
   after a finished reading and control round, so a stuck solwindd stops pinging. They go back too when NBFC is started
   meanwhile (a plugin with `conflicts`): no speed is written next to it, not even 100 %. Only fans that are all at 100 % for
   the heat stay there until it is cooler. Once given back they are NBFC's: nothing is written there any more.
3. **A hard temperature limit.** The helper reads the plugin's temperature itself. At the limit (`helper.conf`,
   default and at most 95 °C) every fan it set runs at 100 % until it is 3 °C below; no temperature for 15 s does the
   same (0 °C and below or above 125 °C counts as none). A fan whose 100 % can't be written is on automatic, not at
   its last speed, and is tried again each second; the others stay at 100 %. (With one mode file for all fans, like `hp`'s, there are no others: all of
   them go to automatic.) A fan whose "automatic" can't be written may
   still run as before: that too is tried again each second, and until it takes this limit covers it, also when the lease is
   over: at the limit 100 % for all of them, and automatic is tried again only below 60 °C, or 3 °C below a lower limit (on some HP boards it stops the fans at
   first). While 100 % can't be written it is tried in the heat too. solwindd's own limit (70–95 °C, default 90, also watching the
   GPU) acts before it.
4. **One writer.** One connection holds the lease; another gets `busy`.
5. **Who may write:** a user listed in `helper.conf`, with an active login session (`sd_uid_get_state`) to claim.
   The lease ends when that user logs out (neither `active` nor `online`) or is removed from the list.
6. **It looks after the fans it gave back.** For three minutes after a hand-back it reads their RPM and the temperature. If
   all of them stand still at 75 °C or more for 5 s, they run at 100 % until it is below 60 °C, whoever is or isn't
   connected; meanwhile `auto` and lower speeds get `hot`. Asking for automatic again, or a new lease, doesn't start the 5 s over. It does the same for three minutes after it starts, unless `helper.conf` allows nobody. Some HP boards' driver leaves the fans at 0 RPM on automatic
   for up to two minutes. Only for a plugin whose fans have `rpm`.
7. **Trust:** a `writeTested` plugin writes only on a board in its `testedBoards`, or on every board its driver supports if
   it says that the driver decides (`driverKnowsBoards`), never on one in its `unsafeBoards`; anything else only with a test mark (`solwind helper test`),
   which ends after 2 hours and at reboot.

**The trust boundary is the user, not the program.** Any program of an allowed user can claim the lease while nobody
holds it (for example while solwindd restarts); while solwindd holds it, others get `busy` (and while another program holds it, solwindd does: `WriteBlocked` `helper-busy` names it). What such a program can do
is what solwindd can: speeds between the plugin's `minPercent` and 100 %, on that plugin's files only, under the
helper's temperature limit, and the fans go back to automatic when it goes. While an untested plugin's test mark lasts, it
can also measure, with speeds down to 30 % under the rules of the next section. Allow only users whose programs you trust
with that.

### A Clevo's fans

(Solwind 1.6.0; not tried on a real laptop) A plugin with `"interface": "clevo"` drives the fans through `/dev/tuxedo_io`, the
device of TUXEDO's [tuxedo-drivers](https://gitlab.com/tuxedocomputers/development/packages/tuxedo-drivers). The path and the
commands are fixed in Solwind (`fan/ClevoFans.cpp`); the plugin only chooses the channels `fan1` to `fan3`. What was read in the
driver's source (commit `be20bb8`, `src/tuxedo_io/tuxedo_io.c`) decides the rules:

- **Six commands, no other**: is it a Clevo (`R_HWCHECK_CL`), what the three fans do, set the speeds, automatic. The device is
  opened for one command at a time, and only after the kernel says that Clevo's firmware interface is there. If the driver doesn't
  say "Clevo", nothing else is asked or written. Uniwill laptops use the same device with other commands: Solwind has none of them.
- **Only root can open it**, so solwindd asks the helper what the fans do (`read` below), without a lease too. Users in
  `helper.conf` may (and who holds the lease); the firmware is asked at most once a second, whoever asks how often: in between the last
  answer is given again. solwindd never waits for it, its own reading of the CPU's temperature and its control round go on.
- **One command sets every fan**, and nothing in the source shows one on automatic beside another that is driven. So they are
  driven together: a fan on Auto runs at the highest speed asked, and so does a channel of the three the plugin doesn't name.
- **A fourth fan** is always written as 0, as TUXEDO's program does. The driver itself gives it the first fan's speed, but only on the
  board `V7xxTUx` ("Aura Gen5 Intel",
  [aed0802468](https://gitlab.com/tuxedocomputers/development/packages/tuxedo-drivers/-/commit/aed0802468)). The same body under another
  name could be left with a fan that stands still, and nobody would see it. So on every other board whose name starts with `V7`, and where the name can't be read, Solwind only reads
  (`WriteBlocked` `unsafe-board`). A body with four fans whose name says nothing of it isn't noticed.
- **Never below 25 %**, whatever the plugin says: the driver turns less than 12.5 % into 0, a fan that stands still.
- **The driver has no watchdog**: if nobody gives the fans back, they keep their last speed. What gives them back is what this page says
  for every plugin (the lease, the end of the helper, `ExecStopPost`), and before sleep: solwindd holds logind's sleep
  back until the helper has answered that they are on automatic, or for logind's 5 s if it was refused and tries again, and takes the fans again after it. TUXEDO's own program does it before sleep too.
- **The driver hides errors**: it reports success also when the firmware refused. After each command the helper reads the first fan;
  if that says nothing the command counts as failed, and automatic is tried again every second. A firmware that answers and
  yet ignores "automatic" can't be noticed.
- **An older helper** (before 1.6.0) refuses the plugin and doesn't know `read`: solwindd drives nothing and says to restart the
  helper. An older solwindd refuses the plugin file too.
- **No RPM.** Rule 6 and *Measuring the lowest speed* need it, so neither works here. A fan that stands still isn't noticed: only the
  temperature limit protects then. solwindd's log says so.
- **The helper's limit** (95 °C) goes by the CPU's temperature here too, not by the channels' own; solwindd's goes by the hotter one.

A command that never returns stops the helper's event loop like a stuck write does: after 10 s systemd ends it and
`--hand-back` runs. If the firmware itself hangs, that hangs too, and is ended after 10 s (`TimeoutStopSec`): then nobody gives the fans back.

The service sees no devices (`PrivateDevices=yes`) but this one: `BindPaths=-/dev/tuxedo_io` puts it into its private `/dev`, and
`DeviceAllow` lets it be used. If it isn't there when the helper starts, the helper starts without it. A driver loaded or reloaded later isn't seen:
solwindd says so (`no-driver`), and `sudo systemctl restart solwind-helper` helps. If the helper had fans to give back, it does that by itself:
when the driver is loaded (`/sys/class/tuxedo_io`) but its device can't be used for more than 10 s, it ends, however hot it is, with an error, and systemd starts it
again 2 s later (`Restart=on-failure`, `RestartSec=2`) with the new device and the copy in `/run/solwind/held`. That is at most one start in 12 s;
systemd gives up only after 5 in 10 s (its default).

### Measuring the lowest speed

(Solwind 1.5.0) `solwind plugin measure` ([PLUGINS.md](PLUGINS.md#the-lowest-speed)) has to write speeds below the
plugin's `minPercent`: that is what it looks for. A claim with `"measure": true` allows it for that one lease. Not for every
plugin: it must be `untested` and have a test mark, not be on one of its `unsafeBoards`, use `pwm<N>` files, and have an `rpm`
file of its own for every fan; and the temperature must be readable and below 60 °C. Then, whatever the client does:

- **Never below 30 %** (or the plugin's own `minPercent`, if that is lower), and below `minPercent` only after every fan
  was seen turning at 100 % in this lease.
- **A fan that doesn't turn** (or whose RPM can't be read) for 10 s in all while it has a speed: 100 %. A speed it had at any
  moment since the last check counts, also if it is on automatic by then. On automatic the seconds don't go on, but only a
  fan seen turning in 3 checks in a row starts again from 0.
- **75 °C** (or `limit`, if lower), or no temperature for 3 s, on automatic too: 100 % until it is below 60 °C (3 °C below `limit`, if that is lower), then
  automatic, and the lease ends. Not any more after a stop for a fan that doesn't turn: the fans are at 100 % then, and if the
  client puts them on automatic, against heat only what every lease has is left (rule 6 above: 100 % if all of them stand still at 75 °C or more).
- **10 minutes** after the claim: automatic, and the lease ends (unless it is at 100 % for the heat: then once it is cool).
- **More than 5 s between two checks**, sleep included: automatic, and the lease ends. That is when it is awake again:
  `solwind plugin measure` itself asks for the fans back before the laptop sleeps, and holds logind's sleep back up to 2 s for the
  helper's answer.
- **NBFC started meanwhile:** automatic, and the lease ends, also after a stop for a fan that doesn't turn. Only after a stop for the
  heat the fans stay at 100 % until it is cooler.
- **100 % that can't be written** when one of these rules asks for it (NBFC was started meanwhile): automatic, tried each second until
  it took, and the lease ends. The fans aren't left at the speed measured.
- **One at a time, and a minute between two**: a claim to measure while a measurement goes on is `busy`, one within 60 s after the last one
  ended is `wait`, whoever asks (a new measurement starts all these seconds again). Only a restarted helper forgets it.

After one of the first two stops only 100 % and automatic are taken (`measure-over`); the measurement itself never refuses
those two. The other rules above hold as always. The lower floor ends with the lease: the next claim gets
the plugin's `minPercent`. The seconds and minutes are design values, not measured on a fan.

Anything wrong with `helper.conf` or the plugin file (missing, invalid, a link, not owned by root, writable by others):
nobody writes and the fans go back to automatic. At most one write a second (newer speeds wait and replace older
ones; 100 % and automatic go at once).

**The fans also go back** when the helper stops, and after a crash, a kill or a stuck write (`WatchdogSec=10`) through
`ExecStopPost=solwind-helper --hand-back`. From a claim until the fans are back it keeps a copy of the plugin in
`/run/solwind/held`: by it they are handed back whatever became of the plugin meanwhile (its 2 hours of testing are over, it
was removed or changed, the board is one of its `unsafeBoards` now). Once they are back `<name>.watched` next to the copy
says when. If the plugin may still write, a helper that starts (and `--hand-back`) puts a manual mode back to automatic all the
same, and the three minutes of rule 6 begin again. If it may not any more, a manual mode is taken for another program's, and the
fans are watched for the rest of the three minutes. Then both files go. A plugin without such a copy is looked at only if it may write here now; otherwise a manual mode is another program's.
At start the helper sets a mode file left on manual by one that died back to
automatic, and every one that can't tell: a file that can only be written (Dell), or a firmware curve's (on ASUS the
driver can say automatic while the last curve still runs). With such a copy (and no `.watched`) it writes automatic whatever the
file says: the HP driver says automatic also after it failed to pass that on. For the same reason a write that failed counts as
failed until one takes, not until the file reads automatic. Once it took it isn't written again. What nothing notes: a copy that couldn't be written to
`/run/solwind/held` (the log says so). Then such a refused hand-back is forgotten with the process. A hand-back write that fails is tried again every second, also
under the next lease, until it took or that lease wrote its own speeds. Apart from its start and `--hand-back`, without a lease it leaves alone a mode file it finds
on manual (another tool may have set it), so its limit covers only fans it set. It doesn't exit while it holds a lease.

## Setting it up

```sh
sudo systemctl enable --now solwind-helper.socket    # once
solwind helper allow                                 # your user may write (deny: takes it back)
solwind helper install <file.plugin.json | Brand/name>
solwind restart
```

| Command | What root does |
|---|---|
| `solwind helper allow` / `deny` | adds / removes your uid in `helper.conf` |
| `solwind helper install <file>` | checks the fan plugin and writes it to `/etc/solwind/plugins/<Brand>/<name>.plugin.json` (root, 0644). Root reads only its text from stdin, never a path you chose. A `Brand/name` is one of the catalog (downloaded as you, at its pinned commit) |
| `solwind helper remove <Brand/name>` | removes it and its test mark |
| `solwind helper test <Brand/name> [off]` | an untested plugin may write for 2 hours (`/run/solwind/testing`) |

Each asks for your password (pkexec). A plugin is a text file: nothing of it is ever run as root.

## Files

| | |
|---|---|
| `/run/solwind/helper.sock` | the socket (mode 0666: anyone may connect, the helper decides who may write) |
| `/etc/solwind/helper.conf` | `{"allow": [1000], "limit": 95}` (`limit` 40–95; above 95 is used as 95) |
| `/etc/solwind/plugins/<Brand>/<name>.plugin.json` | the plugins it writes through |
| `/run/solwind/testing/<Brand>/<name>` | test marks (boot time inside; gone at reboot) |
| `/run/solwind/held/<Brand>/<name>.plugin.json` | the plugins whose fans the helper has now (written by it alone; gone at reboot); with `<name>.watched` beside it: given back, only watched |

The service has no capabilities and no network (`systemd-analyze security`: 1.5); see `dist/solwind-helper.service`.

## Protocol

For solwindd, and for reading the helper's state. One JSON object per line (at most 4 KiB), answers in order. An error
is `{"ok": false, "code": "...", "error": "..."}`.

| Request | Answer |
|---|---|
| `{"op":"hello","protocol":1}`, first | `{"ok":true,"protocol":1}`; another protocol: `code` `protocol`, closed |
| `{"op":"claim","plugin":"HP/hp-wmi-fan","sha256":"<the file solwindd read>"}` | ok, or `busy`, `not-allowed`, `no-session`, `not-trusted`, `not-found`, `nbfc-runs`, `stale-plugin` (the files differ), `bad-config` |
| the same with `"measure":true` (1.5.0) | `{"ok":true,"measuring":true}`, or also `cannot-measure`, `hot`, `wait` (with `seconds`: how long). An older helper answers without `measuring`: an ordinary lease, not a measurement |
| `{"op":"set","fan":0,"pwm":"pwm1","percent":60}` (`pwm`: the fan's speed file, as the plugin writes it) | `{"ok":true,"pwm":153}` (the value written, in the file's own unit; `"pending":true` if it waits for the next second), or `hot`, `no-lease`, `bad-fan`, `not-trusted`, `write-failed`; measuring: `not-yet` (not every fan was seen turning at 100 %), `measure-over` |
| `{"op":"auto","fan":0,"pwm":"pwm1"}` (`"fan":-1`: all) | ok, `hot` (rule 6) or another error |
| `{"op":"read","plugin":"Clevo/tuxedo-io-fan"}` (1.6.0; no lease needed) | `{"ok":true,"fans":[{"percent":40,"temp":59}, …]}`, a fan of the plugin each; at most a second old; or `not-allowed`, `no-driver` (the helper doesn't see its device), `not-found` (it tells nothing about one of them), `bad-config`. Only for `"interface": "clevo"` (else `bad-request`): every other plugin's files anyone can read |
| `{"op":"ping"}` | `{"ok":true,"hot":false}` or `no-lease`; measuring: also `measuring`, and once a rule stopped it `stopped` (`standing`, `hot`, `no-temperature`) |
| `{"op":"release"}` | every fan to automatic, the lease ends: `{"ok":true,"automatic":true}`; `false` (1.6.0): not all of them are yet, that goes on being tried |
| `{"op":"status"}` | the holder (`uid`, `pid`, `exe`, `plugin`, `hot`, `written`, `testingEndsInMs`, `measuring` in a measurement) for an allowed user or the holder; others get only whether the fans are held |

Limits: 64 connections, 4 per user; a connection without the lease that says nothing for 60 s is closed, and so is one
that leaves 64 KiB of answers unread.
