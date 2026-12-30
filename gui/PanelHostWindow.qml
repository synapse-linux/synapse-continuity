// SPDX-License-Identifier: MIT
// Standalone host window for the Synapse Continuity Desktop / Shell Panel surface.
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

ApplicationWindow {
    id: panelWindow
    objectName: "continuityPanelHostWindow"

    required property var surfaceAdapter
    property var localization: null

    width: 560
    height: 660
    minimumWidth: 440
    minimumHeight: 520
    visible: true
    title: qsTrId("continuity.window.panelTitle")
    color: "#0b0e13"

    onClosing: function(close) {
        if (!popupContent.requestHide()) {
            close.accepted = false;
        }
    }

    ContinuityPopupContent {
        id: popupContent
        objectName: "continuityHostedPopupContent"
        anchors.fill: parent
        surfaceAdapter: panelWindow.surfaceAdapter
        localization: panelWindow.localization
    }
}
