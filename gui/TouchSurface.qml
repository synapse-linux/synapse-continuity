// SPDX-License-Identifier: MIT
// Presentation-only QML surface for Synapse Continuity Touch Auxiliary Display (TD2a + TD2b + Suite).
// Consumes typed projections from SynapseTouchSurfaceAdapter; never parses backend transport,
// never invokes commands directly, and is hosted in a non-activating window (zero focus-steal).
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    required property var surfaceAdapter
    property var localization: null
    implicitWidth: 1280
    implicitHeight: 720

    LayoutMirroring.enabled: root.localization
        ? root.localization.rightToLeft
        : (Application.layoutDirection === Qt.RightToLeft)
    LayoutMirroring.childrenInherit: true

    readonly property bool isAsleep: root.surfaceAdapter
                                     && (root.surfaceAdapter.powerState === "blank"
                                         || root.surfaceAdapter.powerState === "sleep")
    readonly property bool isDimmed: root.surfaceAdapter
                                     && root.surfaceAdapter.powerState === "dimmed"

    Rectangle {
        anchors.fill: parent
        color: "#0b0e13"
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        // Compact status & mode bar
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 56
            radius: 10
            color: "#151a23"
            border.color: "#2b3445"
            border.width: 1

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                spacing: 10

                Label {
                    text: root.surfaceAdapter && root.surfaceAdapter.displayLabel.length > 0
                          ? root.surfaceAdapter.displayLabel
                          : qsTrId("continuity.header.touchDefault")
                    color: "#e6edf3"
                    font.pixelSize: 16
                    font.bold: true
                }

                // Input isolation indicator (Touch-only by default)
                Rectangle {
                    radius: 6
                    color: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive ? "#173326" : "#3d2b12"
                    border.color: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive ? "#2ea043" : "#d29922"
                    border.width: 1
                    implicitHeight: 30
                    implicitWidth: badgeLabel.implicitWidth + 18

                    Label {
                        id: badgeLabel
                        anchors.centerIn: parent
                        text: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive
                              ? qsTrId("continuity.badge.touchOnly")
                              : qsTrId("continuity.badge.inputLease")
                        color: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive ? "#7ee787" : "#f2cc60"
                        font.pixelSize: 12
                        font.bold: true
                    }
                }

                Button {
                    activeFocusOnTab: true
                    text: root.surfaceAdapter && root.surfaceAdapter.touchOnlyActive
                          ? qsTrId("continuity.action.unlockInput")
                          : qsTrId("continuity.action.lockTouchOnly")
                    Accessible.name: text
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

                // Switch between TD2a Local Host Deck, TD2b Remote Synapse Fleet, and Continuity Suite
                Button {
                    activeFocusOnTab: true
                    text: qsTrId("continuity.tab.hostDeck")
                    Accessible.name: qsTrId("continuity.tab.hostDeck")
                    highlighted: root.surfaceAdapter && root.surfaceAdapter.selectedMode === "host"
                    onClicked: if (root.surfaceAdapter) root.surfaceAdapter.selectedMode = "host"
                }

                Button {
                    activeFocusOnTab: true
                    text: qsTrId("continuity.tab.fleetCount").arg(root.surfaceAdapter ? root.surfaceAdapter.verifiedPeerCount : 0)
                    Accessible.name: text
                    highlighted: root.surfaceAdapter && root.surfaceAdapter.selectedMode === "fleet"
                    onClicked: if (root.surfaceAdapter) root.surfaceAdapter.selectedMode = "fleet"
                }

                Button {
                    activeFocusOnTab: true
                    text: qsTrId("continuity.tab.suite")
                    Accessible.name: qsTrId("continuity.tab.suite")
                    highlighted: root.surfaceAdapter && root.surfaceAdapter.selectedMode === "suite"
                    onClicked: if (root.surfaceAdapter) root.surfaceAdapter.selectedMode = "suite"
                }

                Button {
                    activeFocusOnTab: true
                    text: root.isDimmed ? qsTrId("continuity.action.bright") : qsTrId("continuity.action.dim")
                    Accessible.name: text
                    onClicked: {
                        if (!root.surfaceAdapter) return;
                        root.surfaceAdapter.setPowerState(root.isDimmed ? "active" : "dimmed",
                                                          root.isDimmed ? 80 : 20);
                    }
                }

                Button {
                    activeFocusOnTab: true
                    text: qsTrId("continuity.action.sleep")
                    Accessible.name: qsTrId("continuity.action.sleep")
                    onClicked: {
                        if (root.surfaceAdapter) root.surfaceAdapter.setPowerState("sleep", 0);
                    }
                }
            }
        }

        // TD2a Local Host Companion Dashboard view
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: !root.surfaceAdapter || root.surfaceAdapter.selectedMode === "host"

            ColumnLayout {
                anchors.fill: parent
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        text: root.surfaceAdapter && root.surfaceAdapter.activeProfileTitle.length > 0
                              ? root.surfaceAdapter.activeProfileTitle
                              : qsTrId("continuity.deck.noActiveProfile")
                        color: "#c9d1d9"
                        font.pixelSize: 15
                        font.bold: true
                    }

                    Label {
                        text: root.surfaceAdapter && root.surfaceAdapter.resolveReason.length > 0
                              ? "(" + root.surfaceAdapter.resolveReason + ")"
                              : ""
                        color: "#8b949e"
                        font.pixelSize: 12
                    }

                    Item { Layout.fillWidth: true }

                    Button {
                        activeFocusOnTab: true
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
                            radius: 10
                            color: "#161b22"
                            border.color: "#30363d"
                            border.width: 1

                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 8

                                Label {
                                    text: widgetCard.modelData.title
                                    color: "#f0f6fc"
                                    font.pixelSize: 14
                                    font.bold: true
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }

                                Repeater {
                                    model: widgetCard.modelData.items ? widgetCard.modelData.items : []
                                    delegate: CheckBox {
                                        required property string modelData
                                        activeFocusOnTab: true
                                        text: modelData
                                        Accessible.name: modelData
                                        palette.windowText: "#c9d1d9"
                                    }
                                }

                                Item { Layout.fillHeight: true }
                            }
                        }
                    }
                }
            }
        }

        // TD2b Remote Synapse Fleet view
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12
            visible: root.surfaceAdapter && root.surfaceAdapter.selectedMode === "fleet"

            Label {
                text: qsTrId("continuity.fleet.heading")
                color: "#c9d1d9"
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
                    height: 76
                    radius: 10
                    color: "#161b22"
                    border.color: peerCard.modelData.originProven ? "#2ea043" : "#30363d"
                    border.width: 1

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 14
                        spacing: 12

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            Label {
                                text: peerCard.modelData.hostname && peerCard.modelData.hostname.length > 0
                                      ? peerCard.modelData.hostname + " (" + peerCard.modelData.peer + ")"
                                      : peerCard.modelData.peer
                                color: "#f0f6fc"
                                font.pixelSize: 14
                                font.bold: true
                            }
                            Label {
                                text: qsTrId("continuity.fleet.peerMeta")
                                          .arg(peerCard.modelData.trust)
                                          .arg(peerCard.modelData.os)
                                          .arg(peerCard.modelData.arch)
                                color: "#8b949e"
                                font.pixelSize: 12
                            }
                        }
                    }
                }
            }

            Label {
                text: qsTrId("continuity.fleet.pendingSummary")
                          .arg(root.surfaceAdapter ? root.surfaceAdapter.pendingTransferCount : 0)
                color: "#8b949e"
                font.pixelSize: 13
            }
        }

        // Continuity Suite interactive view (Quick Share / Media / Handoff / Ring)
        ContinuityPopupContent {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.surfaceAdapter && root.surfaceAdapter.selectedMode === "suite"
            active: visible
            surfaceAdapter: root.surfaceAdapter
            localization: root.localization
        }
    }

    // Software dimming fallback overlay (independent from primary monitor)
    Rectangle {
        anchors.fill: parent
        color: "#000000"
        opacity: root.isDimmed ? 0.55 : 0.0
        visible: root.isDimmed
        Behavior on opacity { NumberAnimation { duration: 150 } }
    }

    // Software blank/sleep overlay with Wake-on-Touch (never grants mouse/keyboard lease)
    Rectangle {
        anchors.fill: parent
        color: "#000000"
        visible: root.isAsleep

        Label {
            anchors.centerIn: parent
            text: root.surfaceAdapter && root.surfaceAdapter.wakeOnTouch
                  ? qsTrId("continuity.sleep.wakeOnTouch")
                  : qsTrId("continuity.sleep.asleep")
            color: "#30363d"
            font.pixelSize: 15
        }

        TapHandler {
            enabled: root.surfaceAdapter && root.surfaceAdapter.wakeOnTouch
            onTapped: if (root.surfaceAdapter) root.surfaceAdapter.touchWake()
        }
    }
}
