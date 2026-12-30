// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

TextField {
    id: control

    required property var theme

    implicitHeight: 36
    leftPadding: 12
    rightPadding: 12
    topPadding: 7
    bottomPadding: 7
    activeFocusOnTab: true
    selectByMouse: true
    font.family: control.theme ? control.theme.fontFamily : "monospace"
    font.pixelSize: 12
    color: control.theme ? control.theme.text : "#a9b1d6"
    placeholderTextColor: control.theme ? control.theme.muted : "#565f89"
    selectionColor: control.theme ? control.theme.accent : "#7aa2f7"
    selectedTextColor: control.theme ? control.theme.onAccent : "#13141c"

    background: Rectangle {
        radius: control.theme ? control.theme.radius : 8
        color: control.theme ? control.theme.background : "#1a1b26"
        border.width: control.activeFocus ? 2 : 1
        border.color: control.theme
            ? (control.activeFocus ? control.theme.accent : control.theme.border)
            : "#414868"
    }
}
