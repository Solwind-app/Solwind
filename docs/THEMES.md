# Keyboard colors from your desktop theme

The keyboard light can follow your desktop's colors: change the wallpaper, and the effect changes with it. Solwind knows no
desktop and reads none of its files. Whoever has the colors gives them:

```sh
solwind kbd theme '#8ab4f8' '#c58af9' '#f28b82'    # 1 to 32 colors, the main one first
solwind kbd effect breathing                      # or cycle
solwind kbd source theme                          # use them (once; solwindd remembers)
```

- Every program that makes colors from a wallpaper can run a command when they change. Let it run the first line.
- Solwind keeps the colors, also over a reboot. The same ones again change nothing, and giving them doesn't switch the light
  to them: that is `source theme`.
- It uses 3 to 6 of them (`solwind kbd themecount`): the first one, then those whose hue differs most. It raises the
  saturation, or they would look white on the LEDs.
- The `#` can be left out. With it, put the color in quotes: a shell takes a bare `#` for a comment.
- solwindd has to run (exit code 4 if it doesn't).

I tested this with Caelestia. The other examples follow each program's documentation and source code; I don't use them, so
please tell me if one is wrong.

## Caelestia

[Solwind-quickshell](https://github.com/Solwind-app/Solwind-quickshell), Solwind's window, does it by itself: turn on
**Caelestia** on its Keyboard page. It needs its tray icon for that, or an effect that uses the theme: with neither, the
app isn't running, and gives the colors when you open it. Without the window, use Caelestia's own hook in `~/.config/caelestia/cli.json` (needs
`jq`):

```json
{ "theme": { "postHook": "solwind kbd theme $(printf %s \"$SCHEME_COLOURS\" | jq -r '.primary, .secondary, .tertiary')" } }
```

## matugen

A template that is a small script, `~/.config/matugen/templates/solwind.sh`:

```sh
solwind kbd theme '{{colors.primary.default.hex}}' '{{colors.secondary.default.hex}}' '{{colors.tertiary.default.hex}}'
```

and in `~/.config/matugen/config.toml`:

```toml
[templates.solwind]
input_path = '~/.config/matugen/templates/solwind.sh'
output_path = '~/.cache/matugen-solwind.sh'
post_hook = 'sh ~/.cache/matugen-solwind.sh'
```

## pywal

A script, for example `~/.local/bin/wal-solwind` (make it executable), which `wal` runs with `-o`:

```sh
#!/bin/sh
. "$HOME/.cache/wal/colors.sh"
solwind kbd theme "$color1" "$color2" "$color3" "$color4" "$color5" "$color6"
```

```sh
wal -i <wallpaper> -o wal-solwind
```

## Another window or shell

The D-Bus method is `SetThemeColors` on `/solwind/Keyboard` ([DBUS.md](DBUS.md)). In a Quickshell config with Solwind's QML
module, give them when solwindd is there and whenever they change:

```qml
readonly property var theme: Solwind.connected ? [MyTheme.primary, MyTheme.secondary, MyTheme.tertiary].map(c => c.toString()) : []
onThemeChanged: if (theme.length > 0) Solwind.send("keyboard", "SetThemeColors", [theme])
```

`ThemeColors` is what an effect shows of them (empty: nobody gave any yet), `ThemeCount` how many it takes.
