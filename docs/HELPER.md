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
   driver's `fan<N>_min`; a value that means automatic is never written as a speed. Mode files only its `manual` /
   `auto` / `reset`.
2. **The fans go back when the client goes.** The writing connection holds a *lease*. When it closes (the kernel
   closes it however the process dies) or sends no ping for 15 s, every fan goes back to automatic. solwindd pings only
   after a finished reading and control round, so a stuck solwindd stops pinging.
3. **A hard temperature limit.** The helper reads the plugin's temperature itself. At the limit (`helper.conf`,
   default and at most 95 °C) every fan it set runs at 100 % until it is 3 °C below; no temperature for 15 s does the
   same (0 °C and below or above 125 °C counts as none). solwindd's own limit (70–95 °C, default 90, also watching the
   GPU) acts before it.
4. **One writer.** One connection holds the lease; another gets `busy`.
5. **Who may write:** a user listed in `helper.conf`, with an active login session (`sd_uid_get_state`) to claim.
   The lease ends when that user logs out (neither `active` nor `online`) or is removed from the list.
6. **It looks after the fans it gave back.** For three minutes after a hand-back it reads their RPM and the temperature. If
   all of them stand still at 75 °C or more for 5 s, they run at 100 % until it is below 60 °C, whoever is or isn't
   connected; meanwhile `auto` and lower speeds get `hot`. It does the same for three minutes after it starts, unless `helper.conf` allows nobody. Some HP boards' driver leaves the fans at 0 RPM on automatic
   for up to two minutes. Only for a plugin whose fans have `rpm`.
7. **Trust:** a `writeTested` plugin writes only on a board in its `testedBoards`, or on every board its driver supports if
   it says that the driver decides (`driverKnowsBoards`), never on one in its `unsafeBoards`; anything else only with a test mark (`solwind helper test`),
   which ends after 2 hours and at reboot.

**The trust boundary is the user, not the program.** Any program of an allowed user can claim the lease while nobody
holds it (for example while solwindd restarts); while solwindd holds it, others get `busy` (and while another program holds it, solwindd does: `WriteBlocked` `helper-busy` names it). What such a program can do
is what solwindd can: speeds between the plugin's `minPercent` and 100 %, on that plugin's files only, under the
helper's temperature limit, and the fans go back to automatic when it goes. Allow only users whose programs you trust
with that.

Anything wrong with `helper.conf` or the plugin file (missing, invalid, a link, not owned by root, writable by others):
nobody writes and the fans go back to automatic. At most one write a second (newer speeds wait and replace older
ones; 100 % and automatic go at once).

**The fans also go back** when the helper stops, and after a crash, a kill or a stuck write (`WatchdogSec=10`) through
`ExecStopPost=solwind-helper --hand-back`. At start it sets a mode file left on manual by a helper that died back to
automatic, and every one that can't tell: a file that can only be written (Dell), or a firmware curve's (on ASUS the
driver can say automatic while the last curve still runs). A hand-back write that fails is tried again every second, also
under the next lease, until it took or that lease wrote its own speeds. Without a lease it leaves alone a mode file it finds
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

The service has no capabilities and no network (`systemd-analyze security`: 1.5); see `dist/solwind-helper.service`.

## Protocol

For solwindd, and for reading the helper's state. One JSON object per line (at most 4 KiB), answers in order. An error
is `{"ok": false, "code": "...", "error": "..."}`.

| Request | Answer |
|---|---|
| `{"op":"hello","protocol":1}`, first | `{"ok":true,"protocol":1}`; another protocol: `code` `protocol`, closed |
| `{"op":"claim","plugin":"HP/hp-wmi-fan","sha256":"<the file solwindd read>"}` | ok, or `busy`, `not-allowed`, `no-session`, `not-trusted`, `not-found`, `nbfc-runs`, `stale-plugin` (the files differ), `bad-config` |
| `{"op":"set","fan":0,"pwm":"pwm1","percent":60}` (`pwm`: the fan's speed file, as the plugin writes it) | `{"ok":true,"pwm":153}` (the value written, in the file's own unit; `"pending":true` if it waits for the next second), or `hot`, `no-lease`, `bad-fan`, `not-trusted`, `write-failed` |
| `{"op":"auto","fan":0,"pwm":"pwm1"}` (`"fan":-1`: all) | ok, `hot` (rule 6) or another error |
| `{"op":"ping"}` | `{"ok":true,"hot":false}` or `no-lease` |
| `{"op":"release"}` | every fan to automatic, the lease ends |
| `{"op":"status"}` | the holder (`uid`, `pid`, `exe`, `plugin`, `hot`, `written`, `testingEndsInMs`) for an allowed user or the holder; others get only whether the fans are held |

Limits: 64 connections, 4 per user; a connection without the lease that says nothing for 60 s is closed, and so is one
that leaves 64 KiB of answers unread.
