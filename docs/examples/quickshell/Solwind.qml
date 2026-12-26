pragma Singleton

// Solwind's fans, temperatures and keyboard light for a Quickshell config. Copy this one file into your config: it
// needs nothing but the `solwind` command (1.2 or newer), and your config loads the same where Solwind isn't installed.
//
//   Solwind.fans.Fans[0].current                      what solwindd says (names: docs/DBUS.md); an unknown number is null
//   Solwind.fans.WriteBlocked.code === ""             the fans can be changed; else .reason says why not, .command helps
//   Solwind.send("fans.ChangeFan", [id, { mode: 1, fixed: 0.4 }])       a change; Solwind.refused(...) says why not
//
// How it works: `solwind watch` writes solwindd's state as JSON lines and takes calls on its standard input. It follows
// solwindd coming and going by itself; this file only keeps what it says.
import QtQuick
import Quickshell
import Quickshell.Io

Singleton {
    id: root

    // Set these from your UI: what is on screen. The sensors are read while `fans` is wanted, faster with a page open
    property bool pageOpen: false

    readonly property bool installed: problem !== "not-installed" && problem !== "too-old"
    readonly property bool connected: state.connected === true       // solwindd runs and everything below is its state
    readonly property var daemon: state.daemon
    readonly property var fans: state.fans
    readonly property var sensors: state.sensors
    readonly property var keyboard: state.keyboard
    readonly property var history: state.history                     // the last 10 minutes: [{ t (ms), cpu, gpu, fan (%) }]

    // A number for the screen, "–" if it isn't known: show(sensors.Cpu, " °C") (Math.round(null) would be 0)
    function show(v, unit) { return typeof v === "number" ? Math.round(v) + (unit ?? "") : "–" }

    // A send() without a callback that was refused (or couldn't be sent): error is ready to show
    signal refused(string call, string error)

    // call: "<object>.<method>" of docs/DBUS.md, args: its arguments; back (optional): called with
    // { ok, value, error, errorName }. When it says ok, the new state is already here
    function send(call, args, back) {
        const id = ++lastId
        waiting[id] = { call: call, back: back }
        if (watcher.running) watcher.write(JSON.stringify({ call: call, args: args ?? [], id: id }) + "\n")
        else answer({ answer: id, ok: false, error: root.fans.WriteBlocked.reason, errorName: "" })
    }

    // Looks for the `solwind` command again now (it is looked for every 5 minutes): after your UI helped to install it
    function lookAgain() { watcher.running = true }

    // ---------- what follows is only plumbing ----------
    property string problem: ""                                      // why there is no `solwind watch`: not-installed, too-old
    property int lastId: 0
    property var waiting: ({})
    property var state: nothing("")
    // Without a `solwind watch`: the same names, so that no binding breaks (it says all of them once it runs)
    function nothing(code) {
        const reason = code === "too-old" ? "Solwind 1.2 or newer is needed" : code === "not-installed" ? "Solwind isn't installed"
                                                                                                        : "Connecting to Solwind..."
        const blocked = { code: code || "starting", reason: reason, command: "", action: "" }
        return { connected: false, history: [], daemon: { Version: "", ApiVersion: 0, Language: "", Plugins: [], PluginFailures: [] },
                 sensors: { Cpu: null, Gpu: null, HasGpu: false, Readings: [] },
                 fans: { Fans: [], Profiles: [], ActiveProfile: "", GlobalOn: false, CanSetSpeeds: false, HasService: false, Restored: false,
                         BoostUntil: 0, Safety: null, SafetyHeld: [], WriteBlocked: blocked, BoostBlocked: reason },
                 keyboard: { Available: false, Rgb: false, HasBrightness: false, EffectsAllowed: false, Color: "", BrightnessPercent: 0,
                             Effect: "", Source: "", Colors: [], Speed: 0, PermBusy: false, Error: "", WriteBlocked: blocked } }
    }
    function answer(a) {
        const w = waiting[a.answer]
        delete waiting[a.answer]
        if (w?.back) w.back(a)
        else if (w && !a.ok) refused(w.call, a.error)
    }
    function fail(code) {
        problem = code
        state = nothing(code)
        for (const id in waiting) answer({ answer: id, ok: false, error: state.fans.WriteBlocked.reason, errorName: "" })
    }
    onPageOpenChanged: if (watcher.running) send(pageOpen ? "daemon.Watch" : "daemon.Unwatch", ["window"], () => {})

    Process {
        id: watcher
        running: true
        stdinEnabled: true
        command: ["solwind", "watch", "daemon", "fans", "sensors", "keyboard", "history"]
        stdout: SplitParser {
            onRead: line => {
                const o = JSON.parse(line)
                if (o.answer !== undefined) return root.answer(o)
                root.problem = ""
                root.state = Object.assign({}, root.state, o)        // (a line has the objects that changed)
            }
        }
        onStarted: if (root.pageOpen) root.send("daemon.Watch", ["window"], () => {})
        // Exit 2: a `solwind` that doesn't know the command. Never started: there is none
        onExited: code => root.fail(code === 2 ? "too-old" : "stopped")
        onRunningChanged: if (!running) {
            if (root.problem === "" && !root.connected) root.fail("not-installed")
            again.start()
        }
    }
    // It ended by itself (Solwind was updated): again soon. Not there: a look now and then, it may be installed later
    Timer { id: again; interval: root.installed ? 3000 : 300000; onTriggered: watcher.running = true }
}
