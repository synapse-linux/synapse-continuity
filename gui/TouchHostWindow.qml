// SPDX-License-Identifier: MIT
// Non-activating host window for Synapse Continuity Touch Auxiliary Surface (TD2a + TD2b).
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

ApplicationWindow {
    id: hostWindow
    objectName: "continuityTouchHostWindow"

    required property var surfaceAdapter
    property bool fullscreenSurface: false

    width: 1280
    height: 720
    minimumWidth: 800
    minimumHeight: 480
    visible: true
    visibility: fullscreenSurface ? Window.FullScreen : Window.Windowed
    flags: Qt.Window | Qt.WindowDoesNotAcceptFocus
    title: qsTr("Synapse Continuity Touch Surface")
    color: "#0b0e13"

    TouchSurface {
        id: touchSurface
        objectName: "continuityTouchSurface"
        anchors.fill: parent
        surfaceAdapter: hostWindow.surfaceAdapter
    }
}
