// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
// Presentation-only QML surface for Synapse Continuity Touch Auxiliary Display (TD0 + TD2a + TD2b + Suite).
// Styled with live Synapse / Omarchy theme tokens (ContinuityTheme) and owned controls.
// When no secondary touch monitor is registered on the host, clearly explains its role and
// exposes Continuity directly without confusing placeholder widgets.
import QtQuick
import QtQuick.Layouts

Item {
    id: root
    required property var surfaceAdapter
    property var localization: null
    property var theme: null

    property var fallbackTheme: ({
        "background": "#1a1b26",
        "surface": "#13141c",
        "surfaceHover": "#24283b",
        "border": "#414868",
        "accent": "#7aa2f7",
        "accentSoft": "#307aa2f7",
        "onAccent": "#0d1117",
        "urgent": "#f7768e",
        "urgentSoft": "#2cf7768e",
        "onUrgent": "#0d1117",
        "text": "#a9b1d6",
        "muted": "#565f89",
        "fontFamily": "monospace",
        "radius": 8
    })
    readonly property var pal: root.theme ? root.theme : root.fallbackTheme

    implicitWidth: 1120
    implicitHeight: 720

    LayoutMirroring.enabled: root.localization
        ? root.localization.rightToLeft
        : (Application.layoutDirection === Qt.RightToLeft)
    LayoutMirroring.childrenInherit: true

    readonly property bool hasTouchMonitor: root.surfaceAdapter && root.surfaceAdapter.configured
    readonly property bool isAsleep: root.hasTouchMonitor
                                     && (root.surfaceAdapter.powerState === "blank"
                                         || root.surfaceAdapter.powerState === "sleep")
    readonly property bool isDimmed: root.hasTouchMonitor
                                     && root.surfaceAdapter.powerState === "dimmed"

    Rectangle {
        anchors.fill: parent
        color: root.pal.background
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        // Top control bar (only shows auxiliary hardware controls when a secondary touch screen is actually registered)
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 54
            radius: root.pal.radius
            color: root.pal.surface
            border.color: root.pal.border
            border.width: 1

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                spacing: 10

                Rectangle {
                    Layout.preferredWidth: 4
                    Layout.preferredHeight: 24
                    radius: 2
                    color: root.pal.accent
                }

                Text {
                    text: root.hasTouchMonitor && root.surfaceAdapter.displayLabel.length > 0
                          ? root.surfaceAdapter.displayLabel
                          : qsTrId("continuity.header.touchDefault")
                    color: root.pal.text
                    font.family: root.pal.fontFamily
                    font.pixelSize: 15
                    font.bold: true
                }

                Rectangle {
                    visible: root.hasTouchMonitor
                    radius: 6
                    color: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive
                        ? root.pal.accentSoft
                        : root.pal.urgentSoft
                    border.color: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive
                        ? root.pal.accent
                        : root.pal.urgent
                    border.width: 1
                    implicitHeight: 26
                    implicitWidth: badgeLabel.implicitWidth + 16

                    Text {
                        id: badgeLabel
                        anchors.centerIn: parent
                        text: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive
                              ? qsTrId("continuity.badge.touchOnly")
                              : qsTrId("continuity.badge.inputLease")
                        color: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive
                            ? root.pal.accent
                            : root.pal.urgent
                        font.family: root.pal.fontFamily
                        font.pixelSize: 11
                        font.bold: true
                    }
                }

                ContinuityButton {
                    id: touchLeaseBtn
                    visible: root.hasTouchMonitor
                    theme: root.pal
                    text: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive
                          ? qsTrId("continuity.action.unlockInput")
                          : qsTrId("continuity.action.lockTouchOnly")
                    Accessible.name: touchLeaseBtn.text
                    onClicked: {
                        if (!root.surfaceAdapter) return;
                        if (root.surfaceAdapter.touchOnlyActive) {
                            root.surfaceAdapter.requestInputLease(true, true, 300);
                        } else {
                            root.surfaceAdapter.revokeInputLease();
                        }
                    }
                }

                Item { Layout.fillWidth: true }

                ContinuityButton {
                    visible: root.hasTouchMonitor
                    theme: root.pal
                    selected: root.surfaceAdapter && root.surfaceAdapter.selectedMode === "host"
                    text: qsTrId("continuity.tab.hostDeck")
                    Accessible.name: qsTrId("continuity.tab.hostDeck")
                    onClicked: if (root.surfaceAdapter) root.surfaceAdapter.selectedMode = "host"
                }

                ContinuityButton {
                    id: touchFleetBtn
                    theme: root.pal
                    selected: root.surfaceAdapter && root.surfaceAdapter.selectedMode === "fleet"
                    text: qsTrId("continuity.tab.fleetCount").arg(root.surfaceAdapter ? root.surfaceAdapter.verifiedPeerCount : 0)
                    Accessible.name: touchFleetBtn.text
                    onClicked: if (root.surfaceAdapter) root.surfaceAdapter.selectedMode = "fleet"
                }

                ContinuityButton {
                    theme: root.pal
                    selected: !root.surfaceAdapter || root.surfaceAdapter.selectedMode === "suite"
                    text: qsTrId("continuity.tab.suite")
                    Accessible.name: qsTrId("continuity.tab.suite")
                    onClicked: if (root.surfaceAdapter) root.surfaceAdapter.selectedMode = "suite"
                }

                ContinuityButton {
                    id: touchDimBtn
                    visible: root.hasTouchMonitor
                    theme: root.pal
                    text: root.isDimmed ? qsTrId("continuity.action.bright") : qsTrId("continuity.action.dim")
                    Accessible.name: touchDimBtn.text
                    onClicked: {
                        if (!root.surfaceAdapter) return;
                        root.surfaceAdapter.setPowerState(root.isDimmed ? "active" : "dimmed",
                                                          root.isDimmed ? 80 : 20);
                    }
                }

                ContinuityButton {
                    visible: root.hasTouchMonitor
                    theme: root.pal
                    text: qsTrId("continuity.action.sleep")
                    Accessible.name: qsTrId("continuity.action.sleep")
                    onClicked: {
                        if (root.surfaceAdapter) root.surfaceAdapter.setPowerState("sleep", 0);
                    }
                }
            }
        }

        // TD2a Local Companion Widgets (only when a physical touch screen is registered and selected)
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.hasTouchMonitor && root.surfaceAdapter.selectedMode === "host"

            ColumnLayout {
                anchors.fill: parent
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Text {
                        text: root.surfaceAdapter && root.surfaceAdapter.activeProfileTitle.length > 0
                              ? root.surfaceAdapter.activeProfileTitle
                              : qsTrId("continuity.deck.noActiveProfile")
                        color: root.pal.text
                        font.family: root.pal.fontFamily
                        font.pixelSize: 14
                        font.bold: true
                    }

                    Item { Layout.fillWidth: true }

                    ContinuityButton {
                        theme: root.pal
                        text: qsTrId("continuity.deck.autoProfile")
                        Accessible.name: qsTrId("continuity.deck.autoProfile")
                        enabled: root.surfaceAdapter && root.surfaceAdapter.manualPin
                        onClicked: if (root.surfaceAdapter) root.surfaceAdapter.setAutoDashboard()
                    }
                }

                GridLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    columns: root.surfaceAdapter ? Math.max(1, root.surfaceAdapter.gridColumns) : 6
                    rowSpacing: 12
                    columnSpacing: 12

                    Repeater {
                        model: root.surfaceAdapter ? root.surfaceAdapter.activeWidgets : []

                        delegate: Rectangle {
                            id: widgetCard
                            required property var modelData
                            Layout.column: widgetCard.modelData.col
                            Layout.row: widgetCard.modelData.row
                            Layout.columnSpan: Math.max(1, widgetCard.modelData.colSpan)
                            Layout.rowSpan: Math.max(1, widgetCard.modelData.rowSpan)
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            radius: root.pal.radius
                            color: root.pal.surface
                            border.color: root.pal.border
                            border.width: 1

                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 8

                                Text {
                                    text: widgetCard.modelData.title
                                    color: root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }

                                Repeater {
                                    model: widgetCard.modelData.items ? widgetCard.modelData.items : []
                                    delegate: Text {
                                        required property string modelData
                                        text: "• " + modelData
                                        color: root.pal.muted
                                        font.family: root.pal.fontFamily
                                        font.pixelSize: 12
                                    }
                                }

                                Item { Layout.fillHeight: true }
                            }
                        }
                    }
                }
            }
        }

        // TD2b Remote Synapse Fleet overview
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12
            visible: root.surfaceAdapter && root.surfaceAdapter.selectedMode === "fleet"

            Text {
                text: qsTrId("continuity.fleet.heading")
                color: root.pal.text
                font.family: root.pal.fontFamily
                font.pixelSize: 15
                font.bold: true
            }

            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 10
                clip: true
                model: root.surfaceAdapter ? root.surfaceAdapter.remotePeers : []

                delegate: Rectangle {
                    id: peerCard
                    required property var modelData
                    width: ListView.view ? ListView.view.width : 400
                    height: 74
                    radius: root.pal.radius
                    color: root.pal.surface
                    border.color: peerCard.modelData.originProven ? root.pal.accent : root.pal.border
                    border.width: 1

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 14
                        spacing: 12

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            Text {
                                text: root.surfaceAdapter
                                    ? root.surfaceAdapter.peerDisplayName(peerCard.modelData.peer)
                                    : peerCard.modelData.peer
                                color: root.pal.text
                                font.family: root.pal.fontFamily
                                font.pixelSize: 14
                                font.bold: true
                            }
                            Text {
                                text: qsTrId("continuity.fleet.peerMeta")
                                          .arg(peerCard.modelData.trust === "verified"
                                               ? qsTrId("continuity.badge.verified")
                                               : qsTrId("continuity.badge.unverified"))
                                          .arg(peerCard.modelData.os)
                                          .arg(peerCard.modelData.arch)
                                color: root.pal.muted
                                font.family: root.pal.fontFamily
                                font.pixelSize: 12
                            }
                        }
                    }
                }
            }

            Text {
                text: qsTrId("continuity.fleet.pendingSummary")
                          .arg(root.surfaceAdapter ? root.surfaceAdapter.pendingTransferCount : 0)
                color: root.pal.muted
                font.family: root.pal.fontFamily
                font.pixelSize: 12
            }
        }

        // Continuity Suite interactive view (default when no secondary touch display is attached)
        ContinuityPopupContent {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: !root.surfaceAdapter
                || root.surfaceAdapter.selectedMode === "suite"
                || (!root.hasTouchMonitor && root.surfaceAdapter.selectedMode === "host")
            active: visible
            surfaceAdapter: root.surfaceAdapter
            localization: root.localization
            theme: root.theme
        }
    }

    // Software dimming fallback overlay
    Rectangle {
        anchors.fill: parent
        color: "#000000"
        opacity: root.isDimmed ? 0.55 : 0.0
        visible: root.isDimmed
        Behavior on opacity { NumberAnimation { duration: 150 } }
    }

    // Software blank/sleep overlay with Wake-on-Touch
    Rectangle {
        anchors.fill: parent
        color: "#000000"
        visible: root.isAsleep

        Text {
            anchors.centerIn: parent
            text: root.surfaceAdapter && root.surfaceAdapter.wakeOnTouch
                  ? qsTrId("continuity.sleep.wakeOnTouch")
                  : qsTrId("continuity.sleep.asleep")
            color: root.pal.muted
            font.family: root.pal.fontFamily
            font.pixelSize: 15
        }

        TapHandler {
            enabled: root.surfaceAdapter && root.surfaceAdapter.wakeOnTouch
            onTapped: if (root.surfaceAdapter) root.surfaceAdapter.touchWake()
        }
    }
}
