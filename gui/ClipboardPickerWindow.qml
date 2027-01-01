// SPDX-License-Identifier: MIT
// M06-UI: Keyboard-first Multimedia Clipboard History & Quick Picker Window.
// Launched via `synapse-continuity-touch --surface clipboard` (e.g. Super+Ctrl+V).
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: clipWin
    objectName: "continuityClipboardPickerWindow"

    required property var surfaceAdapter
    property var localization: null
    property var theme: null

    width: 680
    height: 540
    minimumWidth: 520
    minimumHeight: 400
    visible: true
    title: qsTrId("continuity.cliphist.title")
    color: clipWin.theme ? clipWin.theme.background : "#14171c"
    font.family: clipWin.theme ? clipWin.theme.fontFamily : "monospace"

    readonly property var pal: clipWin.theme ? clipWin.theme : fallbackPal
    QtObject {
        id: fallbackPal
        readonly property string fontFamily: "monospace"
        readonly property color background: "#14171c"
        readonly property color surface: "#1b1f26"
        readonly property color border: "#323846"
        readonly property color text: "#ece9e2"
        readonly property color muted: "#9aa0ac"
        readonly property color accent: "#f0a830"
        readonly property color accentSoft: "#2d2415"
        readonly property int radius: 6
    }

    property int currentIdx: 0

    function formatSize(bytes) {
        if (bytes >= 1048576) return (bytes / 1048576).toFixed(1) + " MiB";
        if (bytes >= 1024) return (bytes / 1024).toFixed(1) + " KiB";
        return bytes + " B";
    }

    function restoreSelected(closeAfter) {
        const list = clipWin.surfaceAdapter.clipboardHistory;
        if (!list || clipWin.currentIdx < 0 || clipWin.currentIdx >= list.length) return;
        const entry = list[clipWin.currentIdx];
        if (clipWin.surfaceAdapter.restoreClipboardItem(entry.id) && closeAfter) {
            clipWin.close();
        }
    }

    Component.onCompleted: {
        clipWin.surfaceAdapter.refreshClipboardHistory();
        searchField.forceActiveFocus();
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 14
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Text {
                text: qsTrId("continuity.cliphist.title")
                color: clipWin.pal.text
                font.family: clipWin.pal.fontFamily
                font.pixelSize: 16
                font.bold: true
            }

            Item { Layout.fillWidth: true }

            Text {
                text: qsTrId("continuity.cliphist.shortcutHint")
                color: clipWin.pal.muted
                font.family: clipWin.pal.fontFamily
                font.pixelSize: 11
            }
        }

        ContinuityTextField {
            id: searchField
            objectName: "clipboardSearchField"
            Layout.fillWidth: true
            theme: clipWin.pal
            placeholderText: qsTrId("continuity.cliphist.searchPlaceholder")
            Accessible.name: qsTrId("continuity.cliphist.searchPlaceholder")
            text: clipWin.surfaceAdapter.clipboardSearchQuery
            onTextChanged: {
                clipWin.currentIdx = 0;
                clipWin.surfaceAdapter.setClipboardSearchQuery(text);
            }
            Keys.onDownPressed: {
                if (clipWin.currentIdx + 1 < clipList.count) clipWin.currentIdx += 1;
            }
            Keys.onUpPressed: {
                if (clipWin.currentIdx > 0) clipWin.currentIdx -= 1;
            }
            Keys.onReturnPressed: function(ev) {
                clipWin.restoreSelected(!(ev.modifiers & Qt.ShiftModifier));
            }
            Keys.onEscapePressed: clipWin.close()
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Repeater {
                model: [
                    { key: "all",    label: qsTrId("continuity.cliphist.filterAll") },
                    { key: "image",  label: qsTrId("continuity.cliphist.filterImages") },
                    { key: "text",   label: qsTrId("continuity.cliphist.filterText") },
                    { key: "url",    label: qsTrId("continuity.cliphist.filterLinks") },
                    { key: "color",  label: qsTrId("continuity.cliphist.filterColors") },
                    { key: "files",  label: qsTrId("continuity.cliphist.filterFiles") },
                    { key: "pinned", label: qsTrId("continuity.cliphist.filterPinned") }
                ]
                delegate: ContinuityButton {
                    required property var modelData
                    theme: clipWin.pal
                    selected: clipWin.surfaceAdapter.clipboardKindFilter === modelData.key
                    text: modelData.label
                    onClicked: {
                        clipWin.currentIdx = 0;
                        clipWin.surfaceAdapter.setClipboardKindFilter(modelData.key);
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: clipWin.pal.radius
            color: clipWin.pal.surface
            border.width: 1
            border.color: clipWin.pal.border
            clip: true

            Text {
                anchors.centerIn: parent
                visible: clipList.count === 0
                text: qsTrId("continuity.cliphist.empty")
                color: clipWin.pal.muted
                font.family: clipWin.pal.fontFamily
                font.pixelSize: 12
            }

            ListView {
                id: clipList
                objectName: "clipboardHistoryList"
                anchors.fill: parent
                anchors.margins: 6
                spacing: 6
                model: clipWin.surfaceAdapter.clipboardHistory
                currentIndex: clipWin.currentIdx

                delegate: Rectangle {
                    id: rowCard
                    required property int index
                    required property var modelData
                    width: clipList.width
                    implicitHeight: modelData.kind === "image" ? 72 : 56
                    radius: clipWin.pal.radius
                    color: rowCard.index === clipWin.currentIdx ? clipWin.pal.accentSoft : clipWin.pal.background
                    border.width: 1
                    border.color: rowCard.index === clipWin.currentIdx ? clipWin.pal.accent : clipWin.pal.border

                    MouseArea {
                        anchors.fill: parent
                        onClicked: clipWin.currentIdx = rowCard.index
                        onDoubleClicked: {
                            clipWin.currentIdx = rowCard.index;
                            clipWin.restoreSelected(true);
                        }
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 10

                        // Image thumbnail
                        Rectangle {
                            visible: rowCard.modelData.kind === "image"
                            Layout.preferredWidth: 56
                            Layout.preferredHeight: 56
                            radius: 4
                            color: clipWin.pal.surface
                            border.width: 1
                            border.color: clipWin.pal.border
                            clip: true

                            Image {
                                anchors.fill: parent
                                anchors.margins: 2
                                asynchronous: true
                                fillMode: Image.PreserveAspectFit
                                source: (rowCard.modelData.kind === "image" && rowCard.modelData.spoolPath)
                                    ? ("file://" + rowCard.modelData.spoolPath) : ""
                            }
                        }

                        // #HEX Color Swatch
                        Rectangle {
                            visible: rowCard.modelData.kind === "color"
                            Layout.preferredWidth: 36
                            Layout.preferredHeight: 36
                            radius: 6
                            color: rowCard.modelData.colorHex || "#000000"
                            border.width: 1
                            border.color: clipWin.pal.border
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            Text {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: rowCard.modelData.kind === "image"
                                    ? (rowCard.modelData.width + "×" + rowCard.modelData.height + " PNG")
                                    : (rowCard.modelData.kind === "color"
                                        ? rowCard.modelData.colorHex
                                        : (rowCard.modelData.preview || rowCard.modelData.mime))
                                color: clipWin.pal.text
                                font.family: clipWin.pal.fontFamily
                                font.pixelSize: 12
                                font.bold: true
                            }

                            RowLayout {
                                spacing: 8
                                Text {
                                    text: rowCard.modelData.originLabel || rowCard.modelData.originPeer
                                    color: clipWin.pal.accent
                                    font.family: clipWin.pal.fontFamily
                                    font.pixelSize: 10
                                }
                                Text {
                                    text: clipWin.formatSize(rowCard.modelData.bytes)
                                    color: clipWin.pal.muted
                                    font.family: clipWin.pal.fontFamily
                                    font.pixelSize: 10
                                }
                                Text {
                                    visible: Boolean(rowCard.modelData.pinned)
                                    text: qsTrId("continuity.cliphist.pinnedBadge")
                                    color: clipWin.pal.accent
                                    font.family: clipWin.pal.fontFamily
                                    font.pixelSize: 10
                                    font.bold: true
                                }
                            }
                        }
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            ContinuityButton {
                theme: clipWin.pal
                emphasized: true
                enabled: clipList.count > 0
                text: qsTrId("continuity.cliphist.restore")
                onClicked: clipWin.restoreSelected(true)
            }

            ContinuityButton {
                theme: clipWin.pal
                enabled: clipList.count > 0
                text: qsTrId("continuity.cliphist.pinToggle")
                onClicked: {
                    const list = clipWin.surfaceAdapter.clipboardHistory;
                    const entry = list[clipWin.currentIdx];
                    if (entry) clipWin.surfaceAdapter.togglePinClipboardItem(entry.id, !entry.pinned);
                }
            }

            ContinuityButton {
                theme: clipWin.pal
                enabled: clipList.count > 0
                text: qsTrId("continuity.cliphist.delete")
                onClicked: {
                    const list = clipWin.surfaceAdapter.clipboardHistory;
                    const entry = list[clipWin.currentIdx];
                    if (entry) clipWin.surfaceAdapter.deleteClipboardItem(entry.id);
                }
            }

            Item { Layout.fillWidth: true }

            ContinuityButton {
                theme: clipWin.pal
                enabled: clipList.count > 0
                text: qsTrId("continuity.cliphist.clear")
                onClicked: clipWin.surfaceAdapter.clearClipboardHistory(false)
            }
        }
    }
}
