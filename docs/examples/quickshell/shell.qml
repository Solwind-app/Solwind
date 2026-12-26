// A small fan and keyboard panel on Solwind.qml. Run it: qs -p docs/examples/quickshell
// Everything a UI has to know about Solwind is in this file; there is no other glue.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Quickshell

FloatingWindow {
    id: win
    implicitWidth: 460; implicitHeight: 560
    color: "#1e1e2e"
    onVisibleChanged: Solwind.pageOpen = visible
    Component.onCompleted: Solwind.pageOpen = visible

    readonly property var fans: Solwind.fans
    readonly property bool canChange: fans.WriteBlocked.code === ""
    // One word for what a fan does (docs/DBUS.md "What a fan does")
    function doing(f) {
        return { fixed: "fixed", curve: "curve · " + (f.followsTemp ?? "?") + " °C", boost: "max fan", safety: "too hot: 100 %",
                 linked: "with the other fans" }[f.state] ?? "auto"
    }
    function number(v, unit) { return v === null || v === undefined ? "–" : Math.round(v) + unit }

    component Line: Text { color: "#cdd6f4"; Layout.fillWidth: true; wrapMode: Text.Wrap }

    Connections {
        target: Solwind
        function onRefused(call, error) { note.text = error }
    }

    ColumnLayout {
        anchors { fill: parent; margins: 16 }
        spacing: 10

        Line { text: "CPU " + win.number(Solwind.sensors.Cpu, " °C") + "   GPU " + win.number(Solwind.sensors.Gpu, " °C") }

        // Why nothing can be changed, and what helps: every reason there is, from "not installed" to "no permission"
        Line {
            visible: !win.canChange
            color: "#f9e2af"
            text: win.fans.WriteBlocked.reason + (win.fans.WriteBlocked.command ? "\n" + win.fans.WriteBlocked.command : "")
        }

        Row {
            spacing: 6
            Repeater {
                model: win.fans.Profiles
                Button {
                    required property var modelData
                    text: modelData.label
                    enabled: win.canChange && win.fans.CanSetSpeeds
                    highlighted: win.fans.ActiveProfile === modelData.name
                    onClicked: Solwind.send("fans.ApplyProfile", [modelData.name, false])
                }
            }
        }

        Repeater {
            // The number of fans, not the list: a new list comes with every reading, and a slider being dragged must
            // not be made again
            model: win.fans.Fans.length
            ColumnLayout {
                id: card
                required property int index
                readonly property var fan: win.fans.Fans[index] ?? ({ setting: {} })
                function change(fields) { Solwind.send("fans.ChangeFan", [fan.id, fields]) }
                Layout.fillWidth: true
                Line { text: card.fan.name + ": " + win.number(card.fan.current, " %") + ", " + win.number(card.fan.rpm, " RPM") + " (" + win.doing(card.fan) + ")" }
                RowLayout {
                    enabled: win.canChange && win.fans.CanSetSpeeds
                    Repeater {
                        model: ["Auto", "Fixed", "Curve"]
                        Button {
                            required property int index
                            required property string modelData
                            text: modelData
                            highlighted: card.fan.setting.mode === index
                            onClicked: card.change({ mode: index })
                        }
                    }
                    Slider {
                        Layout.fillWidth: true
                        from: card.fan.min / 100
                        // While it is held it is the finger's; solwindd paces the writes, so every step may be sent
                        Binding on value { when: !parent.pressed; value: card.fan.setting.fixed ?? 0 }
                        onMoved: card.change({ mode: 1, fixed: value })
                    }
                }
            }
        }

        Button {
            text: win.fans.BoostUntil ? "Max fan off" : "Max fan, 15 min"
            enabled: win.fans.BoostUntil || win.fans.BoostBlocked === ""
            onClicked: Solwind.send("fans.SetBoost", [win.fans.BoostUntil ? 0 : 15])
        }

        Line { text: "Keyboard: " + (Solwind.keyboard.WriteBlocked.reason || Solwind.keyboard.Color + ", " + Solwind.keyboard.BrightnessPercent + " %") }
        Row {
            spacing: 6
            enabled: Solwind.keyboard.WriteBlocked.code === "" && Solwind.keyboard.Rgb
            Repeater {
                model: ["#ff5555", "#50fa7b", "#8be9fd", "#ffffff"]
                Button { required property string modelData; text: modelData; onClicked: Solwind.send("keyboard.SetColor", [modelData]) }
            }
        }

        // The last 10 minutes
        Row {
            Layout.fillWidth: true
            Layout.preferredHeight: 60
            Repeater {
                model: ScriptModel { values: Solwind.history.slice(-120); objectProp: "t" }
                Rectangle { required property var modelData; width: 3; height: 0.6 * (modelData.cpu ?? 0); y: 60 - height; color: "#89b4fa" }
            }
        }
        Line { id: note; color: "#f38ba8" }
        Item { Layout.fillHeight: true }
    }
}
