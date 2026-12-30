// SPDX-License-Identifier: MIT
// Non-activating host window for Synapse Continuity Touch Auxiliary Surface (TD2a + TD2b + Suite).
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

ApplicationWindow {
    id: hostWindow
    objectName: "continuityTouchHostWindow"

    required property var surfaceAdapter
    property var localization: null
    property bool fullscreenSurface: false

    width: 1280
    height: 720
    minimumWidth: 800
    minimumHeight: 480
    visible: true
    visibility: fullscreenSurface ? Window.FullScreen : Window.Windowed
    flags: Qt.Window | Qt.WindowDoesNotAcceptFocus
    title: qsTrId("continuity.window.touchTitle")
    color: "#0b0e13"

    onClosing: function(close) {
        if (hostWindow.surfaceAdapter && !hostWindow.surfaceAdapter.requestHide()) {
            close.accepted = false;
        }
    }

    TouchSurface {
        id: touchSurface
        objectName: "continuityTouchSurface"
        anchors.fill: parent
        surfaceAdapter: hostWindow.surfaceAdapter
        localization: hostWindow.localization
    }
}
