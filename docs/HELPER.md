# solwind-helper: the root helper that writes fan files (design, not built yet)

Status: 2026-11-29. Built and tested against a fake `/sys`, as the user: the helper (`tests/tst_helper.cpp`), solwindd
writing through it (`tests/tst_jsonhelper.cpp`), the administrator's commands. **Not yet run as root, not as the systemd
units, not on real fans**; the hardening flags and the watchdog are not checked on a real system. Things marked **[checked]**
were looked up (man page, header, source) on this machine; everything else is a decision, not a fact about hardware.

## Why

Today the fan files in `/sys` are given to the user by a udev rule (`solwind fan-permission`, `91-solwind-fans.rules`).
Then every program of that user can write any value to them: no lower limit, no hand-back when that program dies,
nothing at high temperature, and two programs can drive the same fan. The helper is the only thing that writes fan
files; it applies four rules itself, whatever the client does:

1. **Only listed files, only allowed values.** Only the files a root-owned JSON plugin names, in its driver folder;
   speeds only as `percent -> pwm` with that plugin's `minPercent` and `pwmMax`; mode files only its `manual`/`auto`.
2. **The fans go back when the client goes.** The writing client holds a lease. The connection closing (the kernel
   closes it when the process dies, however it dies) or 15 s without a ping: every fan goes back to automatic.
3. **Hard temperature limit.** The helper reads the plugin's temperature itself. At or above the limit (root config,
   default 95 °C, never above 95) every manual fan gets 100 % and lower speeds are refused until it is below
   `limit - 3`. No temperature for 15 s while a fan is manual: the same.
4. **One writer.** One connection at a time holds the lease; another gets `busy`.

Everything about preference stays in solwindd, unchanged: curves, profiles, max fan, the safety limit with the GPU
(default 90), the control loop and its golden test, settings in `~/.config`, notifications, the D-Bus API 2, the window.
solwindd still reads the fans itself (`/sys` is readable); only writes go through the helper.

**The GPU:** the helper's limit sees only the plugin's temperature (no `nvidia-smi` as root). The GPU is protected by
solwindd's limit (it reads the GPU), and when solwindd hangs, by the lease (rule 2 and the ping rule below).

Out of scope now (docs/DBUS3.md stays as the later plan): solwindd as a system service, the session bridge, API 3,
polkit, moving settings, catalog trust, fan control before login. NBFC is not touched: it has its own root service.
Keyboard lights keep their udev rule (`90-solwind.rules`) for now.

Not done, and not checked: **RPM verification.** Some boards ignore the speed command (the hp-wmi issue with board
8E5F); neither the C++ HP plugin nor JSON checks that the RPM followed. Later the helper may read `fan<N>_input` after a
`set` and answer `not-taking`.

## Pieces

| | |
|---|---|
| `solwind-helper` | root, started by `solwind-helper.socket` (socket activation). Qt Core and Network (`QLocalServer`), libsystemd (`sd_uid_get_state`); no D-Bus, no `dlopen`, no C++ plugins, not the SDK library |
| `/run/solwind/helper.sock` | the socket. `SocketMode=0666`: anyone may connect, the helper decides who may write **[checked: systemd.socket(5), SocketMode defaults to 0666]** |
| `/etc/solwind/plugins/<Brand>/<name>.plugin.json` | the only plugins the helper uses: root-owned, mode 0644, the same file checks as today (no link, nobody else can change it or its folders) |
| `/run/solwind/testing/<Brand>/<name>` | "this untested plugin may write on this laptop", made by `sudo solwind plugin test`; gone at reboot (`/run`), and the helper ends it itself after 2 h |
| `/etc/solwind/helper.conf` | `allow`: user ids that may write; `limit`: the hard limit |

## Trust

- `trust` as today (`readOnly`, `untested`, `writeTested`), plus a new field **`testedBoards`**: `["8BBD"]`.
  The helper treats `writeTested` as written only when `/sys/class/dmi/id/board_name` is in that list; on any other
  board the plugin is `untested`. (Root-owned file, installed by the administrator: enough for this design.)
- The HP JSON plugin starts as `untested` with no `testedBoards`. `8BBD` goes in only after the user's real test with
  the helper, not before. Until then this laptop uses the test mode.
