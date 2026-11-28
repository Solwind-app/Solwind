// A QML client: Solwind's own QML module (installed with Solwind in <prefix>/lib/solwind/qml) mirrors solwindd's
// objects as bindable properties. Run: QML_IMPORT_PATH=/usr/local/lib/solwind/qml qml fans.qml (Qt 6's qml; Arch: qml6)
// It only reads; a change is one call, e.g. Solwind.call("fans", "SetBoost", "x", [15]).
import QtQuick
import Solwind

Window {
    width: 360; height: 140; visible: true
    title: "Solwind fans"
    Column {
        anchors.centerIn: parent
        spacing: 6
        Text { text: Solwind.connected ? "CPU " + Solwind.sensors.Cpu + " °C" : "solwindd isn't running (solwind start)" }
        Repeater {
            model: Solwind.connected ? Solwind.fans.Fans : []
            Text { text: modelData.name + ": " + Math.round(modelData.current) + "% (" + (modelData.auto ? "automatic" : "driven by Solwind") + ")" }
        }
    }
    // The fan page's pace: solwindd reads the sensors while a client says it shows them
    Component.onCompleted: Solwind.watch("fans", true)
}
