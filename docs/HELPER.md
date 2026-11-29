# solwind-helper: the root helper that writes fan files (design, not built yet)

Status: design, 2026-11-29. Nothing here is implemented. Things marked **[checked]** were looked up (man page, header,
source) on this machine; everything else is a decision, not a fact about hardware.

## Why

Today the fan files in `/sys` are given to the user by a udev rule (`solwind fan-permission`, `91-solwind-fans.rules`).
Then every program of that user can write any value to them: no lower limit, no hand-back when that program dies,
nothing at high temperature, and two programs can drive the same fan. The helper is the only thing that writes fan
files; it applies four rules itself, whatever the client does:

1. **Only listed files, only allowed values.** Only the files a root-owned JSON plugin names, in its driver folder;
   speeds only as `percent -> pwm` with that plugin's `minPercent` and `pwmMax`; mode files only its `manual`/`auto`.
2. **The fans go back when the client goes.** The writing client holds a lease. The connection closing (the kernel
   closes it when the process dies, however it dies) or 15 s without a message: every fan it set goes back to
   automatic.
3. **Hard temperature limit.** The helper reads the plugin's temperature itself. At or above the limit (root config,
   default 95 °C, never above 95) every manual fan gets 100 % and lower speeds are refused until 3 °C below it. No
   temperature for 15 s while a fan is manual: the same.
4. **One writer.** One connection at a time holds the lease; another gets "busy".

Everything about preference stays in solwindd, unchanged: curves, profiles, max fan, the safety limit with the GPU
(default 90), the control loop and its golden test, settings in `~/.config`, notifications, the D-Bus API 2, the window.
solwindd still reads the fans itself (`/sys` is readable); only writes go through the helper.

Out of scope now (docs/DBUS3.md stays as the later plan): solwindd as a system service, the session bridge, API 3,
polkit, moving settings, catalog trust, fan control before login. NBFC is not touched: it has its own root service.
Keyboard lights keep their udev rule (`90-solwind.rules`) for now.

## Pieces

| | |
|---|---|
| `solwind-helper` | root, started by `solwind-helper.socket` (socket activation). Qt Core only, no D-Bus, no `dlopen`, no C++ plugins |
| `/run/solwind/helper.sock` | the socket. `SocketMode=0666`: anyone may connect, the helper decides who may write (below) **[checked: systemd.socket(5), SocketMode defaults to 0666, SocketUser/SocketGroup exist]** |
| `/etc/solwind/plugins/<Brand>/<name>.plugin.json` | the only plugins the helper uses: root-owned, the same file checks as today (no link, nobody else can change it or its folders) |
| `/etc/solwind/plugins/<Brand>/<name>.testing` | "this untested plugin may write on this laptop" (`solwind plugin test`), root-owned now |
| `/etc/solwind/helper.conf` | `allow`: user ids that may write; `limit`: the hard limit (≤ 95) |

## Who may write

- The helper reads the client's uid with `SO_PEERCRED` **[checked: SO_PEERCRED in asm-generic/socket.h]**.
- Writing (`claim`) only for a uid in `allow`, and only while that uid has an active login session:
  `sd_uid_get_state(uid) == "active"` at claim time **[checked: declared in sd-login.h]**. A lease already held is not
  dropped when the user switches to another VT (dropping it would be safe too, but would fight the user).
- `allow` is set with `sudo solwind helper allow` (lists what it does, asks; `solwind helper deny` undoes it). An
  allow list instead of a group: a new group needs a new login to take effect, the list doesn't.
- Other uids may connect and get `not-allowed`; nothing else.

## Protocol

One JSON object per line, at most 4 KiB a line; answers in order. English messages plus a code solwindd translates.

| request | answer |
|---|---|
| `{"op":"claim","plugin":"HP/hp-wmi-fan"}` | `{"ok":true}` or `{"ok":false,"code":"busy"\|"not-allowed"\|"no-session"\|"not-trusted"\|"not-found"\|"nbfc-runs","error":"..."}` |
| `{"op":"set","fan":0,"percent":60}` | `{"ok":true,"pwm":153}` or `{"ok":false,"code":"hot"\|"no-lease"\|"bad-fan"\|"write-failed","error":"..."}` |
| `{"op":"auto","fan":0}` (`-1`: all) | `{"ok":true}` / error |
| `{"op":"ping"}` | `{"ok":true,"hot":false}` — solwindd sends one every 5 s while it holds the lease |
| `{"op":"release"}` | every fan back to automatic, the lease ends |

`set` writes `manual` to the mode file, then the speed; `auto` with one mode file for all fans writes `auto` only when
no other fan has a speed (today's JSON rule). Before each write the folder is checked to still be that driver's (its
`name`), as JsonFan does now.

## When the helper hands back

- lease end (connection closed, 15 s silent, `release`);
- the helper stopping (SIGTERM) and, for a crash, `ExecStopPost=solwind-helper --hand-back`;
- at start: a mode file of a plugin that may write found on `manual` (left by a helper that died) goes to `auto`;
- the timers use `CLOCK_MONOTONIC`, so a suspend doesn't end the lease by itself.

For JSON fans through the helper solwindd's own `handBackCommand` is empty: the helper does it, faster (the closed
connection is seen at once) and also when solwindd hangs.

## solwindd's side

- A JSON fan plugin from `/etc/solwind/plugins` writes through the helper; one from `~/.local/share/solwind/plugins`
  only reads (a change says to install it with `sudo solwind plugin install`).
- The FanPlugin interface and FanController don't change: they already check every speed and hand-back by reading.
  The helper refusing a speed (`hot`) is a failed command, which the core already handles.
- The code that finds the driver folder and writes the files moves out of JsonFan into a small library both use, so
  the helper and solwindd agree on every rule.
- **HP:** the C++ `HP/hp-wmi-fan` can't write without the udev rule; the JSON `HP/hp-wmi-fan` replaces it (it exists in
  docs/examples). One difference: the C++ floor is pwm 106, `minPercent: 42` gives pwm 108 (a bit faster; safe side).
- **MSI:** `MSI/msi-fan` (C++, untested on hardware) can't write any more until JSON can describe hwmon curves and
  `cooler_boost`; it reads.
- Removed: `solwind fan-permission`, `91-solwind-fans.rules`.

## Tests (no root, no real fans)

The helper takes `SOLWIND_SYS`, a socket path, a config path and a plugin folder from its environment (the service sets
none of them), so it runs as the user against a fake `/sys`. Tests: each of the four rules, lease end on close / silence
/ release, refused uid and refused second writer, a reloaded driver in another `hwmon<n>`, an untested plugin, NBFC
running, every protocol error, overlong lines, hand-back at start and `--hand-back`. The control loop's golden test must
stay byte-identical.

Not testable without the user: the real socket unit, `sd_uid_get_state` in an inactive session, the real HP fans
(needs sudo and the fans: asked first, as always).