- **Test mode:** the mark holds the `CLOCK_BOOTTIME` time it was made **[checked: CLOCK_BOOTTIME in bits/time.h]**
  (boot time counts suspend, so sleeping doesn't stretch it). Every `claim` and every `set` checks it: older than 2 h,
  or from another boot, is no mark. When it expires while the lease is held, the fans go back to automatic and `set`
  answers `not-trusted`.

## Who may write

- The helper reads the client's uid and pid with `SO_PEERCRED` **[checked: in asm-generic/socket.h]**.
- `claim` only for a uid in `allow`, and only while that uid has an active login session:
  `sd_uid_get_state(uid) == "active"` at claim time **[checked: declared in sd-login.h]**. A lease already held is not
  dropped when the user switches to another VT.
- `allow` is set with `sudo solwind helper allow` (lists what it does, asks; `solwind helper deny` undoes it). An allow
  list instead of a group: a new group needs a new login to take effect, the list doesn't.
- Other uids may connect and get `not-allowed` for a claim; `status` is open to everyone.

## Protocol

One JSON object per line, at most 4 KiB a line (longer: the connection is closed); answers in order. Each error has a
`code` (solwindd translates it) and an English `error`.

| request | answer |
|---|---|
| `{"op":"hello","protocol":1}` — must be first | `{"ok":true,"protocol":1}` or `code: "protocol"` and the connection closes |
| `{"op":"claim","plugin":"HP/hp-wmi-fan","sha256":"<the file solwindd read>"}` | `{"ok":true}` or `code`: `busy`, `not-allowed`, `no-session`, `not-trusted`, `not-found`, `nbfc-runs`, `stale-plugin` (the helper's copy of the file differs: both sides must see the same fans and limits), `bad-config` |
| `{"op":"set","fan":0,"pwm":"pwm1","percent":60}` | `{"ok":true,"pwm":153}` or `code`: `hot`, `no-lease`, `bad-fan` (index and file name must match), `not-trusted`, `write-failed` |
| `{"op":"auto","fan":0,"pwm":"pwm1"}` (`"fan":-1`, no `pwm`: all) | `{"ok":true}` / error |
| `{"op":"ping"}` | `{"ok":true,"hot":false}` |
| `{"op":"release"}` | every fan back to automatic, the lease ends |
| `{"op":"status"}` | the lease's holder (uid, pid, `/proc/<pid>/exe`) or none, `hot`, the last value written per fan, test mode and its end |

- `set` writes `manual` to the mode file, then the speed; `auto` with one mode file for all fans writes `auto` only when
  no other fan has a speed (today's JSON rule). Before each write the folder is checked to still be that driver's (its
  `name`), as JsonFan does now.
- **At most one write a second.** Every write sets all the plugin's files (one mode file can be shared), so the limit
  is per plugin, not per fan. A `set` within that second is answered at once `{"ok":true,"pwm":…,"pending":true}` and
  written at the end of the second, the newest value winning (answers stay in order, a ping is never held back behind a
  waiting speed). A failed delayed write is logged; the client sees it by reading the fans, as it checks every speed
  anyway. 100 % and `auto` go at once.

## The ping follows the control loop

solwindd sends a ping only after a finished status read and the control round that follows it, never from a timer of
its own. A read or a control loop that hangs stops the pings; 15 s later the helper hands the fans back. (At most one
ping per second.)

## When the helper hands back

- lease end: connection closed, 15 s without a ping, `release`, test mode expired;
- the helper stopping (SIGTERM) and, for a crash or a kill, `ExecStopPost=solwind-helper --hand-back`
  (`TimeoutStopSec=10`: the hand-back writes to sysfs too);
- **its own watchdog:** `WatchdogSec=10`, `sd_notify("WATCHDOG=1")` from the helper's event loop **[checked:
  systemd.service(5), sd-daemon.h]**. A stuck write (a WMI call that doesn't return) stops the loop, systemd kills the
  helper, `--hand-back` runs;
- at start: a mode file of a plugin that may write found on `manual` (left by a helper that died) goes to `auto`, once.
  After that, without a lease, the helper doesn't touch a mode file it finds on manual (another tool may have set it):
  no hand-back and no hard limit for fans it didn't set;
- broken configuration (below).

The helper doesn't exit while it holds a lease (socket activation: no idle exit then). Its timers use
`CLOCK_MONOTONIC`, so a suspend doesn't end the lease by itself. For JSON fans through the helper solwindd's own
`handBackCommand` is empty: the helper does it, faster (a closed connection is seen at once) and also when solwindd
hangs.

## Also kept by the helper (after review)

- A hand-back write that fails isn't forgotten: it is tried again every second until every mode file reads `auto`
  (the helper keeps running, so `ExecStopPost` wouldn't). A new lease of the same fans ends that retry.
- At the hard limit a 100 % write that fails is written again every second.
- The holder's lease ends when `solwind helper deny` removes its uid, or when its user logs out
  (`sd_uid_get_state` neither `active` nor `online`), checked every second.
- The mode files are read again before every write (another program or the firmware may have changed one).
- At most 4 connections per uid (64 in all), so one user can't keep another's solwindd out; a client that doesn't
  read its answers is closed once 64 KiB of them wait.
- A `ping` without the lease is answered `no-lease`: solwindd learns at once that the helper ended it.
- As root the environment can't move the helper's folders (`SOLWIND_*` are for the tests, run as a user).

## Broken configuration: the safe side

`helper.conf` or a plugin file that can't be read, isn't valid, or has the wrong owner or mode (not root, or writable by
anyone else): nobody may write (`bad-config`), fans of that plugin go back to automatic, and it is logged. Never "go on
with the defaults". `limit` above 95 uses 95 and logs it; no `limit` uses 95.

## Installing

- `sudo solwind plugin install <file>` copies **only a JSON file**: it checks the schema, that it isn't a link, and
  writes it as `/etc/solwind/plugins/<Brand>/<name>.plugin.json`, root 0644. No git, no cmake, nothing built as root;
  C++ plugins are never installed for the helper.
- `sudo make install` installs the helper, its socket and service units, and an empty `helper.conf` (nobody allowed).

## Service hardening

`ProtectSystem=strict`, `ProtectHome=yes`, `PrivateNetwork=yes`, `RestrictAddressFamilies=AF_UNIX`, `NoNewPrivileges=yes`,
`CapabilityBoundingSet=` with what it really needs: measured with `systemd-run` before it is written down, not guessed.
Not `ProtectKernelTunables=yes`: it makes `/sys` read-only **[checked: systemd.exec(5)]**. The `systemd-analyze
security` score: 7.5 ("exposed") with the first set; 1.5 ("OK", `--offline`) with the set now in the unit, which has no
capabilities at all (`CapabilityBoundingSet=`). `MemoryDenyWriteExecute=yes` is left out (PCRE2's JIT in Qt not checked).

## solwindd's side

- A JSON fan plugin from `/etc/solwind/plugins` writes through the helper; one from `~/.local/share/solwind/plugins`
  only reads (a change says to install it with `sudo solwind plugin install`).
- The FanPlugin interface and FanController don't change: they already check every speed and hand-back by reading.
  A refused `set` (`hot`, ...) is a failed command, which the core already handles. Lease lost (helper restarted,
  test mode over): solwindd connects again, claims, and its settings are written again; a `busy` answer names the
  holder from `status`.
- The code that finds the driver folder, checks it and writes the files moves out of JsonFan into a small library
  both use, so the helper and solwindd agree on every rule.
- **HP:** the C++ `HP/hp-wmi-fan` can't write without the udev rule; the JSON `HP/hp-wmi-fan` replaces it (it exists in
  docs/examples). One difference: the C++ floor is pwm 106, `minPercent: 42` gives pwm 108 (a bit faster; safe side).
- **MSI:** `MSI/msi-fan` (C++, untested on hardware) can't write any more until JSON can describe hwmon curves and
  `cooler_boost`; it reads.
- Removed: `solwind fan-permission` and its rule. `solwind helper allow` also removes an existing
  `91-solwind-fans.rules` and gives the fan files the user owns back to root (with solwindd quit first).

## Commands (the launcher, `bin/solwind`)

Each asks for the password (pkexec) and runs one of `solwind-helper`'s administrator commands (`src/helper/AdminTool.h`):

| `solwind helper ...` | runs as root |
|---|---|
| `allow` / `deny` | `solwind-helper --allow/--deny <your uid>`: helper.conf's list (a broken file is not overwritten) |
| `install <file or Brand/name>` | `solwind-helper --install` with the file's text on stdin (root never opens a path the user chose); `Brand/name`: a JSON plugin that comes with Solwind (`docs/examples/plugins`) |
| `remove <Brand/name>` | `solwind-helper --remove`: the file and its test mark |
| `test <Brand/name> [off]` | `solwind-helper --test`: the mark in `/run/solwind/testing` |

Not checked: whether pkexec passes stdin to `--install` on this system (sudo does).

## Tests (no root, no real fans)

The helper takes `SOLWIND_SYS`, a socket path, a config path, a plugin folder, a testing folder and a clock from its
environment (the service sets none of them), so it runs as the user against a fake `/sys`.

- each of the four rules; lease end on close / silence / release; refused uid, `no-session`, second writer `busy`;
- `hello` with another protocol; `stale-plugin` (hash differs);
- the hard limit's edges: holds at 95.0, still at 92.1, lets go at 91.9; the temperature file gone: 100 % after 15 s;
- one write a second: 100 `set`s in a second give at most one write per fan; a `hot` 100 % goes at once;
- broken or wrongly owned `helper.conf` and plugin file: nothing written, automatic; `limit: 120` uses 95;
- test mode ends after 2 h (fake boot clock, suspend skipped over), and isn't valid after a reboot;
- `testedBoards`: another board, no write;
- one mode file for two fans (HP `pwm1_enable`): one fan auto, one at a speed, lease ends: both automatic;
- a reloaded driver in another `hwmon<n>`; NBFC running; every protocol error; overlong lines; hand-back at start
  (once, then a foreign manual mode is left alone) and `--hand-back`;
- solwindd: the ping only after a finished read and control round (a stuck read stops it, automatic 15 s later); the
  helper restarted while the lease is held (fans automatic, solwindd claims again and writes its settings again);
- the watchdog: a script in a fake environment that blocks the helper's loop with a write that doesn't return; the
  service is killed and the hand-back runs;
- the control loop's golden test stays byte-identical.

Not testable without the user: the real socket unit and watchdog, `sd_uid_get_state` in an inactive session, the
hardening flags, the real HP fans (needs sudo and the fans: asked first, as always).
