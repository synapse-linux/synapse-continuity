// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
// Presentation-only QML surface for the Synapse Continuity first-party graphical plugin.
// Integrates live Synapse / Omarchy theme tokens (ContinuityTheme), owned themed controls,
// human-centered task workflows, and an adapter-owned two-step operator consent latch.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    objectName: "continuityPopupContent"

    // Required plugin identity & host lifecycle metadata (synapse.graphical-plugin-manifest/v1)
    readonly property string pluginId: "org.synapse.continuity"
    readonly property string pluginVersion: "0.1.0-alpha.1"
    readonly property string hostApiId: "synapse.shell.graphical-plugin"
    readonly property int hostApiVersion: 1
    readonly property string pluginSurface: "shell-panel"

    required property var surfaceAdapter
    property var localization: null
    property var theme: null
    property bool active: true
    property bool fileBrowserOpen: false
    property var gestureOwners: []

    // Fallback Tokyo Night tokens when hosted in unit tests without a live ContinuityTheme instance
    property var themeTokens: ({
        "displayName": "Tokyo Night",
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

    readonly property var pal: root.theme ? root.theme : root.themeTokens

    readonly property bool surfaceCompatible: root.surfaceAdapter !== null
        && root.surfaceAdapter !== undefined
        && root.surfaceAdapter.surfaceApi === "synapse.continuity.panel/v1"
        && typeof root.surfaceAdapter.requestHide === "function"
        && typeof root.surfaceAdapter.requestUnload === "function"
    readonly property bool functionalReady: root.surfaceCompatible && root.surfaceAdapter.loaded === true
    readonly property bool interactionAllowed: root.active && root.surfaceCompatible
        && root.surfaceAdapter.canInteract === true

    readonly property bool hasTargetDevice: root.surfaceCompatible
        && root.surfaceAdapter.selectedPeerId.length > 0
    readonly property string activeTab: root.surfaceCompatible
        ? root.surfaceAdapter.selectedSuiteTab
        : "share"

    implicitWidth: 780
    implicitHeight: 680
    enabled: root.active && root.surfaceCompatible

    LayoutMirroring.enabled: root.localization
        ? root.localization.rightToLeft
        : (Application.layoutDirection === Qt.RightToLeft)
    LayoutMirroring.childrenInherit: true

    function requestHide() {
        return root.gestureOwners.length === 0
            && (!root.surfaceCompatible || root.surfaceAdapter.requestHide() === true);
    }

    function requestUnload() {
        return root.gestureOwners.length === 0
            && (!root.surfaceCompatible || root.surfaceAdapter.requestUnload() === true);
    }

    function gestureOpened(owner) {
        if (root.gestureOwners.indexOf(owner) < 0) {
            root.gestureOwners = root.gestureOwners.concat([owner]);
        }
    }

    function gestureClosed(owner) {
        root.gestureOwners = root.gestureOwners.filter(function(item) {
            return item && item !== owner;
        });
    }

    function feedbackText() {
        if (!root.surfaceCompatible) return "";
        const err = root.surfaceAdapter.lastError || "";
        if (err !== "") {
            if (err === "invalid-handoff-request") return qsTrId("continuity.feedback.errHandoff");
            if (err === "invalid-file-path") return qsTrId("continuity.feedback.errFile");
            if (err === "invalid-destination-path") return qsTrId("continuity.feedback.errDest");
            return qsTrId("continuity.feedback.errGeneric");
        }
        const st = root.surfaceAdapter.lastStatus || "";
        if (st === "clipboard-sent") return qsTrId("continuity.feedback.clipboardSent");
        if (st === "file-sent") return qsTrId("continuity.feedback.fileSent");
        if (st === "transfer-save-ok") return qsTrId("continuity.feedback.fileSaved");
        if (st === "transfer-accept-ok" || st === "message-copy-ok") return qsTrId("continuity.feedback.copiedClipboard");
        if (st === "handoff-sent") return qsTrId("continuity.feedback.handoffSent");
        if (st === "handoff-accept-ok") return qsTrId("continuity.feedback.handoffAccepted");
        if (st === "handoff-dismissed" || st === "message-dismiss-ok") return qsTrId("continuity.feedback.itemRemoved");
        if (st === "ring-armed") return qsTrId("continuity.feedback.ringArmed");
        if (st === "ring-disarmed") return qsTrId("continuity.feedback.ringDisarmed");
        if (st === "ring-sent") return qsTrId("continuity.feedback.ringSent");
        if (st === "media-snapshot-sent") return qsTrId("continuity.feedback.mediaSent");
        return "";
    }

    function confirmHeadingText() {
        if (!root.surfaceCompatible) return "";
        const act = root.surfaceAdapter.confirmationAction;
        if (act === "transfer-save") return qsTrId("continuity.confirm.saveTitle");
        if (act === "transfer-accept" || act === "message-copy") return qsTrId("continuity.confirm.copyTitle");
        if (act === "handoff-accept") return qsTrId("continuity.confirm.handoffTitle");
        return qsTrId("continuity.confirm.heading");
    }

    Rectangle {
        anchors.fill: parent
        color: root.pal.background
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 18
        spacing: 12
        visible: root.surfaceCompatible

        // 1. Synapse Header Bar (matches synapse-settings visual identity)
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: headerRow.implicitHeight + 24
            radius: root.pal.radius
            color: root.pal.surface
            border.color: root.pal.border
            border.width: 1

            RowLayout {
                id: headerRow
                anchors.fill: parent
                anchors.margins: 12
                spacing: 12

                Rectangle {
                    Layout.preferredWidth: 4
                    Layout.preferredHeight: 34
                    radius: 2
                    color: root.pal.accent
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Text {
                        text: qsTrId("continuity.panel.title")
                        color: root.pal.text
                        font.family: root.pal.fontFamily
                        font.pixelSize: 17
                        font.bold: true
                    }

                    Text {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: qsTrId("continuity.panel.subtitle")
                        color: root.pal.muted
                        font.family: root.pal.fontFamily
                        font.pixelSize: 11
                    }
                }

                ContinuityButton {
                    objectName: "continuityRefreshButton"
                    theme: root.pal
                    text: qsTrId("continuity.action.refresh")
                    Accessible.name: qsTrId("continuity.action.refresh")
                    onClicked: if (root.surfaceCompatible) root.surfaceAdapter.refresh()
                }
            }
        }

        // 2. Connected Devices Selector Bar (Human device names, clear empty state)
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: deviceBarCol.implicitHeight + 20
            radius: root.pal.radius
            color: root.pal.surface
            border.color: root.pal.border
            border.width: 1

            ColumnLayout {
                id: deviceBarCol
                anchors.fill: parent
                anchors.margins: 10
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Text {
                        text: qsTrId("continuity.panel.peerTarget")
                        color: root.pal.text
                        font.family: root.pal.fontFamily
                        font.pixelSize: 12
                        font.bold: true
                    }

                    Item { Layout.fillWidth: true }

                    Rectangle {
                        visible: root.hasTargetDevice
                        radius: 6
                        color: root.pal.accentSoft
                        border.color: root.pal.accent
                        border.width: 1
                        implicitHeight: 22
                        implicitWidth: secBadgeText.implicitWidth + 14

                        Text {
                            id: secBadgeText
                            anchors.centerIn: parent
                            text: qsTrId("continuity.badge.encryptedChannel")
                            color: root.pal.accent
                            font.family: root.pal.fontFamily
                            font.pixelSize: 10
                            font.bold: true
                        }
                    }
                }

                Text {
                    Layout.fillWidth: true
                    visible: !root.surfaceCompatible || root.surfaceAdapter.peerDevices.length === 0
                    wrapMode: Text.WordWrap
                    text: qsTrId("continuity.panel.noPeersHint")
                    color: root.pal.muted
                    font.family: root.pal.fontFamily
                    font.pixelSize: 11
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    visible: root.surfaceCompatible && root.surfaceAdapter.peerDevices.length > 0

                    Repeater {
                        model: root.surfaceCompatible ? root.surfaceAdapter.peerDevices : []

                        delegate: ContinuityButton {
                            id: devChip
                            required property var modelData
                            theme: root.pal
                            selected: root.surfaceCompatible
                                && root.surfaceAdapter.selectedPeerId === devChip.modelData.peerId
                            text: devChip.modelData.subtitle && devChip.modelData.subtitle.length > 0
                                ? (devChip.modelData.name + "  •  " + devChip.modelData.subtitle)
                                : devChip.modelData.name
                            Accessible.name: devChip.modelData.name
                            onClicked: {
                                if (root.surfaceCompatible) {
                                    root.surfaceAdapter.selectedPeerId = devChip.modelData.peerId;
                                }
                            }
                        }
                    }
                }
            }
        }

        // 3. Feedback Banner (human-readable status or error)
        Rectangle {
            Layout.fillWidth: true
            visible: root.feedbackText().length > 0
            implicitHeight: feedbackRow.implicitHeight + 16
            radius: root.pal.radius
            color: root.surfaceCompatible && (root.surfaceAdapter.lastError || "").length > 0
                ? root.pal.urgentSoft
                : root.pal.accentSoft
            border.color: root.surfaceCompatible && (root.surfaceAdapter.lastError || "").length > 0
                ? root.pal.urgent
                : root.pal.accent
            border.width: 1

            RowLayout {
                id: feedbackRow
                anchors.fill: parent
                anchors.margins: 8
                spacing: 10

                Text {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: root.feedbackText()
                    color: root.pal.text
                    font.family: root.pal.fontFamily
                    font.pixelSize: 12
                }

                ContinuityButton {
                    theme: root.pal
                    implicitHeight: 28
                    text: qsTrId("continuity.action.close")
                    Accessible.name: qsTrId("continuity.action.close")
                    onClicked: if (root.surfaceCompatible) root.surfaceAdapter.clearFeedback()
                }
            }
        }

        // 4. Two-Step Operator Confirmation Card (human language + editable save path)
        Rectangle {
            objectName: "continuityConsentBanner"
            Layout.fillWidth: true
            visible: root.surfaceCompatible && root.surfaceAdapter.confirmationPending
            implicitHeight: confirmCol.implicitHeight + 24
            radius: root.pal.radius
            color: root.pal.surface
            border.color: root.pal.accent
            border.width: 2

            ColumnLayout {
                id: confirmCol
                anchors.fill: parent
                anchors.margins: 12
                spacing: 8

                Text {
                    text: root.confirmHeadingText()
                    color: root.pal.text
                    font.family: root.pal.fontFamily
                    font.pixelSize: 14
                    font.bold: true
                }

                Text {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: root.surfaceCompatible
                        ? qsTrId("continuity.confirm.fromDevice")
                              .arg(root.surfaceAdapter.confirmationPeerName)
                              .arg(root.surfaceAdapter.confirmationTrust === "verified"
                                   ? qsTrId("continuity.badge.verified")
                                   : qsTrId("continuity.badge.unverified"))
                        : ""
                    color: root.pal.muted
                    font.family: root.pal.fontFamily
                    font.pixelSize: 12
                }

                // Editable destination path when saving an incoming file
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    visible: root.surfaceCompatible
                        && root.surfaceAdapter.confirmationAction === "transfer-save"

                    Text {
                        text: qsTrId("continuity.confirm.saveDestinationLabel")
                        color: root.pal.text
                        font.family: root.pal.fontFamily
                        font.pixelSize: 11
                    }

                    ContinuityTextField {
                        id: confirmPathField
                        Layout.fillWidth: true
                        theme: root.pal
                        text: root.surfaceCompatible ? root.surfaceAdapter.confirmationDetail : ""
                        Accessible.name: qsTrId("continuity.confirm.saveDestinationLabel")
                        onTextEdited: {
                            if (root.surfaceCompatible) {
                                root.surfaceAdapter.confirmationDetail = confirmPathField.text;
                            }
                        }
                    }
                }

                Text {
                    Layout.fillWidth: true
                    visible: root.surfaceCompatible
                        && root.surfaceAdapter.confirmationAction === "handoff-accept"
                    elide: Text.ElideRight
                    text: root.surfaceCompatible ? root.surfaceAdapter.confirmationDetail : ""
                    color: root.pal.accent
                    font.family: root.pal.fontFamily
                    font.pixelSize: 12
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Item { Layout.fillWidth: true }

                    ContinuityButton {
                        objectName: "continuityConsentCancelButton"
                        theme: root.pal
                        text: qsTrId("continuity.confirm.cancel")
                        Accessible.name: qsTrId("continuity.confirm.cancel")
                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.cancelStagedAction()
                    }

                    ContinuityButton {
                        objectName: "continuityConsentConfirmButton"
                        theme: root.pal
                        emphasized: true
                        text: qsTrId("continuity.confirm.approve")
                        Accessible.name: qsTrId("continuity.confirm.approve")
                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.confirmStagedAction()
                    }
                }
            }
        }

        // 5. Task Navigation Tabs (with live badge counts)
        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            ContinuityButton {
                objectName: "continuityTabQuickShare"
                Layout.fillWidth: true
                theme: root.pal
                selected: root.activeTab === "share"
                badgeCount: root.surfaceCompatible
                    ? (root.surfaceAdapter.pendingTransferCount + root.surfaceAdapter.inboxMessageCount)
                    : 0
                text: qsTrId("continuity.tab.quickShare")
                Accessible.name: qsTrId("continuity.tab.quickShare")
                onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "share"
            }

            ContinuityButton {
                objectName: "continuityTabHandoff"
                Layout.fillWidth: true
                theme: root.pal
                selected: root.activeTab === "handoff"
                badgeCount: root.surfaceCompatible ? root.surfaceAdapter.handoffOfferCount : 0
                text: qsTrId("continuity.tab.handoff")
                Accessible.name: qsTrId("continuity.tab.handoff")
                onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "handoff"
            }

            ContinuityButton {
                objectName: "continuityTabMedia"
                Layout.fillWidth: true
                theme: root.pal
                selected: root.activeTab === "media"
                badgeCount: root.surfaceCompatible
                    ? (root.surfaceAdapter.localMediaCount + root.surfaceAdapter.peerMediaCount)
                    : 0
                text: qsTrId("continuity.tab.media")
                Accessible.name: qsTrId("continuity.tab.media")
                onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "media"
            }

            ContinuityButton {
                objectName: "continuityTabRing"
                Layout.fillWidth: true
                theme: root.pal
                selected: root.activeTab === "ring"
                badgeCount: root.surfaceCompatible ? root.surfaceAdapter.ringEventCount : 0
                text: qsTrId("continuity.tab.ring")
                Accessible.name: qsTrId("continuity.tab.ring")
                onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "ring"
            }
        }

        // 6. Scrollable Content Area for the Active Task Tab
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            clip: true

            ColumnLayout {
                width: parent.width
                spacing: 12

                // ============================================================
                // TAB 1: APPUNTI E FILE (Clipboard & File Sharing)
                // ============================================================
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    visible: root.activeTab === "share"

                    // A. Incoming Files & Clipboard Items (shown prominently first!)
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: incomingCol.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.surfaceCompatible && root.surfaceAdapter.pendingTransferCount > 0
                            ? root.pal.accent
                            : root.pal.border
                        border.width: 1

                        ColumnLayout {
                            id: incomingCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 10

                            Text {
                                text: qsTrId("continuity.share.pendingHeading")
                                    .arg(root.surfaceCompatible ? root.surfaceAdapter.pendingTransferCount : 0)
                                color: root.pal.text
                                font.family: root.pal.fontFamily
                                font.pixelSize: 14
                                font.bold: true
                            }

                            Text {
                                Layout.fillWidth: true
                                visible: !root.surfaceCompatible || root.surfaceAdapter.pendingTransferCount === 0
                                wrapMode: Text.WordWrap
                                text: qsTrId("continuity.share.noPendingHint")
                                color: root.pal.muted
                                font.family: root.pal.fontFamily
                                font.pixelSize: 11
                            }

                            Repeater {
                                model: root.surfaceCompatible ? root.surfaceAdapter.pendingTransfers : []

                                delegate: Rectangle {
                                    id: trxCard
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: trxRow.implicitHeight + 20
                                    radius: root.pal.radius
                                    color: root.pal.background
                                    border.color: root.pal.border
                                    border.width: 1

                                    RowLayout {
                                        id: trxRow
                                        anchors.fill: parent
                                        anchors.margins: 10
                                        spacing: 10

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 3

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: (trxCard.modelData.fileName && trxCard.modelData.fileName.length > 0
                                                       ? trxCard.modelData.fileName
                                                       : qsTrId("continuity.share.clipboardItem"))
                                                      + "  (" + (trxCard.modelData.sizeText || "") + ")"
                                                color: root.pal.text
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 13
                                                font.bold: true
                                            }

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: qsTrId("continuity.share.sentBy")
                                                    .arg(trxCard.modelData.peerName || trxCard.modelData.peer)
                                                    .arg(trxCard.modelData.trust === "verified"
                                                         ? qsTrId("continuity.badge.verified")
                                                         : qsTrId("continuity.badge.unverified"))
                                                color: root.pal.muted
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 11
                                            }
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            text: qsTrId("continuity.share.applyClipboard")
                                            Accessible.name: qsTrId("continuity.share.applyClipboard")
                                            onClicked: {
                                                if (root.surfaceCompatible) {
                                                    root.surfaceAdapter.stageTransferAccept(trxCard.modelData.id);
                                                }
                                            }
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            emphasized: true
                                            text: qsTrId("continuity.share.saveDisk")
                                            Accessible.name: qsTrId("continuity.share.saveDisk")
                                            onClicked: {
                                                if (root.surfaceCompatible) {
                                                    root.surfaceAdapter.stageTransferSave(trxCard.modelData.id, "");
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // B. Send Current System Clipboard
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: clipSendRow.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.pal.border
                        border.width: 1

                        RowLayout {
                            id: clipSendRow
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 12

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 3

                                Text {
                                    text: qsTrId("continuity.share.clipboardTitle")
                                    color: root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 14
                                    font.bold: true
                                }

                                Text {
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    text: qsTrId("continuity.share.clipboardHint")
                                    color: root.pal.muted
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 11
                                }
                            }

                            ContinuityButton {
                                objectName: "continuitySendClipboardButton"
                                theme: root.pal
                                emphasized: true
                                enabled: root.hasTargetDevice
                                text: qsTrId("continuity.share.sendClipboard")
                                Accessible.name: qsTrId("continuity.share.sendClipboard")
                                onClicked: {
                                    if (root.surfaceCompatible) {
                                        root.surfaceAdapter.sendClipboardToPeer(
                                            root.surfaceAdapter.selectedPeerId,
                                            root.surfaceAdapter.cryptoRequired);
                                    }
                                }
                            }
                        }
                    }

                    // C. Send a Local File (with themed in-window file chooser!)
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: fileSendCol.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.pal.border
                        border.width: 1

                        ColumnLayout {
                            id: fileSendCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 10

                            Text {
                                text: qsTrId("continuity.share.fileTitle")
                                color: root.pal.text
                                font.family: root.pal.fontFamily
                                font.pixelSize: 14
                                font.bold: true
                            }

                            Text {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                text: qsTrId("continuity.share.fileHint")
                                color: root.pal.muted
                                font.family: root.pal.fontFamily
                                font.pixelSize: 11
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                ContinuityTextField {
                                    id: shareFileField
                                    objectName: "continuityShareFileField"
                                    Layout.fillWidth: true
                                    theme: root.pal
                                    placeholderText: qsTrId("continuity.share.filePlaceholder")
                                    Accessible.name: qsTrId("continuity.share.filePlaceholder")
                                    text: root.surfaceCompatible ? root.surfaceAdapter.draftFilePath : ""
                                    onTextEdited: {
                                        if (root.surfaceCompatible) {
                                            root.surfaceAdapter.draftFilePath = shareFileField.text;
                                        }
                                    }
                                }

                                ContinuityButton {
                                    theme: root.pal
                                    selected: root.fileBrowserOpen
                                    text: qsTrId("continuity.share.browse")
                                    Accessible.name: qsTrId("continuity.share.browse")
                                    onClicked: {
                                        if (!root.surfaceCompatible) return;
                                        if (!root.fileBrowserOpen) {
                                            root.surfaceAdapter.browseDirectory("");
                                            root.fileBrowserOpen = true;
                                        } else {
                                            root.fileBrowserOpen = false;
                                        }
                                    }
                                }

                                ContinuityButton {
                                    objectName: "continuitySendFileButton"
                                    theme: root.pal
                                    emphasized: true
                                    enabled: root.hasTargetDevice
                                        && root.surfaceAdapter.draftFilePath.length > 0
                                    text: qsTrId("continuity.share.sendFile")
                                    Accessible.name: qsTrId("continuity.share.sendFile")
                                    onClicked: {
                                        if (root.surfaceCompatible) {
                                            root.surfaceAdapter.sendFileToPeer(
                                                root.surfaceAdapter.selectedPeerId,
                                                root.surfaceAdapter.draftFilePath,
                                                root.surfaceAdapter.cryptoRequired);
                                        }
                                    }
                                }
                            }

                            // Inline 100%-Themed File Picker Sheet
                            Rectangle {
                                Layout.fillWidth: true
                                visible: root.fileBrowserOpen
                                implicitHeight: 230
                                radius: root.pal.radius
                                color: root.pal.background
                                border.color: root.pal.accent
                                border.width: 1

                                ColumnLayout {
                                    anchors.fill: parent
                                    anchors.margins: 8
                                    spacing: 6

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8

                                        ContinuityButton {
                                            theme: root.pal
                                            implicitHeight: 28
                                            text: qsTrId("continuity.share.parentFolder")
                                            Accessible.name: qsTrId("continuity.share.parentFolder")
                                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.browseParentDirectory()
                                        }

                                        Text {
                                            Layout.fillWidth: true
                                            elide: Text.ElideLeft
                                            text: root.surfaceCompatible ? root.surfaceAdapter.browserDir : ""
                                            color: root.pal.muted
                                            font.family: root.pal.fontFamily
                                            font.pixelSize: 11
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            implicitHeight: 28
                                            text: qsTrId("continuity.action.close")
                                            Accessible.name: qsTrId("continuity.action.close")
                                            onClicked: root.fileBrowserOpen = false
                                        }
                                    }

                                    ListView {
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        clip: true
                                        spacing: 4
                                        model: root.surfaceCompatible ? root.surfaceAdapter.browserEntries : []

                                        delegate: ContinuityButton {
                                            id: entryBtn
                                            required property var modelData
                                            width: ListView.view ? ListView.view.width : 400
                                            implicitHeight: 30
                                            theme: root.pal
                                            text: entryBtn.modelData.isDir
                                                ? (qsTrId("continuity.share.folderPrefix") + "  " + entryBtn.modelData.name)
                                                : (entryBtn.modelData.name + "  (" + entryBtn.modelData.sizeText + ")")
                                            Accessible.name: entryBtn.modelData.name
                                            onClicked: {
                                                if (!root.surfaceCompatible) return;
                                                if (entryBtn.modelData.isDir) {
                                                    root.surfaceAdapter.browseDirectory(entryBtn.modelData.path);
                                                } else {
                                                    root.surfaceAdapter.draftFilePath = entryBtn.modelData.path;
                                                    root.fileBrowserOpen = false;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // D. Received Short Notes & Links (only shown when messages exist)
                    Rectangle {
                        Layout.fillWidth: true
                        visible: root.surfaceCompatible && root.surfaceAdapter.inboxMessageCount > 0
                        implicitHeight: msgCol.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.pal.border
                        border.width: 1

                        ColumnLayout {
                            id: msgCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 8

                            Text {
                                text: qsTrId("continuity.share.messagesHeading")
                                    .arg(root.surfaceCompatible ? root.surfaceAdapter.inboxMessageCount : 0)
                                color: root.pal.text
                                font.family: root.pal.fontFamily
                                font.pixelSize: 14
                                font.bold: true
                            }

                            Repeater {
                                model: root.surfaceCompatible ? root.surfaceAdapter.inboxMessages : []

                                delegate: Rectangle {
                                    id: msgCard
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: msgRow.implicitHeight + 16
                                    radius: root.pal.radius
                                    color: root.pal.background
                                    border.color: root.pal.border
                                    border.width: 1

                                    RowLayout {
                                        id: msgRow
                                        anchors.fill: parent
                                        anchors.margins: 8
                                        spacing: 8

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 2

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: msgCard.modelData.title && msgCard.modelData.title.length > 0
                                                    ? msgCard.modelData.title
                                                    : (msgCard.modelData.peerName || msgCard.modelData.peer)
                                                color: root.pal.text
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 12
                                                font.bold: true
                                            }

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: msgCard.modelData.body || ""
                                                color: root.pal.muted
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 11
                                            }
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            text: qsTrId("continuity.share.copyMessage")
                                            Accessible.name: qsTrId("continuity.share.copyMessage")
                                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.stageMessageCopy(msgCard.modelData.id)
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            text: qsTrId("continuity.share.dismissMessage")
                                            Accessible.name: qsTrId("continuity.share.dismissMessage")
                                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.stageMessageDismiss(msgCard.modelData.id)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // ============================================================
                // TAB 2: PASSA LINK / ATTIVITÀ (Activity Handoff)
                // ============================================================
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    visible: root.activeTab === "handoff"

                    // A. Incoming Activities from Other Devices
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: handoffInCol.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.surfaceCompatible && root.surfaceAdapter.handoffOfferCount > 0
                            ? root.pal.accent
                            : root.pal.border
                        border.width: 1

                        ColumnLayout {
                            id: handoffInCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 10

                            Text {
                                text: qsTrId("continuity.handoff.incomingHeading")
                                    .arg(root.surfaceCompatible ? root.surfaceAdapter.handoffOfferCount : 0)
                                color: root.pal.text
                                font.family: root.pal.fontFamily
                                font.pixelSize: 14
                                font.bold: true
                            }

                            Text {
                                Layout.fillWidth: true
                                visible: !root.surfaceCompatible || root.surfaceAdapter.handoffOfferCount === 0
                                wrapMode: Text.WordWrap
                                text: qsTrId("continuity.handoff.noIncomingHint")
                                color: root.pal.muted
                                font.family: root.pal.fontFamily
                                font.pixelSize: 11
                            }

                            Repeater {
                                model: root.surfaceCompatible ? root.surfaceAdapter.handoffOffers : []

                                delegate: Rectangle {
                                    id: handoffCard
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: handoffRow.implicitHeight + 20
                                    radius: root.pal.radius
                                    color: root.pal.background
                                    border.color: root.pal.border
                                    border.width: 1

                                    RowLayout {
                                        id: handoffRow
                                        anchors.fill: parent
                                        anchors.margins: 10
                                        spacing: 10

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 3

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: handoffCard.modelData.title && handoffCard.modelData.title.length > 0
                                                    ? handoffCard.modelData.title
                                                    : handoffCard.modelData.uri
                                                color: root.pal.text
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 13
                                                font.bold: true
                                            }

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: handoffCard.modelData.uri
                                                color: root.pal.accent
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 11
                                            }

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: qsTrId("continuity.share.sentBy")
                                                    .arg(handoffCard.modelData.peerName || handoffCard.modelData.peer)
                                                    .arg(handoffCard.modelData.trust === "verified"
                                                         ? qsTrId("continuity.badge.verified")
                                                         : qsTrId("continuity.badge.unverified"))
                                                color: root.pal.muted
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 11
                                            }
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            text: qsTrId("continuity.handoff.dismissAction")
                                            Accessible.name: qsTrId("continuity.handoff.dismissAction")
                                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.dismissHandoff(handoffCard.modelData.id)
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            emphasized: true
                                            enabled: !handoffCard.modelData.expired
                                            text: qsTrId("continuity.handoff.acceptAction")
                                            Accessible.name: qsTrId("continuity.handoff.acceptAction")
                                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.stageHandoffAccept(handoffCard.modelData.id, true)
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // B. Send Link or Activity to Another Computer
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: handoffSendCol.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.pal.border
                        border.width: 1

                        ColumnLayout {
                            id: handoffSendCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 10

                            Text {
                                text: qsTrId("continuity.handoff.sendHeading")
                                color: root.pal.text
                                font.family: root.pal.fontFamily
                                font.pixelSize: 14
                                font.bold: true
                            }

                            Text {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                text: qsTrId("continuity.handoff.sendHint")
                                color: root.pal.muted
                                font.family: root.pal.fontFamily
                                font.pixelSize: 11
                            }

                            // Preset destination type chips (no reverse-DNS guessing required!)
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Text {
                                    text: qsTrId("continuity.handoff.kindLabel")
                                    color: root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 12
                                }

                                ContinuityButton {
                                    theme: root.pal
                                    selected: root.surfaceCompatible
                                        && root.surfaceAdapter.draftHandoffAppId === "org.synapse.browser"
                                    text: qsTrId("continuity.handoff.kindWeb")
                                    Accessible.name: qsTrId("continuity.handoff.kindWeb")
                                    onClicked: if (root.surfaceCompatible) root.surfaceAdapter.draftHandoffAppId = "org.synapse.browser"
                                }

                                ContinuityButton {
                                    theme: root.pal
                                    selected: root.surfaceCompatible
                                        && root.surfaceAdapter.draftHandoffAppId === "org.synapse.files"
                                    text: qsTrId("continuity.handoff.kindFiles")
                                    Accessible.name: qsTrId("continuity.handoff.kindFiles")
                                    onClicked: if (root.surfaceCompatible) root.surfaceAdapter.draftHandoffAppId = "org.synapse.files"
                                }
                            }

                            ContinuityTextField {
                                id: handoffUriField
                                objectName: "continuityHandoffUriField"
                                Layout.fillWidth: true
                                theme: root.pal
                                placeholderText: qsTrId("continuity.handoff.uriPlaceholder")
                                Accessible.name: qsTrId("continuity.handoff.uriPlaceholder")
                                text: root.surfaceCompatible ? root.surfaceAdapter.draftHandoffUri : ""
                                onTextEdited: {
                                    if (root.surfaceCompatible) {
                                        root.surfaceAdapter.draftHandoffUri = handoffUriField.text;
                                    }
                                }
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                ContinuityTextField {
                                    id: handoffTitleField
                                    objectName: "continuityHandoffTitleField"
                                    Layout.fillWidth: true
                                    theme: root.pal
                                    placeholderText: qsTrId("continuity.handoff.titlePlaceholder")
                                    Accessible.name: qsTrId("continuity.handoff.titlePlaceholder")
                                    text: root.surfaceCompatible ? root.surfaceAdapter.draftHandoffTitle : ""
                                    onTextEdited: {
                                        if (root.surfaceCompatible) {
                                            root.surfaceAdapter.draftHandoffTitle = handoffTitleField.text;
                                        }
                                    }
                                }

                                ContinuityButton {
                                    objectName: "continuitySendHandoffButton"
                                    theme: root.pal
                                    emphasized: true
                                    enabled: root.hasTargetDevice
                                        && root.surfaceAdapter.draftHandoffUri.length > 0
                                    text: qsTrId("continuity.handoff.sendAction")
                                    Accessible.name: qsTrId("continuity.handoff.sendAction")
                                    onClicked: {
                                        if (root.surfaceCompatible) {
                                            root.surfaceAdapter.sendHandoffToPeer(
                                                root.surfaceAdapter.selectedPeerId,
                                                root.surfaceAdapter.draftHandoffAppId,
                                                root.surfaceAdapter.draftHandoffUri,
                                                root.surfaceAdapter.draftHandoffTitle,
                                                900,
                                                root.surfaceAdapter.cryptoRequired);
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // ============================================================
                // TAB 3: MULTIMEDIA (Local MPRIS2 + Remote Peer Playback)
                // ============================================================
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    visible: root.activeTab === "media"

                    // A. Local Session Players
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: localMediaCol.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.pal.border
                        border.width: 1

                        ColumnLayout {
                            id: localMediaCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 10

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 2

                                    Text {
                                        text: qsTrId("continuity.media.localHeading")
                                            .arg(root.surfaceCompatible ? root.surfaceAdapter.localMediaCount : 0)
                                        color: root.pal.text
                                        font.family: root.pal.fontFamily
                                        font.pixelSize: 14
                                        font.bold: true
                                    }

                                    Text {
                                        Layout.fillWidth: true
                                        wrapMode: Text.WordWrap
                                        text: qsTrId("continuity.media.localHint")
                                        color: root.pal.muted
                                        font.family: root.pal.fontFamily
                                        font.pixelSize: 11
                                    }
                                }

                                ContinuityButton {
                                    objectName: "continuityShareMediaButton"
                                    theme: root.pal
                                    enabled: root.hasTargetDevice
                                    text: qsTrId("continuity.media.shareSnapshot")
                                    Accessible.name: qsTrId("continuity.media.shareSnapshot")
                                    onClicked: {
                                        if (root.surfaceCompatible) {
                                            root.surfaceAdapter.sendMediaSnapshotToPeer(
                                                root.surfaceAdapter.selectedPeerId,
                                                root.surfaceAdapter.cryptoRequired);
                                        }
                                    }
                                }
                            }

                            Text {
                                Layout.fillWidth: true
                                visible: !root.surfaceCompatible || root.surfaceAdapter.localMediaCount === 0
                                wrapMode: Text.WordWrap
                                text: qsTrId("continuity.media.noLocalHint")
                                color: root.pal.muted
                                font.family: root.pal.fontFamily
                                font.pixelSize: 11
                            }

                            Repeater {
                                model: root.surfaceCompatible ? root.surfaceAdapter.localMediaPlayers : []

                                delegate: Rectangle {
                                    id: playerCard
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: playerRow.implicitHeight + 20
                                    radius: root.pal.radius
                                    color: root.pal.background
                                    border.color: root.pal.border
                                    border.width: 1

                                    RowLayout {
                                        id: playerRow
                                        anchors.fill: parent
                                        anchors.margins: 10
                                        spacing: 8

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 2

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: playerCard.modelData.title && playerCard.modelData.title.length > 0
                                                    ? playerCard.modelData.title
                                                    : playerCard.modelData.identity
                                                color: root.pal.text
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 13
                                                font.bold: true
                                            }

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: ((playerCard.modelData.artist && playerCard.modelData.artist.length > 0)
                                                       ? (playerCard.modelData.artist + "  •  ")
                                                       : "")
                                                      + (playerCard.modelData.identity || "")
                                                      + "  (" + (playerCard.modelData.playbackStatus || "") + ")"
                                                color: root.pal.muted
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 11
                                            }
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            text: qsTrId("continuity.media.prev")
                                            Accessible.name: qsTrId("continuity.media.prev")
                                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.mediaCommand(playerCard.modelData.id, "previous")
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            emphasized: true
                                            text: qsTrId("continuity.media.playPause")
                                            Accessible.name: qsTrId("continuity.media.playPause")
                                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.mediaCommand(playerCard.modelData.id, "play-pause")
                                        }

                                        ContinuityButton {
                                            theme: root.pal
                                            text: qsTrId("continuity.media.next")
                                            Accessible.name: qsTrId("continuity.media.next")
                                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.mediaCommand(playerCard.modelData.id, "next")
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // B. Remote Devices Playback Status
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: remoteMediaCol.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.pal.border
                        border.width: 1

                        ColumnLayout {
                            id: remoteMediaCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 10

                            Text {
                                text: qsTrId("continuity.media.remoteHeading")
                                    .arg(root.surfaceCompatible ? root.surfaceAdapter.peerMediaCount : 0)
                                color: root.pal.text
                                font.family: root.pal.fontFamily
                                font.pixelSize: 14
                                font.bold: true
                            }

                            Text {
                                Layout.fillWidth: true
                                visible: !root.surfaceCompatible || root.surfaceAdapter.peerMediaCount === 0
                                wrapMode: Text.WordWrap
                                text: qsTrId("continuity.media.noRemoteHint")
                                color: root.pal.muted
                                font.family: root.pal.fontFamily
                                font.pixelSize: 11
                            }

                            Repeater {
                                model: root.surfaceCompatible ? root.surfaceAdapter.peerMediaReports : []

                                delegate: Rectangle {
                                    id: remoteMediaCard
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: remoteMediaRow.implicitHeight + 18
                                    radius: root.pal.radius
                                    color: root.pal.background
                                    border.color: root.pal.border
                                    border.width: 1

                                    RowLayout {
                                        id: remoteMediaRow
                                        anchors.fill: parent
                                        anchors.margins: 10
                                        spacing: 10

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 2

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: remoteMediaCard.modelData.peerName || remoteMediaCard.modelData.peer
                                                color: root.pal.text
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 13
                                                font.bold: true
                                            }

                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: remoteMediaCard.modelData.primaryTitle && remoteMediaCard.modelData.primaryTitle.length > 0
                                                    ? (remoteMediaCard.modelData.primaryTitle
                                                       + (remoteMediaCard.modelData.primaryArtist
                                                          ? (" — " + remoteMediaCard.modelData.primaryArtist)
                                                          : ""))
                                                    : qsTrId("continuity.media.idleRemote")
                                                color: root.pal.muted
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 11
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // ============================================================
                // TAB 4: TROVA DISPOSITIVO (Device Locator Ring)
                // ============================================================
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    visible: root.activeTab === "ring"

                    // A. Ring Selected Device
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: ringSendCol.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.pal.border
                        border.width: 1

                        ColumnLayout {
                            id: ringSendCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 10

                            Text {
                                text: qsTrId("continuity.ring.sendTitle")
                                color: root.pal.text
                                font.family: root.pal.fontFamily
                                font.pixelSize: 14
                                font.bold: true
                            }

                            Text {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                text: qsTrId("continuity.ring.sendHint")
                                color: root.pal.muted
                                font.family: root.pal.fontFamily
                                font.pixelSize: 11
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                ContinuityTextField {
                                    id: ringNoteField
                                    objectName: "continuityRingNoteField"
                                    Layout.fillWidth: true
                                    theme: root.pal
                                    placeholderText: qsTrId("continuity.ring.notePlaceholder")
                                    Accessible.name: qsTrId("continuity.ring.notePlaceholder")
                                    text: root.surfaceCompatible ? root.surfaceAdapter.draftRingNote : ""
                                    onTextEdited: {
                                        if (root.surfaceCompatible) {
                                            root.surfaceAdapter.draftRingNote = ringNoteField.text;
                                        }
                                    }
                                }

                                ContinuityButton {
                                    objectName: "continuitySendRingButton"
                                    theme: root.pal
                                    emphasized: true
                                    enabled: root.hasTargetDevice
                                    text: qsTrId("continuity.ring.sendAction")
                                    Accessible.name: qsTrId("continuity.ring.sendAction")
                                    onClicked: {
                                        if (root.surfaceCompatible) {
                                            root.surfaceAdapter.sendRingToPeer(
                                                root.surfaceAdapter.selectedPeerId,
                                                root.surfaceAdapter.draftRingNote,
                                                root.surfaceAdapter.cryptoRequired);
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // B. Privacy-Safe Local Visibility Toggle (15 minutes)
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: ringArmRow.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.surfaceCompatible && root.surfaceAdapter.ringArmed
                            ? root.pal.accent
                            : root.pal.border
                        border.width: 1

                        RowLayout {
                            id: ringArmRow
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 12

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 3

                                Text {
                                    text: root.surfaceCompatible && root.surfaceAdapter.ringArmed
                                        ? qsTrId("continuity.ring.statusArmed")
                                        : qsTrId("continuity.ring.statusDisarmed")
                                    color: root.surfaceCompatible && root.surfaceAdapter.ringArmed
                                        ? root.pal.accent
                                        : root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 14
                                    font.bold: true
                                }

                                Text {
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    text: qsTrId("continuity.ring.privacyHint")
                                    color: root.pal.muted
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 11
                                }
                            }

                            ContinuityButton {
                                id: ringToggleBtn
                                objectName: "continuityRingToggleButton"
                                theme: root.pal
                                emphasized: !(root.surfaceCompatible && root.surfaceAdapter.ringArmed)
                                danger: root.surfaceCompatible && root.surfaceAdapter.ringArmed
                                text: root.surfaceCompatible && root.surfaceAdapter.ringArmed
                                    ? qsTrId("continuity.ring.disarmAction")
                                    : qsTrId("continuity.ring.armAction")
                                Accessible.name: ringToggleBtn.text
                                onClicked: {
                                    if (!root.surfaceCompatible) return;
                                    if (root.surfaceAdapter.ringArmed) {
                                        root.surfaceAdapter.disarmRing();
                                    } else {
                                        root.surfaceAdapter.armRing(900, true);
                                    }
                                }
                            }
                        }
                    }

                    // C. Recent Incoming Find Alerts
                    Rectangle {
                        Layout.fillWidth: true
                        visible: root.surfaceCompatible && root.surfaceAdapter.ringEventCount > 0
                        implicitHeight: ringEventsCol.implicitHeight + 24
                        radius: root.pal.radius
                        color: root.pal.surface
                        border.color: root.pal.border
                        border.width: 1

                        ColumnLayout {
                            id: ringEventsCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 8

                            Text {
                                text: qsTrId("continuity.ring.eventsHeading")
                                    .arg(root.surfaceCompatible ? root.surfaceAdapter.ringEventCount : 0)
                                color: root.pal.text
                                font.family: root.pal.fontFamily
                                font.pixelSize: 14
                                font.bold: true
                            }

                            Repeater {
                                model: root.surfaceCompatible ? root.surfaceAdapter.ringEvents : []

                                delegate: Rectangle {
                                    id: ringCard
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: 44
                                    radius: root.pal.radius
                                    color: root.pal.background
                                    border.color: root.pal.border
                                    border.width: 1

                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.margins: 10
                                        spacing: 8

                                        Text {
                                            Layout.fillWidth: true
                                            elide: Text.ElideRight
                                            text: (ringCard.modelData.peerName || ringCard.modelData.peer)
                                                  + (ringCard.modelData.note && ringCard.modelData.note.length > 0
                                                     ? ("  —  \"" + ringCard.modelData.note + "\"")
                                                     : "")
                                            color: root.pal.text
                                            font.family: root.pal.fontFamily
                                            font.pixelSize: 12
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
