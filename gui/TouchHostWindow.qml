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
    property var theme: null
    property bool fullscreenSurface: false

    width: 1160
    height: 740
    minimumWidth: 800
    minimumHeight: 520
    visible: true
    visibility: fullscreenSurface ? Window.FullScreen : Window.Windowed
    flags: Qt.Window | Qt.WindowDoesNotAcceptFocus
    title: qsTrId("continuity.window.touchTitle")
    color: hostWindow.theme ? hostWindow.theme.background : "#1a1b26"
    font.family: hostWindow.theme ? hostWindow.theme.fontFamily : "monospace"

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
        theme: hostWindow.theme
    }
}
