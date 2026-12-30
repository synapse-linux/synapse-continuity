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
    property var theme: null

    width: 960
    height: 720
    minimumWidth: 740
    minimumHeight: 560
    visible: true
    title: qsTrId("continuity.window.panelTitle")
    color: panelWindow.theme ? panelWindow.theme.background : "#1a1b26"
    font.family: panelWindow.theme ? panelWindow.theme.fontFamily : "monospace"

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
        theme: panelWindow.theme
    }
}
