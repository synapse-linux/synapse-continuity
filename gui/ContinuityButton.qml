// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Button {
    id: control

    required property var theme
    property bool emphasized: false
    property bool danger: false
    property bool selected: false
    property int badgeCount: 0
    property string iconName: ""
    property bool alignLeft: false

    implicitHeight: 36
    leftPadding: 12
    rightPadding: 12
    topPadding: 7
    bottomPadding: 7
    hoverEnabled: true
    activeFocusOnTab: true
    font.family: control.theme ? control.theme.fontFamily : "monospace"
    font.pixelSize: 12
    font.bold: control.emphasized || control.selected

    readonly property color fgColor: {
        if (!control.theme) return "#e6edf3";
        if (!control.enabled) return control.theme.muted;
        if (control.emphasized) return control.theme.onAccent;
        if (control.danger) return control.theme.urgent;
        if (control.selected) return control.theme.accent;
        return control.theme.text;
    }

    contentItem: RowLayout {
        spacing: 8

        ContinuityIcon {
            visible: control.iconName.length > 0
            iconName: control.iconName
            iconSize: 18
            strokeColor: control.fgColor
            Layout.alignment: Qt.AlignVCenter
        }

        Text {
            Layout.fillWidth: true
            text: control.text
            font: control.font
            color: control.fgColor
            horizontalAlignment: (control.alignLeft || control.iconName.length > 0)
                ? Text.AlignLeft
                : Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }

        Rectangle {
            visible: control.badgeCount > 0
            implicitWidth: Math.max(20, badgeLabel.implicitWidth + 10)
            implicitHeight: 18
            radius: 9
            color: control.theme
                ? (control.emphasized ? control.theme.onAccent : control.theme.accent)
                : "#7aa2f7"

            Text {
                id: badgeLabel
                anchors.centerIn: parent
                text: String(control.badgeCount)
                font.family: control.theme ? control.theme.fontFamily : "monospace"
                font.pixelSize: 10
                font.bold: true
                color: control.theme
                    ? (control.emphasized ? control.theme.accent : control.theme.onAccent)
                    : "#13141c"
            }
        }
    }

    background: Rectangle {
        radius: control.theme ? control.theme.radius : 8
        opacity: control.enabled ? 1.0 : 0.48
        color: {
            if (!control.theme) return "#13141c";
            if (control.emphasized && control.enabled) return control.theme.accent;
            if (control.danger && control.enabled) return control.theme.urgentSoft;
            if (control.selected) return control.theme.accentSoft;
            if (control.down && control.enabled) return control.theme.accentSoft;
            if (control.hovered && control.enabled) return control.theme.surfaceHover;
            return control.theme.surface;
        }
        border.width: (control.activeFocus || control.selected) ? 2 : 1
        border.color: {
            if (!control.theme) return "#414868";
            if (control.danger && control.enabled) return control.theme.urgent;
            if (control.activeFocus || control.emphasized || control.selected) return control.theme.accent;
            return control.theme.border;
        }
    }
}
