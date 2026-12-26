// A slider for something solwindd sets: bind `setting` to what solwindd says, send `value` in onMoved. While it is held, and for
// a moment after (solwindd's answer to the last step is still on its way), it stays where the finger put it.
import QtQuick
import QtQuick.Controls

Slider {
    id: slider
    property real setting: 0
    property bool held: false
    Binding { target: slider; property: "value"; value: slider.setting; when: !slider.held; restoreMode: Binding.RestoreNone }
    onPressedChanged: if (pressed) { settle.stop(); held = true } else settle.restart()
    Timer { id: settle; interval: 300; onTriggered: slider.held = false }
}
