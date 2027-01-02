// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
// Presentation-only QML surface for the Synapse Continuity first-party graphical plugin.
// Integrates live Synapse / Omarchy theme tokens (ContinuityTheme), owned themed controls,
// deterministic vector icons for connected PCs and file types, and all 6 desktop Continuity
// capability sections (Clipboard & Files, Keyboard & Mouse, Send Link/App, Media, Find Device,
// Devices & Battery/Security).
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

    implicitWidth: 940
    implicitHeight: 700
    enabled: root.active && root.surfaceCompatible

    LayoutMirroring.enabled: root.localization
        ? root.localization.rightToLeft
        : (Application.layoutDirection === Qt.RightToLeft)
    LayoutMirroring.childrenInherit: true

    // M04 pairing projections (tolerate hosts/mocks that predate the pairing API)
    readonly property string pairInviteUri: root.surfaceCompatible && root.surfaceAdapter.pairInviteUri
        ? root.surfaceAdapter.pairInviteUri : ""
    readonly property string pairInviteQr: root.surfaceCompatible && root.surfaceAdapter.pairInviteQrDataUri
        ? root.surfaceAdapter.pairInviteQrDataUri : ""
    readonly property string pairSas: root.surfaceCompatible && root.surfaceAdapter.lastPairSas
        ? root.surfaceAdapter.lastPairSas : ""
    readonly property string grantsPeerId: root.surfaceCompatible && root.surfaceAdapter.peerGrantsPeerId
        ? root.surfaceAdapter.peerGrantsPeerId : ""

    function grantScopeLabel(scope) {
        switch (scope) {
        case "files": return qsTrId("continuity.grants.files");
        case "clipboard": return qsTrId("continuity.grants.clipboard");
        case "clipboard-sync": return qsTrId("continuity.grants.clipboard-sync");
        case "handoff": return qsTrId("continuity.grants.handoff");
        case "input": return qsTrId("continuity.grants.input");
        case "media": return qsTrId("continuity.grants.media");
        case "ring": return qsTrId("continuity.grants.ring");
        case "ai-agent": return qsTrId("continuity.grants.ai-agent");
        default: return scope;
        }
    }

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
            if (err === "invalid-pair-request") return qsTrId("continuity.feedback.errPair");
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
        if (st === "input-share-started" || st === "input-receive-started") return qsTrId("continuity.feedback.inputStarted");
        if (st === "input-stopped") return qsTrId("continuity.feedback.inputStopped");
        if (st === "peer-paired") return qsTrId("continuity.feedback.peerPaired");
        if (st === "peer-revoked") return qsTrId("continuity.feedback.peerRevoked");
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

    function providerTitle(pid) {
        if (pid === "deskflow") return "Deskflow";
        if (pid === "clipboard-wayland") return qsTrId("continuity.input.providerWayland");
        if (pid === "kdeconnect") return "KDE Connect";
        return pid;
    }

    Rectangle {
        anchors.fill: parent
        color: root.pal.background
    }

    // Panel-wide fallback DropArea (behind child peer-chip & Share drop zones)
    DropArea {
        id: panelWideDropArea
        anchors.fill: parent
        z: 0
        keys: ["text/uri-list"]
        onDropped: function(drop) {
            if (!root.surfaceCompatible || !drop.hasUrls || drop.urls.length === 0) {
                return;
            }
            root.surfaceAdapter.sendDroppedUrlsToPeer(
                root.surfaceAdapter.selectedPeerId,
                drop.urls,
                root.surfaceAdapter.cryptoRequired);
            drop.acceptProposedAction();
        }
    }

    Rectangle {
        anchors.fill: parent
        visible: panelWideDropArea.containsDrag
        z: 99
        radius: root.pal.radius
        color: "transparent"
        border.width: 2
        border.color: root.pal.accent
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12
        visible: root.surfaceCompatible

        // 1. Synapse Header Bar
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: headerRow.implicitHeight + 22
            radius: root.pal.radius
            color: root.pal.surface
            border.color: root.pal.border
            border.width: 1

            RowLayout {
                id: headerRow
                anchors.fill: parent
                anchors.margins: 11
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

        // 2. Connected PCs Bar (with Laptop / Desktop vector icons & battery / OS metadata)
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

                    RowLayout {
                        visible: root.hasTargetDevice
                        spacing: 5

                        ContinuityIcon {
                            iconName: "shield-verified"
                            iconSize: 15
                            strokeColor: root.pal.accent
                        }

                        Text {
                            text: qsTrId("continuity.badge.encryptedChannel")
                            color: root.pal.accent
                            font.family: root.pal.fontFamily
                            font.pixelSize: 11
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
                            iconName: devChip.modelData.deviceIcon || "device-desktop"
                            selected: (root.surfaceCompatible
                                && root.surfaceAdapter.selectedPeerId === devChip.modelData.peerId)
                                || peerChipDropArea.containsDrag
                            text: {
                                let label = devChip.modelData.name;
                                if (devChip.modelData.batteryPercent !== undefined
                                    && devChip.modelData.batteryPercent >= 0) {
                                    label += "  •  " + devChip.modelData.batteryPercent + "%";
                                } else if (devChip.modelData.subtitle && devChip.modelData.subtitle.length > 0) {
                                    label += "  •  " + devChip.modelData.subtitle;
                                }
                                return label;
                            }
                            Accessible.name: devChip.modelData.name
                            onClicked: {
                                if (root.surfaceCompatible) {
                                    root.surfaceAdapter.selectedPeerId = devChip.modelData.peerId;
                                }
                            }

                            DropArea {
                                id: peerChipDropArea
                                anchors.fill: parent
                                keys: ["text/uri-list"]
                                onDropped: function(drop) {
                                    if (!root.surfaceCompatible || !drop.hasUrls || drop.urls.length === 0) {
                                        return;
                                    }
                                    root.surfaceAdapter.selectedPeerId = devChip.modelData.peerId;
                                    root.surfaceAdapter.sendDroppedUrlsToPeer(
                                        devChip.modelData.peerId,
                                        drop.urls,
                                        root.surfaceAdapter.cryptoRequired);
                                    drop.acceptProposedAction();
                                }
                            }
                        }
                    }
                }
            }
        }

        // 3. Feedback Banner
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

        // 4. Two-Step Operator Confirmation Card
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

        // 5. Split Workspace: Left Capability Sidebar (6 sections with icons) + Right Content Pane
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            // Left Capability Navigation Sidebar
            Rectangle {
                Layout.preferredWidth: 226
                Layout.fillHeight: true
                radius: root.pal.radius
                color: root.pal.surface
                border.color: root.pal.border
                border.width: 1

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 6

                    ContinuityButton {
                        objectName: "continuityTabQuickShare"
                        Layout.fillWidth: true
                        theme: root.pal
                        iconName: "nav-share"
                        alignLeft: true
                        selected: root.activeTab === "share"
                        badgeCount: root.surfaceCompatible
                            ? (root.surfaceAdapter.pendingTransferCount + root.surfaceAdapter.inboxMessageCount)
                            : 0
                        text: qsTrId("continuity.tab.quickShare")
                        Accessible.name: qsTrId("continuity.tab.quickShare")
                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "share"
                    }

                    ContinuityButton {
                        objectName: "continuityTabInput"
                        Layout.fillWidth: true
                        theme: root.pal
                        iconName: "nav-input"
                        alignLeft: true
                        selected: root.activeTab === "input"
                        badgeCount: root.surfaceCompatible && root.surfaceAdapter.inputSessionActive ? 1 : 0
                        text: qsTrId("continuity.tab.inputShare")
                        Accessible.name: qsTrId("continuity.tab.inputShare")
                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "input"
                    }

                    ContinuityButton {
                        objectName: "continuityTabHandoff"
                        Layout.fillWidth: true
                        theme: root.pal
                        iconName: "nav-handoff"
                        alignLeft: true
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
                        iconName: "nav-media"
                        alignLeft: true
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
                        iconName: "nav-ring"
                        alignLeft: true
                        selected: root.activeTab === "ring"
                        badgeCount: root.surfaceCompatible ? root.surfaceAdapter.ringEventCount : 0
                        text: qsTrId("continuity.tab.ring")
                        Accessible.name: qsTrId("continuity.tab.ring")
                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "ring"
                    }

                    ContinuityButton {
                        objectName: "continuityTabDevices"
                        Layout.fillWidth: true
                        theme: root.pal
                        iconName: "nav-devices"
                        alignLeft: true
                        selected: root.activeTab === "devices"
                        badgeCount: root.surfaceCompatible ? root.surfaceAdapter.peerDevices.length : 0
                        text: qsTrId("continuity.tab.devices")
                        Accessible.name: qsTrId("continuity.tab.devices")
                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "devices"
                    }

                    Item { Layout.fillHeight: true }
                }
            }

            // Right Scrollable Section Content
            ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: availableWidth
                clip: true

                ColumnLayout {
                    width: parent.width
                    spacing: 12

                    // ============================================================
                    // SECTION 1: APPUNTI E FILE (with File Type Icons)
                    // ============================================================
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        visible: root.activeTab === "share"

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
                                            spacing: 12

                                            // File-type icon badge
                                            Rectangle {
                                                Layout.preferredWidth: 38
                                                Layout.preferredHeight: 38
                                                radius: 8
                                                color: root.pal.accentSoft
                                                border.color: root.pal.border
                                                border.width: 1

                                                ContinuityIcon {
                                                    anchors.centerIn: parent
                                                    iconName: trxCard.modelData.iconKind || "file-generic"
                                                    iconSize: 22
                                                    strokeColor: root.pal.accent
                                                }
                                            }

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

                        // Send Current Clipboard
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

                                ContinuityIcon {
                                    iconName: "clipboard"
                                    iconSize: 24
                                    strokeColor: root.pal.accent
                                }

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

                        // Send Local File (with File-Type Icons inside Browse Sheet!)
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
                                        iconName: "folder"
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

                                // M05: Drag-and-drop multi-file & folder target
                                Rectangle {
                                    id: shareDropZone
                                    objectName: "continuityShareDropZone"
                                    Layout.fillWidth: true
                                    implicitHeight: 48
                                    radius: root.pal.radius
                                    color: shareDropArea.containsDrag ? root.pal.accentSoft : root.pal.background
                                    border.width: shareDropArea.containsDrag ? 2 : 1
                                    border.color: shareDropArea.containsDrag ? root.pal.accent : root.pal.border

                                    RowLayout {
                                        anchors.centerIn: parent
                                        spacing: 8

                                        ContinuityIcon {
                                            iconName: "folder"
                                            iconSize: 16
                                            strokeColor: shareDropArea.containsDrag ? root.pal.accent : root.pal.muted
                                        }

                                        Text {
                                            text: qsTrId("continuity.share.dropHint")
                                            color: shareDropArea.containsDrag ? root.pal.accent : root.pal.muted
                                            font.family: root.pal.fontFamily
                                            font.pixelSize: 11
                                        }
                                    }

                                    DropArea {
                                        id: shareDropArea
                                        anchors.fill: parent
                                        keys: ["text/uri-list"]
                                        onDropped: function(drop) {
                                            if (!root.surfaceCompatible || !drop.hasUrls || drop.urls.length === 0) {
                                                return;
                                            }
                                            root.surfaceAdapter.sendDroppedUrlsToPeer(
                                                root.surfaceAdapter.selectedPeerId,
                                                drop.urls,
                                                root.surfaceAdapter.cryptoRequired);
                                            drop.acceptProposedAction();
                                        }
                                    }
                                }

                                // Inline Themed File Browser with per-row Folder & File-Type Icons
                                Rectangle {
                                    Layout.fillWidth: true
                                    visible: root.fileBrowserOpen
                                    implicitHeight: 240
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
                                                iconName: "folder"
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
                                                implicitHeight: 32
                                                theme: root.pal
                                                alignLeft: true
                                                iconName: entryBtn.modelData.iconKind || "file-generic"
                                                text: entryBtn.modelData.isDir
                                                    ? entryBtn.modelData.name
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

                        // Received Notes & Links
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

                                            ContinuityIcon {
                                                iconName: "file-doc"
                                                iconSize: 20
                                                strokeColor: root.pal.accent
                                            }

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
                    // SECTION 2: TASTIERA E MOUSE (Native Input Sharing + Providers)
                    // ============================================================
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        visible: root.activeTab === "input"

                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: inputShareCol.implicitHeight + 24
                            radius: root.pal.radius
                            color: root.pal.surface
                            border.color: root.pal.border
                            border.width: 1

                            ColumnLayout {
                                id: inputShareCol
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 10

                                Text {
                                    text: qsTrId("continuity.input.heading")
                                    color: root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 14
                                    font.bold: true
                                }

                                Text {
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    text: qsTrId("continuity.input.hint")
                                    color: root.pal.muted
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 11
                                }

                                // Screen Edge Selector
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    Text {
                                        text: qsTrId("continuity.input.edgeLabel")
                                        color: root.pal.text
                                        font.family: root.pal.fontFamily
                                        font.pixelSize: 12
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        selected: root.surfaceCompatible && root.surfaceAdapter.selectedInputEdge === "left"
                                        text: qsTrId("continuity.input.edgeLeft")
                                        Accessible.name: qsTrId("continuity.input.edgeLeft")
                                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedInputEdge = "left"
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        selected: root.surfaceCompatible && root.surfaceAdapter.selectedInputEdge === "right"
                                        text: qsTrId("continuity.input.edgeRight")
                                        Accessible.name: qsTrId("continuity.input.edgeRight")
                                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedInputEdge = "right"
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        selected: root.surfaceCompatible && root.surfaceAdapter.selectedInputEdge === "top"
                                        text: qsTrId("continuity.input.edgeTop")
                                        Accessible.name: qsTrId("continuity.input.edgeTop")
                                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedInputEdge = "top"
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        selected: root.surfaceCompatible && root.surfaceAdapter.selectedInputEdge === "bottom"
                                        text: qsTrId("continuity.input.edgeBottom")
                                        Accessible.name: qsTrId("continuity.input.edgeBottom")
                                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedInputEdge = "bottom"
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    ContinuityButton {
                                        theme: root.pal
                                        emphasized: true
                                        enabled: root.hasTargetDevice
                                            && !(root.surfaceCompatible && root.surfaceAdapter.inputSessionActive)
                                        text: qsTrId("continuity.input.shareAction")
                                        Accessible.name: qsTrId("continuity.input.shareAction")
                                        onClicked: {
                                            if (root.surfaceCompatible) {
                                                root.surfaceAdapter.startInputShare(
                                                    root.surfaceAdapter.selectedPeerId,
                                                    root.surfaceAdapter.selectedInputEdge);
                                            }
                                        }
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        enabled: root.hasTargetDevice
                                            && !(root.surfaceCompatible && root.surfaceAdapter.inputSessionActive)
                                        text: qsTrId("continuity.input.receiveAction")
                                        Accessible.name: qsTrId("continuity.input.receiveAction")
                                        onClicked: {
                                            if (root.surfaceCompatible) {
                                                root.surfaceAdapter.startInputReceive(root.surfaceAdapter.selectedPeerId);
                                            }
                                        }
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        danger: true
                                        visible: root.surfaceCompatible && root.surfaceAdapter.inputSessionActive
                                        text: qsTrId("continuity.input.stopAction")
                                        Accessible.name: qsTrId("continuity.input.stopAction")
                                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.stopInputSession()
                                    }
                                }
                            }
                        }

                        // M08: 2D Screen Arrangement & Emergency Return
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: topoCol.implicitHeight + 28
                            radius: root.pal.radius
                            color: root.pal.surface
                            border.width: 1
                            border.color: root.pal.border

                            ColumnLayout {
                                id: topoCol
                                anchors.fill: parent
                                anchors.margins: 14
                                spacing: 8

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    Text {
                                        text: qsTrId("continuity.input.topologyHeading")
                                        color: root.pal.text
                                        font.family: root.pal.fontFamily
                                        font.pixelSize: 13
                                        font.bold: true
                                    }

                                    Item { Layout.fillWidth: true }

                                    Text {
                                        text: qsTrId("continuity.input.emergencyHotkeyLabel")
                                        color: root.pal.muted
                                        font.family: root.pal.fontFamily
                                        font.pixelSize: 11
                                    }

                                    Rectangle {
                                        implicitWidth: hkText.implicitWidth + 12
                                        implicitHeight: 22
                                        radius: 4
                                        color: root.pal.accentSoft
                                        border.width: 1
                                        border.color: root.pal.accent

                                        Text {
                                            id: hkText
                                            anchors.centerIn: parent
                                            text: root.surfaceCompatible ? root.surfaceAdapter.inputEmergencyHotkey : "Ctrl+Alt+Shift+Escape"
                                            color: root.pal.accent
                                            font.family: root.pal.fontFamily
                                            font.pixelSize: 10
                                            font.bold: true
                                        }
                                    }
                                }

                                Text {
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    text: qsTrId("continuity.input.topologyHint")
                                    color: root.pal.muted
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 11
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 110
                                    radius: Math.max(4, root.pal.radius - 2)
                                    color: root.pal.background
                                    border.width: 1
                                    border.color: root.pal.border
                                    clip: true

                                    RowLayout {
                                        anchors.centerIn: parent
                                        spacing: 8

                                        Repeater {
                                            model: root.surfaceCompatible ? root.surfaceAdapter.inputTopologyDevices : []
                                            delegate: Rectangle {
                                                id: topoCard
                                                required property var modelData
                                                Layout.preferredWidth: 140
                                                Layout.preferredHeight: 68
                                                radius: Math.max(4, root.pal.radius - 2)
                                                color: topoCard.modelData.isLocal ? root.pal.accentSoft : root.pal.surface
                                                border.width: topoCard.modelData.isLocal ? 2 : 1
                                                border.color: topoCard.modelData.isLocal ? root.pal.accent : root.pal.border

                                                ColumnLayout {
                                                    anchors.fill: parent
                                                    anchors.margins: 8
                                                    spacing: 2

                                                    Text {
                                                        visible: Boolean(topoCard.modelData.isLocal)
                                                        text: qsTrId("continuity.input.localHostBadge")
                                                        color: root.pal.accent
                                                        font.family: root.pal.fontFamily
                                                        font.pixelSize: 9
                                                        font.bold: true
                                                    }

                                                    Text {
                                                        Layout.fillWidth: true
                                                        elide: Text.ElideRight
                                                        text: topoCard.modelData.label || topoCard.modelData.peerId || ""
                                                        color: root.pal.text
                                                        font.family: root.pal.fontFamily
                                                        font.pixelSize: 11
                                                        font.bold: true
                                                    }

                                                    Text {
                                                        text: topoCard.modelData.width + "×" + topoCard.modelData.height + " · " + topoCard.modelData.dpiScale + "x"
                                                        color: root.pal.muted
                                                        font.family: root.pal.fontFamily
                                                        font.pixelSize: 9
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
                                        theme: root.pal
                                        enabled: root.hasTargetDevice
                                        text: qsTrId("continuity.input.placeAction")
                                        Accessible.name: qsTrId("continuity.input.placeAction")
                                        onClicked: {
                                            if (root.surfaceCompatible) {
                                                root.surfaceAdapter.placeInputPeer(
                                                    root.surfaceAdapter.selectedPeerId,
                                                    root.surfaceAdapter.selectedInputEdge,
                                                    root.surfaceAdapter.selectedPeerName);
                                            }
                                        }
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        danger: true
                                        visible: root.surfaceCompatible && root.surfaceAdapter.inputSessionActive
                                        text: qsTrId("continuity.input.emergencyReturnAction")
                                        Accessible.name: qsTrId("continuity.input.emergencyReturnAction")
                                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.triggerEmergencyInputReturn()
                                    }

                                    Item { Layout.fillWidth: true }
                                }
                            }
                        }

                        // Interoperable Input & Session Providers Status (Wayland / Deskflow / KDE Connect)
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: provCol.implicitHeight + 24
                            radius: root.pal.radius
                            color: root.pal.surface
                            border.color: root.pal.border
                            border.width: 1

                            ColumnLayout {
                                id: provCol
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 8

                                Text {
                                    text: qsTrId("continuity.input.providersHeading")
                                    color: root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 14
                                    font.bold: true
                                }

                                Repeater {
                                    model: root.surfaceCompatible ? root.surfaceAdapter.providers : []

                                    delegate: Rectangle {
                                        id: provCard
                                        required property var modelData
                                        visible: provCard.modelData.id !== "macos-builtins"
                                            || Boolean(provCard.modelData.installed)
                                            || Boolean(provCard.modelData.ready)
                                        Layout.fillWidth: true
                                        implicitHeight: visible ? 44 : 0
                                        radius: root.pal.radius
                                        color: root.pal.background
                                        border.color: root.pal.border
                                        border.width: 1

                                        RowLayout {
                                            anchors.fill: parent
                                            anchors.margins: 10
                                            spacing: 10

                                            ContinuityIcon {
                                                iconName: provCard.modelData.id === "clipboard-wayland"
                                                    ? "clipboard"
                                                    : "nav-input"
                                                iconSize: 18
                                                strokeColor: provCard.modelData.ready || provCard.modelData.installed
                                                    ? root.pal.accent
                                                    : root.pal.muted
                                            }

                                            Text {
                                                Layout.fillWidth: true
                                                text: root.providerTitle(provCard.modelData.id)
                                                color: root.pal.text
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 12
                                                font.bold: true
                                            }

                                            Text {
                                                text: provCard.modelData.ready
                                                    ? qsTrId("continuity.input.providerReady")
                                                    : (provCard.modelData.installed
                                                       ? qsTrId("continuity.input.providerInstalled")
                                                       : qsTrId("continuity.input.providerAbsent"))
                                                color: provCard.modelData.ready
                                                    ? root.pal.accent
                                                    : root.pal.muted
                                                font.family: root.pal.fontFamily
                                                font.pixelSize: 11
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // ============================================================
                    // SECTION 3: PASSA LINK / APP (Activity Handoff)
                    // ============================================================
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        visible: root.activeTab === "handoff"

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

                                            ContinuityIcon {
                                                iconName: "nav-handoff"
                                                iconSize: 22
                                                strokeColor: root.pal.accent
                                            }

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
                                        iconName: "folder"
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
                    // SECTION 4: MULTIMEDIA
                    // ============================================================
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        visible: root.activeTab === "media"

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
                                            spacing: 10

                                            ContinuityIcon {
                                                iconName: "file-media"
                                                iconSize: 22
                                                strokeColor: root.pal.accent
                                            }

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

                                            ContinuityIcon {
                                                iconName: "device-desktop"
                                                iconSize: 20
                                                strokeColor: root.pal.accent
                                            }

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
                    // SECTION 5: TROVA DISPOSITIVO
                    // ============================================================
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        visible: root.activeTab === "ring"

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

                                            ContinuityIcon {
                                                iconName: "nav-ring"
                                                iconSize: 18
                                                strokeColor: root.pal.accent
                                            }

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

                    // ============================================================
                    // SECTION 6: DISPOSITIVI, BATTERIA E SICUREZZA (Telemetry + Pairing)
                    // ============================================================
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        visible: root.activeTab === "devices"

                        // A. This Computer Card (Battery, OS, Kernel, RAM, Ed25519 Identity)
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: thisPcCol.implicitHeight + 24
                            radius: root.pal.radius
                            color: root.pal.surface
                            border.color: root.pal.border
                            border.width: 1

                            ColumnLayout {
                                id: thisPcCol
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 8

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 12

                                    Rectangle {
                                        Layout.preferredWidth: 40
                                        Layout.preferredHeight: 40
                                        radius: 8
                                        color: root.pal.accentSoft
                                        border.color: root.pal.accent
                                        border.width: 1

                                        ContinuityIcon {
                                            anchors.centerIn: parent
                                            iconName: root.surfaceCompatible && root.surfaceAdapter.localDevice.deviceIcon
                                                ? root.surfaceAdapter.localDevice.deviceIcon
                                                : "device-laptop"
                                            iconSize: 22
                                            strokeColor: root.pal.accent
                                        }
                                    }

                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 2

                                        Text {
                                            text: qsTrId("continuity.devices.thisPcHeading")
                                            color: root.pal.text
                                            font.family: root.pal.fontFamily
                                            font.pixelSize: 14
                                            font.bold: true
                                        }

                                        Text {
                                            Layout.fillWidth: true
                                            wrapMode: Text.WordWrap
                                            text: {
                                                if (!root.surfaceCompatible || !root.surfaceAdapter.localDevice.os) return "";
                                                const d = root.surfaceAdapter.localDevice;
                                                let meta = d.os + " (" + d.kernel + ")";
                                                if (d.ramGb) meta += "  •  " + d.ramGb + " GB RAM";
                                                if (d.batteryPercent !== undefined && d.batteryPercent !== null) {
                                                    meta += "  •  " + qsTrId("continuity.devices.batteryInfo").arg(d.batteryPercent);
                                                }
                                                return meta;
                                            }
                                            color: root.pal.muted
                                            font.family: root.pal.fontFamily
                                            font.pixelSize: 11
                                        }

                                        Text {
                                            Layout.fillWidth: true
                                            elide: Text.ElideMiddle
                                            text: root.surfaceCompatible
                                                ? ("ID: " + root.surfaceAdapter.localPeerId
                                                   + (root.surfaceAdapter.localFingerprint
                                                      ? ("  •  SHA-256: " + root.surfaceAdapter.localFingerprint)
                                                      : ""))
                                                : ""
                                            color: root.pal.muted
                                            font.family: root.pal.fontFamily
                                            font.pixelSize: 10
                                        }
                                    }
                                }
                            }
                        }

                        // B. Paired & Connected Computers List (with Laptop/Desktop icon, Battery, & Revoke)
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: pairedCol.implicitHeight + 24
                            radius: root.pal.radius
                            color: root.pal.surface
                            border.color: root.pal.border
                            border.width: 1

                            ColumnLayout {
                                id: pairedCol
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 10

                                Text {
                                    text: qsTrId("continuity.fleet.heading")
                                    color: root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 14
                                    font.bold: true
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

                                Repeater {
                                    model: root.surfaceCompatible ? root.surfaceAdapter.peerDevices : []

                                    delegate: Rectangle {
                                        id: peerRowCard
                                        required property var modelData
                                        Layout.fillWidth: true
                                        implicitHeight: peerRowLayout.implicitHeight + 20
                                        radius: root.pal.radius
                                        color: root.pal.background
                                        border.color: peerRowCard.modelData.verified ? root.pal.accent : root.pal.border
                                        border.width: 1

                                        RowLayout {
                                            id: peerRowLayout
                                            anchors.fill: parent
                                            anchors.margins: 10
                                            spacing: 12

                                            Rectangle {
                                                Layout.preferredWidth: 38
                                                Layout.preferredHeight: 38
                                                radius: 8
                                                color: root.pal.accentSoft
                                                border.color: root.pal.border
                                                border.width: 1

                                                ContinuityIcon {
                                                    anchors.centerIn: parent
                                                    iconName: peerRowCard.modelData.deviceIcon || "device-desktop"
                                                    iconSize: 22
                                                    strokeColor: root.pal.accent
                                                }
                                            }

                                            ContinuityIcon {
                                                iconName: peerRowCard.modelData.osIcon || "os-linux"
                                                iconSize: 18
                                                strokeColor: root.pal.muted
                                            }

                                            ColumnLayout {
                                                Layout.fillWidth: true
                                                spacing: 3

                                                Text {
                                                    Layout.fillWidth: true
                                                    elide: Text.ElideRight
                                                    text: peerRowCard.modelData.name
                                                    color: root.pal.text
                                                    font.family: root.pal.fontFamily
                                                    font.pixelSize: 13
                                                    font.bold: true
                                                }

                                                Text {
                                                    Layout.fillWidth: true
                                                    elide: Text.ElideRight
                                                    text: {
                                                        let s = peerRowCard.modelData.verified
                                                            ? qsTrId("continuity.badge.verified")
                                                            : qsTrId("continuity.badge.unverified");
                                                        if (peerRowCard.modelData.subtitle) {
                                                            s += "  •  " + peerRowCard.modelData.subtitle;
                                                        }
                                                        if (peerRowCard.modelData.ramGb > 0) {
                                                            s += "  •  " + peerRowCard.modelData.ramGb + " GB RAM";
                                                        }
                                                        if (peerRowCard.modelData.batteryPercent >= 0) {
                                                            s += "  •  " + qsTrId("continuity.devices.batteryInfo")
                                                                             .arg(peerRowCard.modelData.batteryPercent);
                                                        }
                                                        return s;
                                                    }
                                                    color: root.pal.muted
                                                    font.family: root.pal.fontFamily
                                                    font.pixelSize: 11
                                                }
                                            }

                                            ContinuityButton {
                                                theme: root.pal
                                                visible: Boolean(peerRowCard.modelData.verified)
                                                text: qsTrId("continuity.grants.manage")
                                                Accessible.name: qsTrId("continuity.grants.manage")
                                                onClicked: {
                                                    if (root.surfaceCompatible) {
                                                        root.surfaceAdapter.refreshPeerGrants(peerRowCard.modelData.peerId);
                                                    }
                                                }
                                            }

                                            ContinuityButton {
                                                theme: root.pal
                                                danger: true
                                                visible: Boolean(peerRowCard.modelData.verified)
                                                text: qsTrId("continuity.devices.revokeAction")
                                                Accessible.name: qsTrId("continuity.devices.revokeAction")
                                                onClicked: {
                                                    if (root.surfaceCompatible) {
                                                        root.surfaceAdapter.revokeTrustedPeer(peerRowCard.modelData.peerId);
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // C. Pair a New Trusted Synapse Computer (Ed25519)
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: pairNewCol.implicitHeight + 24
                            radius: root.pal.radius
                            color: root.pal.surface
                            border.color: root.pal.border
                            border.width: 1

                            ColumnLayout {
                                id: pairNewCol
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 8

                                Text {
                                    text: qsTrId("continuity.devices.pairHeading")
                                    color: root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 14
                                    font.bold: true
                                }

                                Text {
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    text: qsTrId("continuity.devices.pairHint")
                                    color: root.pal.muted
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 11
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    ContinuityTextField {
                                        id: pairLabelField
                                        Layout.fillWidth: true
                                        theme: root.pal
                                        placeholderText: qsTrId("continuity.devices.pairNamePlaceholder")
                                        Accessible.name: qsTrId("continuity.devices.pairNamePlaceholder")
                                        text: root.surfaceCompatible ? root.surfaceAdapter.draftPairLabel : ""
                                        onTextEdited: if (root.surfaceCompatible) root.surfaceAdapter.draftPairLabel = pairLabelField.text
                                    }

                                    ContinuityTextField {
                                        id: pairIdField
                                        Layout.fillWidth: true
                                        theme: root.pal
                                        placeholderText: qsTrId("continuity.devices.pairIdPlaceholder")
                                        Accessible.name: qsTrId("continuity.devices.pairIdPlaceholder")
                                        text: root.surfaceCompatible ? root.surfaceAdapter.draftPairPeerId : ""
                                        onTextEdited: if (root.surfaceCompatible) root.surfaceAdapter.draftPairPeerId = pairIdField.text
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    ContinuityTextField {
                                        id: pairKeyField
                                        Layout.fillWidth: true
                                        theme: root.pal
                                        placeholderText: qsTrId("continuity.devices.pairKeyPlaceholder")
                                        Accessible.name: qsTrId("continuity.devices.pairKeyPlaceholder")
                                        text: root.surfaceCompatible ? root.surfaceAdapter.draftPairPubkey : ""
                                        onTextEdited: if (root.surfaceCompatible) root.surfaceAdapter.draftPairPubkey = pairKeyField.text
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        emphasized: true
                                        enabled: root.surfaceCompatible
                                            && root.surfaceAdapter.draftPairPeerId.length > 0
                                            && root.surfaceAdapter.draftPairPubkey.length > 0
                                        text: qsTrId("continuity.devices.pairAction")
                                        Accessible.name: qsTrId("continuity.devices.pairAction")
                                        onClicked: {
                                            if (root.surfaceCompatible) {
                                                root.surfaceAdapter.pairTrustedPeer(
                                                    root.surfaceAdapter.draftPairPeerId,
                                                    root.surfaceAdapter.draftPairPubkey,
                                                    root.surfaceAdapter.draftPairLabel);
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // D. M04: Pair with a QR code / link, SAS confirmation and per-peer permissions
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: qrPairCol.implicitHeight + 24
                            radius: root.pal.radius
                            color: root.pal.surface
                            border.color: root.pal.border
                            border.width: 1

                            ColumnLayout {
                                id: qrPairCol
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 8

                                Text {
                                    text: qsTrId("continuity.pairing.qrHeading")
                                    color: root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 14
                                    font.bold: true
                                }

                                Text {
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    text: qsTrId("continuity.pairing.qrHint")
                                    color: root.pal.muted
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 11
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    ContinuityButton {
                                        theme: root.pal
                                        emphasized: true
                                        enabled: root.surfaceCompatible
                                        text: qsTrId("continuity.pairing.showInvite")
                                        Accessible.name: qsTrId("continuity.pairing.showInvite")
                                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.createPairInvite("", 0, "")
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        visible: root.pairInviteUri.length > 0
                                        text: qsTrId("continuity.pairing.copyInvite")
                                        Accessible.name: qsTrId("continuity.pairing.copyInvite")
                                        onClicked: {
                                            inviteUriField.selectAll();
                                            inviteUriField.copy();
                                            inviteUriField.deselect();
                                        }
                                    }
                                }

                                Image {
                                    id: inviteQr
                                    Layout.alignment: Qt.AlignHCenter
                                    Layout.preferredWidth: 196
                                    Layout.preferredHeight: 196
                                    visible: root.pairInviteQr.length > 0
                                    source: root.pairInviteQr
                                    sourceSize.width: 392
                                    sourceSize.height: 392
                                    smooth: false
                                    fillMode: Image.PreserveAspectFit
                                    Accessible.role: Accessible.Graphic
                                    Accessible.name: qsTrId("continuity.pairing.qrHeading")
                                }

                                ContinuityTextField {
                                    id: inviteUriField
                                    Layout.fillWidth: true
                                    theme: root.pal
                                    visible: root.pairInviteUri.length > 0
                                    readOnly: true
                                    text: root.pairInviteUri
                                    Accessible.name: qsTrId("continuity.pairing.copyInvite")
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    ContinuityTextField {
                                        id: acceptUriField
                                        Layout.fillWidth: true
                                        theme: root.pal
                                        placeholderText: qsTrId("continuity.pairing.uriPlaceholder")
                                        Accessible.name: qsTrId("continuity.pairing.uriPlaceholder")
                                    }

                                    ContinuityButton {
                                        theme: root.pal
                                        emphasized: true
                                        enabled: root.surfaceCompatible && acceptUriField.text.length > 0
                                        text: qsTrId("continuity.pairing.acceptAction")
                                        Accessible.name: qsTrId("continuity.pairing.acceptAction")
                                        onClicked: {
                                            if (root.surfaceCompatible
                                                    && root.surfaceAdapter.acceptPairUri(acceptUriField.text, "")) {
                                                acceptUriField.text = "";
                                            }
                                        }
                                    }
                                }

                                Text {
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    visible: root.pairSas.length > 0
                                    text: qsTrId("continuity.pairing.sasLabel").arg(root.pairSas)
                                    color: root.pal.accent
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                }

                                Text {
                                    visible: root.grantsPeerId.length > 0
                                    text: qsTrId("continuity.grants.heading").arg(root.grantsPeerId)
                                    color: root.pal.text
                                    font.family: root.pal.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                }

                                Repeater {
                                    model: root.grantsPeerId.length > 0
                                        ? ["files", "clipboard", "handoff", "media", "ring", "clipboard-sync", "input", "ai-agent"]
                                        : []

                                    delegate: RowLayout {
                                        id: grantRow
                                        required property string modelData
                                        Layout.fillWidth: true
                                        spacing: 8

                                        Text {
                                            Layout.fillWidth: true
                                            elide: Text.ElideRight
                                            text: root.grantScopeLabel(grantRow.modelData)
                                            color: root.pal.text
                                            font.family: root.pal.fontFamily
                                            font.pixelSize: 12
                                        }

                                        ContinuityButton {
                                            readonly property var grantEntry: root.surfaceAdapter.peerGrants ? root.surfaceAdapter.peerGrants[grantRow.modelData] : undefined
                                            readonly property bool grantOn: Boolean(grantEntry && grantEntry.effective)
                                            theme: root.pal
                                            emphasized: grantOn
                                            text: grantOn ? qsTrId("continuity.grants.on") : qsTrId("continuity.grants.off")
                                            Accessible.name: root.grantScopeLabel(grantRow.modelData)
                                            onClicked: root.surfaceAdapter.setPeerGrant(
                                                root.grantsPeerId, grantRow.modelData, !grantOn, 0)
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
