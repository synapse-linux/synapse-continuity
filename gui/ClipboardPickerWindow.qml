// SPDX-License-Identifier: MIT
// M06-UI: Keyboard-first split-pane Multimedia Clipboard History & Quick Picker.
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

    width: 860
    height: 520
    minimumWidth: 680
    minimumHeight: 420
    visible: true
    title: qsTrId("continuity.cliphist.title")
    color: "transparent"
    font.family: clipWin.theme ? clipWin.theme.fontFamily : "monospace"

    readonly property var pal: clipWin.theme ? clipWin.theme : fallbackPal
    QtObject {
        id: fallbackPal
        readonly property string fontFamily: "monospace"
        readonly property color background: "#14171c"
        readonly property color surface: "#1b1f26"
        readonly property color surfaceHover: "#242a35"
        readonly property color border: "#323846"
        readonly property color text: "#ece9e2"
        readonly property color muted: "#9aa0ac"
        readonly property color accent: "#f0a830"
        readonly property color accentSoft: "#2d2415"
        readonly property color urgent: "#e06c75"
        readonly property int radius: 8
    }

    readonly property var filterKinds: ["all", "image", "text", "url", "color", "files", "pinned"]

    property int currentIdx: 0
    readonly property var selectedEntry: {
        const list = clipWin.surfaceAdapter.clipboardHistory;
        if (!list || clipWin.currentIdx < 0 || clipWin.currentIdx >= list.length) return null;
        return list[clipWin.currentIdx];
    }
    readonly property string selectedFullText: {
        const entry = clipWin.selectedEntry;
        if (!entry || entry.kind === "image") return "";
        return clipWin.surfaceAdapter.readClipboardItemFullText(entry.id);
    }

    function formatSize(bytes) {
        if (bytes >= 1048576) return (bytes / 1048576).toFixed(1) + " MiB";
        if (bytes >= 1024) return (bytes / 1024).toFixed(1) + " KiB";
        return bytes + " B";
    }

    function hexToRgbLabel(hex) {
        if (!hex || typeof hex !== "string") return "";
        let h = hex.startsWith("#") ? hex.slice(1) : hex;
        if (h.length === 3) {
            h = h[0] + h[0] + h[1] + h[1] + h[2] + h[2];
        }
        if (h.length !== 6) return "";
        const r = parseInt(h.slice(0, 2), 16);
        const g = parseInt(h.slice(2, 4), 16);
        const b = parseInt(h.slice(4, 6), 16);
        if (isNaN(r) || isNaN(g) || isNaN(b)) return "";
        return "rgb(" + r + ", " + g + ", " + b + ")";
    }

    function iconForKind(kind) {
        if (kind === "image") return "file-image";
        if (kind === "code") return "file-code";
        if (kind === "files") return "folder";
        return "clipboard";
    }

    function clampSelection() {
        const list = clipWin.surfaceAdapter.clipboardHistory;
        const len = list ? list.length : 0;
        if (len === 0) {
            clipWin.currentIdx = 0;
        } else if (clipWin.currentIdx >= len) {
            clipWin.currentIdx = len - 1;
        } else if (clipWin.currentIdx < 0) {
            clipWin.currentIdx = 0;
        }
        if (len > 0) {
            clipList.positionViewAtIndex(clipWin.currentIdx, ListView.Contain);
        }
    }

    function moveSelection(delta) {
        const list = clipWin.surfaceAdapter.clipboardHistory;
        const len = list ? list.length : 0;
        if (len === 0) return;
        const next = Math.max(0, Math.min(len - 1, clipWin.currentIdx + delta));
        clipWin.currentIdx = next;
        clipList.positionViewAtIndex(next, ListView.Contain);
    }

    function cycleFilter(delta) {
        const cur = clipWin.surfaceAdapter.clipboardKindFilter;
        const idx = clipWin.filterKinds.indexOf(cur);
        const base = idx >= 0 ? idx : 0;
        const next = (base + delta + clipWin.filterKinds.length) % clipWin.filterKinds.length;
        clipWin.currentIdx = 0;
        clipWin.surfaceAdapter.setClipboardKindFilter(clipWin.filterKinds[next]);
    }

    function restoreAndPasteSelected() {
        const entry = clipWin.selectedEntry;
        if (!entry) return;
        if (clipWin.surfaceAdapter.restoreClipboardItem(entry.id)) {
            clipWin.visible = false;
            pasteTimer.start();
        }
    }

    function restoreOnlySelected() {
        const entry = clipWin.selectedEntry;
        if (!entry) return;
        if (clipWin.surfaceAdapter.restoreClipboardItem(entry.id)) {
            clipWin.close();
        }
    }

    function openSelected() {
        const entry = clipWin.selectedEntry;
        if (!entry) return;
        if (clipWin.surfaceAdapter.openClipboardItem(entry.id)) {
            clipWin.close();
        }
    }

    function pinSelected() {
        const entry = clipWin.selectedEntry;
        if (!entry) return;
        clipWin.surfaceAdapter.togglePinClipboardItem(entry.id, !entry.pinned);
    }

    function deleteSelected() {
        const entry = clipWin.selectedEntry;
        if (!entry) return;
        clipWin.surfaceAdapter.deleteClipboardItem(entry.id);
    }

    function clearUnpinned() {
        clipWin.surfaceAdapter.clearClipboardHistory(false);
    }

    function handleShortcutEvent(event) {
        const ctrl = Boolean(event.modifiers & Qt.ControlModifier);
        const shift = Boolean(event.modifiers & Qt.ShiftModifier);
        const alt = Boolean(event.modifiers & Qt.AltModifier);

        if (event.key === Qt.Key_Escape) {
            clipWin.close();
            event.accepted = true;
            return true;
        }
        if (event.key === Qt.Key_Down || (ctrl && !shift && (event.key === Qt.Key_J || event.key === Qt.Key_N))) {
            clipWin.moveSelection(1);
            event.accepted = true;
            return true;
        }
        if (event.key === Qt.Key_Up || (ctrl && !shift && event.key === Qt.Key_K)) {
            clipWin.moveSelection(-1);
            event.accepted = true;
            return true;
        }
        if (event.key === Qt.Key_PageDown) {
            clipWin.moveSelection(6);
            event.accepted = true;
            return true;
        }
        if (event.key === Qt.Key_PageUp) {
            clipWin.moveSelection(-6);
            event.accepted = true;
            return true;
        }
        if (event.key === Qt.Key_Tab) {
            clipWin.cycleFilter(shift ? -1 : 1);
            event.accepted = true;
            return true;
        }
        if (event.key === Qt.Key_Backtab) {
            clipWin.cycleFilter(-1);
            event.accepted = true;
            return true;
        }
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            if (alt) {
                clipWin.openSelected();
            } else if (shift) {
                clipWin.restoreOnlySelected();
            } else {
                clipWin.restoreAndPasteSelected();
            }
            event.accepted = true;
            return true;
        }
        if (ctrl && shift && event.key === Qt.Key_D) {
            clipWin.clearUnpinned();
            event.accepted = true;
            return true;
        }
        if (ctrl && !shift && event.key === Qt.Key_D) {
            clipWin.deleteSelected();
            event.accepted = true;
            return true;
        }
        if (shift && event.key === Qt.Key_Delete) {
            clipWin.clearUnpinned();
            event.accepted = true;
            return true;
        }
        if (ctrl && !shift && event.key === Qt.Key_P) {
            clipWin.pinSelected();
            event.accepted = true;
            return true;
        }
        return false;
    }

    Timer {
        id: pasteTimer
        interval: 120
        repeat: false
        onTriggered: {
            clipWin.surfaceAdapter.dispatchCompositorPaste();
            Qt.quit();
        }
    }

    Connections {
        target: clipWin.surfaceAdapter
        function onClipboardHistoryChanged() {
            clipWin.clampSelection();
        }
    }

    Component.onCompleted: {
        clipWin.surfaceAdapter.refreshClipboardHistory();
        clipWin.clampSelection();
        searchField.forceActiveFocus();
    }

    Rectangle {
        id: rootFrame
        anchors.fill: parent
        radius: clipWin.pal.radius
        color: clipWin.pal.background
        border.width: 2
        border.color: clipWin.pal.accent
        clip: true
        Keys.onPressed: function(event) {
            clipWin.handleShortcutEvent(event);
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            // Top Walker-style instant search prompt
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                ContinuityIcon {
                    iconName: "clipboard"
                    iconSize: 20
                    strokeColor: clipWin.pal.accent
                    Layout.alignment: Qt.AlignVCenter
                }

                ContinuityTextField {
                    id: searchField
                    objectName: "clipboardSearchField"
                    Layout.fillWidth: true
                    implicitHeight: 40
                    font.pixelSize: 14
                    theme: clipWin.pal
                    placeholderText: qsTrId("continuity.cliphist.searchPlaceholder")
                    Accessible.name: qsTrId("continuity.cliphist.searchPlaceholder")
                    text: clipWin.surfaceAdapter.clipboardSearchQuery
                    onTextChanged: {
                        clipWin.currentIdx = 0;
                        clipWin.surfaceAdapter.setClipboardSearchQuery(text);
                    }
                    Keys.onPressed: function(event) {
                        if (event.key === Qt.Key_Delete &&
                            !(event.modifiers & Qt.ShiftModifier) &&
                            !(event.modifiers & Qt.ControlModifier) &&
                            (searchField.text.length === 0 ||
                             searchField.cursorPosition === searchField.text.length)) {
                            clipWin.deleteSelected();
                            event.accepted = true;
                            return;
                        }
                        clipWin.handleShortcutEvent(event);
                    }
                }

                Rectangle {
                    implicitWidth: Math.max(30, countLabel.implicitWidth + 14)
                    implicitHeight: 28
                    radius: clipWin.pal.radius
                    color: clipWin.pal.surface
                    border.width: 1
                    border.color: clipWin.pal.border

                    Text {
                        id: countLabel
                        anchors.centerIn: parent
                        text: String(clipList.count)
                        color: clipWin.pal.accent
                        font.family: clipWin.pal.fontFamily
                        font.pixelSize: 11
                        font.bold: true
                    }
                }

                Rectangle {
                    implicitWidth: escLabel.implicitWidth + 14
                    implicitHeight: 28
                    radius: clipWin.pal.radius
                    color: clipWin.pal.surface
                    border.width: 1
                    border.color: clipWin.pal.border

                    Text {
                        id: escLabel
                        anchors.centerIn: parent
                        text: "Esc"
                        color: clipWin.pal.muted
                        font.family: clipWin.pal.fontFamily
                        font.pixelSize: 11
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: clipWin.close()
                    }
                }
            }

            // Compact filter pill strip
            RowLayout {
                Layout.fillWidth: true
                spacing: 5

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
                        implicitHeight: 28
                        topPadding: 3
                        bottomPadding: 3
                        leftPadding: 10
                        rightPadding: 10
                        font.pixelSize: 11
                        selected: clipWin.surfaceAdapter.clipboardKindFilter === modelData.key
                        text: modelData.label
                        onClicked: {
                            clipWin.currentIdx = 0;
                            clipWin.surfaceAdapter.setClipboardKindFilter(modelData.key);
                            searchField.forceActiveFocus();
                        }
                    }
                }

                Item { Layout.fillWidth: true }
            }

            // Two-pane split body: left scannable list (52%) + right live preview (48%)
            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 10

                // Left pane: scannable clipboard list
                Rectangle {
                    Layout.fillHeight: true
                    Layout.fillWidth: true
                    Layout.preferredWidth: 52
                    radius: clipWin.pal.radius
                    color: clipWin.pal.surface
                    border.width: 1
                    border.color: clipWin.pal.border
                    clip: true

                    ColumnLayout {
                        anchors.centerIn: parent
                        width: parent.width - 32
                        spacing: 6
                        visible: clipList.count === 0

                        Text {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.WordWrap
                            text: qsTrId("continuity.cliphist.empty")
                            color: clipWin.pal.text
                            font.family: clipWin.pal.fontFamily
                            font.pixelSize: 12
                            font.bold: true
                        }
                        Text {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.WordWrap
                            text: qsTrId("continuity.cliphist.emptyHint")
                            color: clipWin.pal.muted
                            font.family: clipWin.pal.fontFamily
                            font.pixelSize: 11
                        }
                    }

                    ListView {
                        id: clipList
                        objectName: "clipboardHistoryList"
                        anchors.fill: parent
                        anchors.margins: 6
                        spacing: 4
                        clip: true
                        model: clipWin.surfaceAdapter.clipboardHistory
                        currentIndex: clipWin.currentIdx

                        delegate: Rectangle {
                            id: rowCard
                            required property int index
                            required property var modelData
                            readonly property bool isSelected: rowCard.index === clipWin.currentIdx

                            width: clipList.width
                            implicitHeight: modelData.kind === "image" ? 56 : 48
                            radius: Math.max(4, clipWin.pal.radius - 2)
                            color: rowCard.isSelected ? clipWin.pal.accentSoft : "transparent"
                            border.width: rowCard.isSelected ? 1 : 0
                            border.color: clipWin.pal.accent

                            // Crisp 3px left accent strip on selected item
                            Rectangle {
                                visible: rowCard.isSelected
                                width: 3
                                anchors.left: parent.left
                                anchors.top: parent.top
                                anchors.bottom: parent.bottom
                                anchors.topMargin: 6
                                anchors.bottomMargin: 6
                                radius: 2
                                color: clipWin.pal.accent
                            }

                            MouseArea {
                                anchors.fill: parent
                                onClicked: {
                                    clipWin.currentIdx = rowCard.index;
                                    searchField.forceActiveFocus();
                                }
                                onDoubleClicked: {
                                    clipWin.currentIdx = rowCard.index;
                                    clipWin.restoreAndPasteSelected();
                                }
                            }

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 10
                                anchors.rightMargin: 8
                                anchors.topMargin: 5
                                anchors.bottomMargin: 5
                                spacing: 8

                                // Mini image thumbnail
                                Rectangle {
                                    visible: rowCard.modelData.kind === "image"
                                    Layout.preferredWidth: 40
                                    Layout.preferredHeight: 40
                                    radius: 4
                                    color: clipWin.pal.background
                                    border.width: 1
                                    border.color: clipWin.pal.border
                                    clip: true

                                    Image {
                                        anchors.fill: parent
                                        anchors.margins: 1
                                        asynchronous: true
                                        fillMode: Image.PreserveAspectFit
                                        source: (rowCard.modelData.kind === "image" && rowCard.modelData.spoolPath)
                                            ? ("file://" + rowCard.modelData.spoolPath) : ""
                                    }
                                }

                                // Mini color swatch
                                Rectangle {
                                    visible: rowCard.modelData.kind === "color"
                                    Layout.preferredWidth: 24
                                    Layout.preferredHeight: 24
                                    radius: 5
                                    color: rowCard.modelData.colorHex || "#000000"
                                    border.width: 1
                                    border.color: clipWin.pal.border
                                }

                                // Kind icon for text / code / url / files
                                ContinuityIcon {
                                    visible: rowCard.modelData.kind !== "image" && rowCard.modelData.kind !== "color"
                                    iconName: clipWin.iconForKind(rowCard.modelData.kind)
                                    iconSize: 18
                                    strokeColor: rowCard.isSelected ? clipWin.pal.accent : clipWin.pal.muted
                                    Layout.alignment: Qt.AlignVCenter
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 1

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
                                        spacing: 6
                                        Text {
                                            text: rowCard.modelData.originLabel || rowCard.modelData.originPeer
                                            color: rowCard.isSelected ? clipWin.pal.accent : clipWin.pal.muted
                                            font.family: clipWin.pal.fontFamily
                                            font.pixelSize: 10
                                        }
                                        Text {
                                            text: "· " + clipWin.formatSize(rowCard.modelData.bytes)
                                            color: clipWin.pal.muted
                                            font.family: clipWin.pal.fontFamily
                                            font.pixelSize: 10
                                        }
                                    }
                                }

                                Rectangle {
                                    visible: Boolean(rowCard.modelData.pinned)
                                    implicitWidth: pinBadgeText.implicitWidth + 10
                                    implicitHeight: 18
                                    radius: 4
                                    color: clipWin.pal.accentSoft
                                    border.width: 1
                                    border.color: clipWin.pal.accent

                                    Text {
                                        id: pinBadgeText
                                        anchors.centerIn: parent
                                        text: qsTrId("continuity.cliphist.pinnedBadge")
                                        color: clipWin.pal.accent
                                        font.family: clipWin.pal.fontFamily
                                        font.pixelSize: 9
                                        font.bold: true
                                    }
                                }
                            }
                        }
                    }
                }

                // Right pane: live multimedia preview inspector
                Rectangle {
                    Layout.fillHeight: true
                    Layout.fillWidth: true
                    Layout.preferredWidth: 48
                    radius: clipWin.pal.radius
                    color: clipWin.pal.surface
                    border.width: 1
                    border.color: clipWin.pal.border
                    clip: true

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 10

                        // Preview header
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            Text {
                                text: qsTrId("continuity.cliphist.previewTitle")
                                color: clipWin.pal.muted
                                font.family: clipWin.pal.fontFamily
                                font.pixelSize: 11
                                font.bold: true
                            }

                            Rectangle {
                                visible: clipWin.selectedEntry !== null
                                implicitWidth: kindChipLabel.implicitWidth + 12
                                implicitHeight: 20
                                radius: 4
                                color: clipWin.pal.accentSoft
                                border.width: 1
                                border.color: clipWin.pal.accent

                                Text {
                                    id: kindChipLabel
                                    anchors.centerIn: parent
                                    text: clipWin.selectedEntry ? String(clipWin.selectedEntry.kind).toUpperCase() : ""
                                    color: clipWin.pal.accent
                                    font.family: clipWin.pal.fontFamily
                                    font.pixelSize: 10
                                    font.bold: true
                                }
                            }

                            Rectangle {
                                visible: Boolean(clipWin.selectedEntry && clipWin.selectedEntry.pinned)
                                implicitWidth: prevPinLabel.implicitWidth + 10
                                implicitHeight: 20
                                radius: 4
                                color: clipWin.pal.accent

                                Text {
                                    id: prevPinLabel
                                    anchors.centerIn: parent
                                    text: qsTrId("continuity.cliphist.pinnedBadge")
                                    color: clipWin.theme ? clipWin.theme.onAccent : "#14171c"
                                    font.family: clipWin.pal.fontFamily
                                    font.pixelSize: 10
                                    font.bold: true
                                }
                            }

                            Item { Layout.fillWidth: true }
                        }

                        // Preview body
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            radius: Math.max(4, clipWin.pal.radius - 2)
                            color: clipWin.pal.background
                            border.width: 1
                            border.color: clipWin.pal.border
                            clip: true

                            // Image preview
                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 10
                                spacing: 6
                                visible: Boolean(clipWin.selectedEntry && clipWin.selectedEntry.kind === "image")

                                Image {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    asynchronous: true
                                    fillMode: Image.PreserveAspectFit
                                    source: (clipWin.selectedEntry && clipWin.selectedEntry.kind === "image" && clipWin.selectedEntry.spoolPath)
                                        ? ("file://" + clipWin.selectedEntry.spoolPath) : ""
                                }

                                Text {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    color: clipWin.pal.muted
                                    font.family: clipWin.pal.fontFamily
                                    font.pixelSize: 11
                                    text: clipWin.selectedEntry
                                        ? (clipWin.selectedEntry.width + " × " + clipWin.selectedEntry.height + " PNG · " + clipWin.formatSize(clipWin.selectedEntry.bytes))
                                        : ""
                                }
                            }

                            // Color swatch preview
                            ColumnLayout {
                                anchors.centerIn: parent
                                width: parent.width - 32
                                spacing: 10
                                visible: Boolean(clipWin.selectedEntry && clipWin.selectedEntry.kind === "color")

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 110
                                    radius: clipWin.pal.radius
                                    color: (clipWin.selectedEntry && clipWin.selectedEntry.colorHex)
                                        ? clipWin.selectedEntry.colorHex : "#000000"
                                    border.width: 1
                                    border.color: clipWin.pal.border
                                }

                                Text {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    color: clipWin.pal.text
                                    font.family: clipWin.pal.fontFamily
                                    font.pixelSize: 18
                                    font.bold: true
                                    text: (clipWin.selectedEntry && clipWin.selectedEntry.colorHex)
                                        ? clipWin.selectedEntry.colorHex : ""
                                }

                                Text {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    color: clipWin.pal.muted
                                    font.family: clipWin.pal.fontFamily
                                    font.pixelSize: 12
                                    text: (clipWin.selectedEntry && clipWin.selectedEntry.colorHex)
                                        ? clipWin.hexToRgbLabel(clipWin.selectedEntry.colorHex) : ""
                                }
                            }

                            // Text / code / url / files full preview
                            Flickable {
                                anchors.fill: parent
                                anchors.margins: 10
                                contentWidth: width
                                contentHeight: fullTextLabel.implicitHeight
                                clip: true
                                visible: Boolean(clipWin.selectedEntry &&
                                    clipWin.selectedEntry.kind !== "image" &&
                                    clipWin.selectedEntry.kind !== "color")

                                Text {
                                    id: fullTextLabel
                                    width: parent.width
                                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                                    text: clipWin.selectedFullText
                                    color: clipWin.pal.text
                                    font.family: clipWin.pal.fontFamily
                                    font.pixelSize: 12
                                    lineHeight: 1.35
                                }
                            }
                        }

                        // Metadata summary
                        GridLayout {
                            Layout.fillWidth: true
                            columns: 2
                            columnSpacing: 10
                            rowSpacing: 3
                            visible: clipWin.selectedEntry !== null

                            Text {
                                text: qsTrId("continuity.cliphist.metaDevice")
                                color: clipWin.pal.muted
                                font.family: clipWin.pal.fontFamily
                                font.pixelSize: 10
                            }
                            Text {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: clipWin.selectedEntry
                                    ? (clipWin.selectedEntry.originLabel || clipWin.selectedEntry.originPeer || "")
                                    : ""
                                color: clipWin.pal.accent
                                font.family: clipWin.pal.fontFamily
                                font.pixelSize: 10
                                font.bold: true
                            }

                            Text {
                                text: qsTrId("continuity.cliphist.metaType")
                                color: clipWin.pal.muted
                                font.family: clipWin.pal.fontFamily
                                font.pixelSize: 10
                            }
                            Text {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: clipWin.selectedEntry ? (clipWin.selectedEntry.mime || "") : ""
                                color: clipWin.pal.text
                                font.family: clipWin.pal.fontFamily
                                font.pixelSize: 10
                            }

                            Text {
                                text: qsTrId("continuity.cliphist.metaSize")
                                color: clipWin.pal.muted
                                font.family: clipWin.pal.fontFamily
                                font.pixelSize: 10
                            }
                            Text {
                                Layout.fillWidth: true
                                text: clipWin.selectedEntry ? clipWin.formatSize(clipWin.selectedEntry.bytes) : ""
                                color: clipWin.pal.text
                                font.family: clipWin.pal.fontFamily
                                font.pixelSize: 10
                            }
                        }

                        // Action buttons
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            ContinuityButton {
                                theme: clipWin.pal
                                emphasized: true
                                implicitHeight: 30
                                font.pixelSize: 11
                                enabled: clipWin.selectedEntry !== null
                                text: qsTrId("continuity.cliphist.paste")
                                onClicked: clipWin.restoreAndPasteSelected()
                            }

                            ContinuityButton {
                                theme: clipWin.pal
                                implicitHeight: 30
                                font.pixelSize: 11
                                enabled: clipWin.selectedEntry !== null
                                text: qsTrId("continuity.cliphist.copyOnly")
                                onClicked: clipWin.restoreOnlySelected()
                            }

                            ContinuityButton {
                                theme: clipWin.pal
                                implicitHeight: 30
                                font.pixelSize: 11
                                visible: Boolean(clipWin.selectedEntry &&
                                    (clipWin.selectedEntry.kind === "url" ||
                                     clipWin.selectedEntry.kind === "image" ||
                                     clipWin.selectedEntry.kind === "files"))
                                text: qsTrId("continuity.cliphist.open")
                                onClicked: clipWin.openSelected()
                            }

                            Item { Layout.fillWidth: true }

                            ContinuityButton {
                                theme: clipWin.pal
                                implicitHeight: 30
                                leftPadding: 8
                                rightPadding: 8
                                font.pixelSize: 11
                                enabled: clipWin.selectedEntry !== null
                                text: qsTrId("continuity.cliphist.pinToggle")
                                onClicked: clipWin.pinSelected()
                            }

                            ContinuityButton {
                                theme: clipWin.pal
                                danger: true
                                implicitHeight: 30
                                leftPadding: 8
                                rightPadding: 8
                                font.pixelSize: 11
                                enabled: clipWin.selectedEntry !== null
                                text: qsTrId("continuity.cliphist.delete")
                                onClicked: clipWin.deleteSelected()
                            }
                        }
                    }
                }
            }

            // Bottom keyboard shortcut keycap bar
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 30
                radius: Math.max(4, clipWin.pal.radius - 2)
                color: clipWin.pal.surface
                border.width: 1
                border.color: clipWin.pal.border

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 12

                    Repeater {
                        model: [
                            qsTrId("continuity.cliphist.keyPaste"),
                            qsTrId("continuity.cliphist.keyCopy"),
                            qsTrId("continuity.cliphist.keyOpen"),
                            qsTrId("continuity.cliphist.keyDelete"),
                            qsTrId("continuity.cliphist.keyClear"),
                            qsTrId("continuity.cliphist.keyPin"),
                            qsTrId("continuity.cliphist.keyFilter"),
                            qsTrId("continuity.cliphist.keyClose")
                        ]
                        delegate: Text {
                            required property string modelData
                            text: modelData
                            color: clipWin.pal.muted
                            font.family: clipWin.pal.fontFamily
                            font.pixelSize: 10
                        }
                    }

                    Item { Layout.fillWidth: true }
                }
            }
        }
    }
}
