// The smallest QML client: Solwind's QML module (import Solwind, docs/WRITING-A-UI.md), installed in <prefix>/lib/solwind/qml.
// Run: QML_IMPORT_PATH=/usr/local/lib/solwind/qml qml fans.qml (Qt 6's qml; Arch: qml6)
// Nothing here asks whether solwindd is there yet: without it the lists are empty and WriteBlocked says why.
import QtQuick
import Solwind

Window {
    width: 420; height: 160; visible: true
    title: "Solwind fans"
    Column {
        anchors.centerIn: parent
        spacing: 6
        Text { visible: Solwind.connected; text: "CPU " + (isNaN(Solwind.sensors.Cpu) ? "–" : Math.round(Solwind.sensors.Cpu)) + " °C" }
        Text { text: Solwind.fans.WriteBlocked.reason }
        Repeater {
            model: Solwind.fans.Fans.length          // (the number: the list is a new one with every reading)
            Text {
                required property int index
                readonly property var fan: Solwind.fans.Fans[index] ?? ({})
                text: fan.name + ": " + Math.round(fan.current) + "% (" + fan.state + ")"
            }
        }
    }
    // The sensors are read while somebody shows them
    Component.onCompleted: Solwind.watch("fans", true)
}
