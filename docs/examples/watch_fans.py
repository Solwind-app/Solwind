#!/usr/bin/env python3
# A small solwindd client in Python (PyGObject's Gio, which most desktops have: python-gobject / python3-gi).
# It only reads: it waits for solwindd, says that it shows the fans, prints them once, then every change until Ctrl+C.
# Nothing is changed.
#   python3 watch_fans.py
# Changing something is one call, e.g. 15 minutes of max fan (left out here on purpose):
#   conn.call_sync(NAME, "/solwind/Fans", "solwind.Fans", "SetBoost", GLib.Variant("(x)", (15,)), None, 0, -1, None)
import signal
import sys

from gi.repository import Gio, GLib

NAME = "solwind.Daemon"
PROPS = "org.freedesktop.DBus.Properties"

conn = Gio.bus_get_sync(Gio.BusType.SESSION, None)


def get(path, iface, prop):
    """One property's value, or None if solwindd (or that property) isn't there."""
    try:
        r = conn.call_sync(NAME, path, PROPS, "Get", GLib.Variant("(ss)", (iface, prop)),
                           GLib.VariantType("(v)"), Gio.DBusCallFlags.NONE, 3000, None)
        return r.unpack()[0]
    except GLib.Error:
        return None


def watch(topic):
    """Say what is shown here: solwindd reads the sensors only while somebody shows them. It ends with this connection."""
    try:
        conn.call_sync(NAME, "/solwind", "solwind.Daemon", "Watch", GLib.Variant("(s)", (topic,)),
                       None, Gio.DBusCallFlags.NONE, 3000, None)
    except GLib.Error as e:
        print(f"Watch: {e.message}")


def show_fans(fans):
    for i, f in enumerate(fans):
        # state: auto, linked, fixed, curve, boost, safety (API 3; docs/DBUS.md "What a fan does")
        print(f"  fan {i} {f['name']}: {f['current']:.0f}% ({f.get('state', '?')}, target {f['target']:.0f}%), {f['rpm']:.0f} RPM")


def appeared(_conn, _name, _owner):
    # ApiVersion came with API 2: a solwindd without it is API 1 (Solwind 1.0.0)
    api = get("/solwind", "solwind.Daemon", "ApiVersion") or 1
    print(f"solwindd {get('/solwind', 'solwind.Daemon', 'Version')} (API {api}),"
          f" fan plugin: {get('/solwind/Fans', 'solwind.Fans', 'Plugin') or 'none'}")
    watch("fans")                           # (each time: a solwindd that started again knows nothing of it)
    show_fans(get("/solwind/Fans", "solwind.Fans", "Fans") or [])


def vanished(_conn, _name):
    print("solwindd isn't running (start it: solwind start)")


def changed(_conn, _sender, _path, _iface, _signal, params):
    iface, props, _invalidated = params.unpack()
    if "Fans" in props:
        show_fans(props["Fans"])
    if "SafetyHeld" in props and props["SafetyHeld"]:
        print(f"  safety limit: fans {props['SafetyHeld']} held at 100%")


def handed_back(_conn, _sender, _path, _iface, _signal, params):
    fan, reason = params.unpack()
    print(f"  the firmware took {'every fan' if fan < 0 else f'fan {fan}'} back: {reason}")


Gio.bus_watch_name_on_connection(conn, NAME, Gio.BusNameWatcherFlags.NONE, appeared, vanished)
conn.signal_subscribe(NAME, PROPS, "PropertiesChanged", "/solwind/Fans", None, Gio.DBusSignalFlags.NONE, changed)
conn.signal_subscribe(NAME, "solwind.Fans", "HandedBack", "/solwind/Fans", None, Gio.DBusSignalFlags.NONE, handed_back)

loop = GLib.MainLoop()
signal.signal(signal.SIGINT, lambda *_: loop.quit())
GLib.timeout_add(200, lambda: True)        # (lets Python see Ctrl+C while the loop waits)
try:
    loop.run()
except KeyboardInterrupt:
    pass
sys.exit(0)
