// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
// Presentation-only QML surface for the Synapse Continuity first-party graphical plugin
// (Quick Share, Clipboard, Media Control, Activity Handoff, and Peer Attention Ring).
// Follows synapse.graphical-plugin-manifest/v1: consumes typed projections from
// SynapseTouchSurfaceAdapter, preserves drafts/selection/confirmations across hide and
// template changes, and never parses transport or constructs argv.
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
    property bool active: true
    property var gestureOwners: []

    // Swappable template/theme tokens (Synapse / Omarchy compatible)
    property var themeTokens: ({
        "background": "#0b0e13",
        "surface": "#151a23",
        "card": "#161b22",
        "border": "#2b3445",
        "accent": "#7aa2f7",
        "positive": "#2ea043",
        "warning": "#d29922",
        "urgent": "#f7768e",
        "text": "#e6edf3",
        "muted": "#8b949e"
    })

    readonly property bool surfaceCompatible: root.surfaceAdapter !== null
        && root.surfaceAdapter !== undefined
        && root.surfaceAdapter.surfaceApi === "synapse.continuity.panel/v1"
        && typeof root.surfaceAdapter.requestHide === "function"
        && typeof root.surfaceAdapter.requestUnload === "function"
    readonly property bool functionalReady: root.surfaceCompatible && root.surfaceAdapter.loaded === true
    readonly property bool interactionAllowed: root.active && root.surfaceCompatible
        && root.surfaceAdapter.canInteract === true

    implicitWidth: 520
    implicitHeight: 620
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

    readonly property string activeTab: root.surfaceCompatible
        ? root.surfaceAdapter.selectedSuiteTab
        : "share"

    Rectangle {
        anchors.fill: parent
        color: root.themeTokens.background
        radius: 10
        border.color: root.themeTokens.border
        border.width: 1
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 14
        spacing: 10
        visible: root.surfaceCompatible

        // Header + target peer selector + verified encryption toggle
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: headerCol.implicitHeight + 18
            radius: 8
            color: root.themeTokens.surface
            border.color: root.themeTokens.border
            border.width: 1

            ColumnLayout {
                id: headerCol
                anchors.fill: parent
                anchors.margins: 9
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        text: qsTrId("continuity.panel.title")
                        color: root.themeTokens.text
                        font.pixelSize: 16
                        font.bold: true
                    }

                    Item { Layout.fillWidth: true }

                    CheckBox {
                        id: cryptoToggle
                        objectName: "continuityCryptoCheckBox"
                        activeFocusOnTab: true
                        text: qsTrId("continuity.panel.cryptoRequired")
                        checked: root.surfaceCompatible ? root.surfaceAdapter.cryptoRequired : true
                        Accessible.name: qsTrId("continuity.panel.cryptoRequired")
                        palette.windowText: root.themeTokens.text
                        onToggled: {
                            if (root.surfaceCompatible) {
                                root.surfaceAdapter.cryptoRequired = cryptoToggle.checked;
                            }
                        }
                    }

                    Button {
                        objectName: "continuityRefreshButton"
                        activeFocusOnTab: true
                        text: qsTrId("continuity.action.refresh")
                        Accessible.name: qsTrId("continuity.action.refresh")
                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.refresh()
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        text: qsTrId("continuity.panel.peerTarget")
                        color: root.themeTokens.muted
                        font.pixelSize: 12
                    }

                    ComboBox {
                        id: peerSelector
                        objectName: "continuityPeerSelector"
                        Layout.fillWidth: true
                        activeFocusOnTab: true
                        Accessible.name: qsTrId("continuity.panel.peerTarget")
                        model: {
                            if (!root.surfaceCompatible) return [];
                            const out = [];
                            const trusted = root.surfaceAdapter.trustedPeers;
                            for (let i = 0; i < trusted.length; ++i) {
                                if (trusted[i].status === "trusted" && out.indexOf(trusted[i].peerId) < 0) {
                                    out.push(trusted[i].peerId);
                                }
                            }
                            const remote = root.surfaceAdapter.remotePeers;
                            for (let j = 0; j < remote.length; ++j) {
                                if (remote[j].peer && out.indexOf(remote[j].peer) < 0) {
                                    out.push(remote[j].peer);
                                }
                            }
                            return out;
                        }
                        displayText: count > 0
                            ? (root.surfaceCompatible && root.surfaceAdapter.selectedPeerId.length > 0
                               ? root.surfaceAdapter.selectedPeerId
                               : currentText)
                            : qsTrId("continuity.panel.noPeers")
                        onActivated: function(idx) {
                            if (root.surfaceCompatible && idx >= 0 && idx < peerSelector.model.length) {
                                root.surfaceAdapter.selectedPeerId = peerSelector.model[idx];
                            }
                        }
                    }
                }
            }
        }

        // Inline Two-Step Operator Consent Banner (blocks hide/unload until resolved)
        Rectangle {
            objectName: "continuityConsentBanner"
            Layout.fillWidth: true
            visible: root.surfaceCompatible && root.surfaceAdapter.confirmationPending
            implicitHeight: confirmCol.implicitHeight + 18
            radius: 8
            color: "#2b2011"
            border.color: root.themeTokens.warning
            border.width: 1

            ColumnLayout {
                id: confirmCol
                anchors.fill: parent
                anchors.margins: 9
                spacing: 6

                Label {
                    text: qsTrId("continuity.confirm.heading")
                    color: root.themeTokens.text
                    font.pixelSize: 13
                    font.bold: true
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: root.surfaceCompatible
                        ? qsTrId("continuity.confirm.summary")
                              .arg(root.surfaceAdapter.confirmationAction)
                              .arg(root.surfaceAdapter.confirmationPeer)
                              .arg(root.surfaceAdapter.confirmationTrust)
                        : ""
                    color: root.themeTokens.muted
                    font.pixelSize: 12
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Item { Layout.fillWidth: true }

                    Button {
                        objectName: "continuityConsentCancelButton"
                        activeFocusOnTab: true
                        text: qsTrId("continuity.confirm.cancel")
                        Accessible.name: qsTrId("continuity.confirm.cancel")
                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.cancelStagedAction()
                    }

                    Button {
                        objectName: "continuityConsentConfirmButton"
                        activeFocusOnTab: true
                        highlighted: true
                        text: qsTrId("continuity.confirm.approve")
                        Accessible.name: qsTrId("continuity.confirm.approve")
                        onClicked: if (root.surfaceCompatible) root.surfaceAdapter.confirmStagedAction()
                    }
                }
            }
        }

        // Navigation bar across Quick Share / Media / Handoff / Ring
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Button {
                objectName: "continuityTabQuickShare"
                Layout.fillWidth: true
                activeFocusOnTab: true
                highlighted: root.activeTab === "share"
                text: qsTrId("continuity.tab.quickShare")
                Accessible.name: qsTrId("continuity.tab.quickShare")
                onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "share"
            }

            Button {
                objectName: "continuityTabMedia"
                Layout.fillWidth: true
                activeFocusOnTab: true
                highlighted: root.activeTab === "media"
                text: qsTrId("continuity.tab.media")
                Accessible.name: qsTrId("continuity.tab.media")
                onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "media"
            }

            Button {
                objectName: "continuityTabHandoff"
                Layout.fillWidth: true
                activeFocusOnTab: true
                highlighted: root.activeTab === "handoff"
                text: qsTrId("continuity.tab.handoff")
                Accessible.name: qsTrId("continuity.tab.handoff")
                onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "handoff"
            }

            Button {
                objectName: "continuityTabRing"
                Layout.fillWidth: true
                activeFocusOnTab: true
                highlighted: root.activeTab === "ring"
                text: qsTrId("continuity.tab.ring")
                Accessible.name: qsTrId("continuity.tab.ring")
                onClicked: if (root.surfaceCompatible) root.surfaceAdapter.selectedSuiteTab = "ring"
            }
        }

        // 1. QUICK SHARE TAB (Clipboard + File + Pending Transfers + Messages)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            visible: root.activeTab === "share"

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Button {
                    objectName: "continuitySendClipboardButton"
                    activeFocusOnTab: true
                    enabled: root.surfaceCompatible && root.surfaceAdapter.selectedPeerId.length > 0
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

                TextField {
                    id: shareFileField
                    objectName: "continuityShareFileField"
                    Layout.fillWidth: true
                    activeFocusOnTab: true
                    placeholderText: qsTrId("continuity.share.filePlaceholder")
                    Accessible.name: qsTrId("continuity.share.filePlaceholder")
                    text: root.surfaceCompatible ? root.surfaceAdapter.draftFilePath : ""
                    onTextEdited: {
                        if (root.surfaceCompatible) {
                            root.surfaceAdapter.draftFilePath = shareFileField.text;
                        }
                    }
                }

                Button {
                    objectName: "continuitySendFileButton"
                    activeFocusOnTab: true
                    enabled: root.surfaceCompatible
                        && root.surfaceAdapter.selectedPeerId.length > 0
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

            Label {
                text: qsTrId("continuity.share.pendingHeading")
                    .arg(root.surfaceCompatible ? root.surfaceAdapter.pendingTransferCount : 0)
                color: root.themeTokens.text
                font.pixelSize: 13
                font.bold: true
            }

            TextField {
                id: saveDestField
                objectName: "continuitySaveDestField"
                Layout.fillWidth: true
                activeFocusOnTab: true
                placeholderText: qsTrId("continuity.share.savePlaceholder")
                Accessible.name: qsTrId("continuity.share.savePlaceholder")
                text: root.surfaceCompatible ? root.surfaceAdapter.draftSavePath : ""
                onTextEdited: {
                    if (root.surfaceCompatible) {
                        root.surfaceAdapter.draftSavePath = saveDestField.text;
                    }
                }
            }

            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: root.surfaceCompatible ? root.surfaceAdapter.pendingTransfers : []

                delegate: Rectangle {
                    id: trxDelegate
                    required property var modelData
                    width: ListView.view ? ListView.view.width : 420
                    height: 62
                    radius: 8
                    color: root.themeTokens.card
                    border.color: trxDelegate.modelData.originProven
                        ? root.themeTokens.positive
                        : root.themeTokens.border
                    border.width: 1

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 8

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: trxDelegate.modelData.fileName
                                    ? (trxDelegate.modelData.fileName + " (" + trxDelegate.modelData.peer + ")")
                                    : (trxDelegate.modelData.id + " (" + trxDelegate.modelData.peer + ")")
                                color: root.themeTokens.text
                                font.pixelSize: 12
                                font.bold: true
                            }

                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: trxDelegate.modelData.mime + " • " + trxDelegate.modelData.trust
                                color: root.themeTokens.muted
                                font.pixelSize: 11
                            }
                        }

                        Button {
                            activeFocusOnTab: true
                            text: qsTrId("continuity.share.applyClipboard")
                            Accessible.name: qsTrId("continuity.share.applyClipboard")
                            onClicked: {
                                if (root.surfaceCompatible) {
                                    root.surfaceAdapter.stageTransferAccept(trxDelegate.modelData.id);
                                }
                            }
                        }

                        Button {
                            activeFocusOnTab: true
                            enabled: root.surfaceCompatible && root.surfaceAdapter.draftSavePath.length > 0
                            text: qsTrId("continuity.share.saveDisk")
                            Accessible.name: qsTrId("continuity.share.saveDisk")
                            onClicked: {
                                if (root.surfaceCompatible) {
                                    root.surfaceAdapter.stageTransferSave(
                                        trxDelegate.modelData.id,
                                        root.surfaceAdapter.draftSavePath);
                                }
                            }
                        }
                    }
                }
            }

            Label {
                text: qsTrId("continuity.share.messagesHeading")
                    .arg(root.surfaceCompatible ? root.surfaceAdapter.inboxMessageCount : 0)
                color: root.themeTokens.text
                font.pixelSize: 13
                font.bold: true
            }

            ListView {
                Layout.fillWidth: true
                Layout.preferredHeight: 96
                clip: true
                spacing: 6
                model: root.surfaceCompatible ? root.surfaceAdapter.inboxMessages : []

                delegate: Rectangle {
                    id: msgDelegate
                    required property var modelData
                    width: ListView.view ? ListView.view.width : 420
                    height: 46
                    radius: 8
                    color: root.themeTokens.card
                    border.color: root.themeTokens.border
                    border.width: 1

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 6

                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            text: (msgDelegate.modelData.title && msgDelegate.modelData.title.length > 0
                                   ? msgDelegate.modelData.title
                                   : msgDelegate.modelData.id) + " — " + msgDelegate.modelData.peer
                            color: root.themeTokens.text
                            font.pixelSize: 12
                        }

                        Button {
                            activeFocusOnTab: true
                            text: qsTrId("continuity.share.copyMessage")
                            Accessible.name: qsTrId("continuity.share.copyMessage")
                            onClicked: {
                                if (root.surfaceCompatible) {
                                    root.surfaceAdapter.stageMessageCopy(msgDelegate.modelData.id);
                                }
                            }
                        }

                        Button {
                            activeFocusOnTab: true
                            text: qsTrId("continuity.share.dismissMessage")
                            Accessible.name: qsTrId("continuity.share.dismissMessage")
                            onClicked: {
                                if (root.surfaceCompatible) {
                                    root.surfaceAdapter.stageMessageDismiss(msgDelegate.modelData.id);
                                }
                            }
                        }
                    }
                }
            }
        }

        // 2. MEDIA TAB (Local MPRIS2 Controls + Remote Peer Media Snapshots)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            visible: root.activeTab === "media"

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    text: qsTrId("continuity.media.localHeading")
                        .arg(root.surfaceCompatible ? root.surfaceAdapter.localMediaCount : 0)
                    color: root.themeTokens.text
                    font.pixelSize: 13
                    font.bold: true
                }

                Item { Layout.fillWidth: true }

                Button {
                    objectName: "continuityShareMediaButton"
                    activeFocusOnTab: true
                    enabled: root.surfaceCompatible && root.surfaceAdapter.selectedPeerId.length > 0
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

            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: root.surfaceCompatible ? root.surfaceAdapter.localMediaPlayers : []

                delegate: Rectangle {
                    id: playerDelegate
                    required property var modelData
                    width: ListView.view ? ListView.view.width : 420
                    height: 62
                    radius: 8
                    color: root.themeTokens.card
                    border.color: root.themeTokens.border
                    border.width: 1

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 6

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: playerDelegate.modelData.title && playerDelegate.modelData.title.length > 0
                                    ? playerDelegate.modelData.title
                                    : playerDelegate.modelData.identity
                                color: root.themeTokens.text
                                font.pixelSize: 12
                                font.bold: true
                            }

                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: (playerDelegate.modelData.artist || "") + " • " + (playerDelegate.modelData.playbackStatus || "")
                                color: root.themeTokens.muted
                                font.pixelSize: 11
                            }
                        }

                        Button {
                            activeFocusOnTab: true
                            text: qsTrId("continuity.media.prev")
                            Accessible.name: qsTrId("continuity.media.prev")
                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.mediaCommand(playerDelegate.modelData.id, "previous")
                        }

                        Button {
                            activeFocusOnTab: true
                            text: qsTrId("continuity.media.playPause")
                            Accessible.name: qsTrId("continuity.media.playPause")
                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.mediaCommand(playerDelegate.modelData.id, "play-pause")
                        }

                        Button {
                            activeFocusOnTab: true
                            text: qsTrId("continuity.media.next")
                            Accessible.name: qsTrId("continuity.media.next")
                            onClicked: if (root.surfaceCompatible) root.surfaceAdapter.mediaCommand(playerDelegate.modelData.id, "next")
                        }
                    }
                }
            }

            Label {
                text: qsTrId("continuity.media.remoteHeading")
                    .arg(root.surfaceCompatible ? root.surfaceAdapter.peerMediaCount : 0)
                color: root.themeTokens.text
                font.pixelSize: 13
                font.bold: true
            }

            ListView {
                Layout.fillWidth: true
                Layout.preferredHeight: 110
                clip: true
                spacing: 6
                model: root.surfaceCompatible ? root.surfaceAdapter.peerMediaReports : []

                delegate: Rectangle {
                    id: remoteMediaDelegate
                    required property var modelData
                    width: ListView.view ? ListView.view.width : 420
                    height: 48
                    radius: 8
                    color: root.themeTokens.card
                    border.color: remoteMediaDelegate.modelData.originProven
                        ? root.themeTokens.positive
                        : root.themeTokens.border
                    border.width: 1

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            text: remoteMediaDelegate.modelData.peer + " (" + remoteMediaDelegate.modelData.trust + ")"
                            color: root.themeTokens.text
                            font.pixelSize: 12
                        }
                    }
                }
            }
        }

        // 3. HANDOFF TAB (Send & Consented Incoming Registered Activity Handoffs)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            visible: root.activeTab === "handoff"

            Label {
                text: qsTrId("continuity.handoff.sendHeading")
                color: root.themeTokens.text
                font.pixelSize: 13
                font.bold: true
            }

            TextField {
                id: handoffAppField
                objectName: "continuityHandoffAppField"
                Layout.fillWidth: true
                activeFocusOnTab: true
                placeholderText: qsTrId("continuity.handoff.appPlaceholder")
                Accessible.name: qsTrId("continuity.handoff.appPlaceholder")
                text: root.surfaceCompatible ? root.surfaceAdapter.draftHandoffAppId : ""
                onTextEdited: {
                    if (root.surfaceCompatible) {
                        root.surfaceAdapter.draftHandoffAppId = handoffAppField.text;
                    }
                }
            }

            TextField {
                id: handoffUriField
                objectName: "continuityHandoffUriField"
                Layout.fillWidth: true
                activeFocusOnTab: true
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

                TextField {
                    id: handoffTitleField
                    objectName: "continuityHandoffTitleField"
                    Layout.fillWidth: true
                    activeFocusOnTab: true
                    placeholderText: qsTrId("continuity.handoff.titlePlaceholder")
                    Accessible.name: qsTrId("continuity.handoff.titlePlaceholder")
                    text: root.surfaceCompatible ? root.surfaceAdapter.draftHandoffTitle : ""
                    onTextEdited: {
                        if (root.surfaceCompatible) {
                            root.surfaceAdapter.draftHandoffTitle = handoffTitleField.text;
                        }
                    }
                }

                Button {
                    objectName: "continuitySendHandoffButton"
                    activeFocusOnTab: true
                    enabled: root.surfaceCompatible
                        && root.surfaceAdapter.selectedPeerId.length > 0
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
                                300,
                                root.surfaceAdapter.cryptoRequired);
                        }
                    }
                }
            }

            Label {
                text: qsTrId("continuity.handoff.incomingHeading")
                    .arg(root.surfaceCompatible ? root.surfaceAdapter.handoffOfferCount : 0)
                color: root.themeTokens.text
                font.pixelSize: 13
                font.bold: true
            }

            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: root.surfaceCompatible ? root.surfaceAdapter.handoffOffers : []

                delegate: Rectangle {
                    id: handoffDelegate
                    required property var modelData
                    width: ListView.view ? ListView.view.width : 420
                    height: 62
                    radius: 8
                    color: root.themeTokens.card
                    border.color: handoffDelegate.modelData.originProven
                        ? root.themeTokens.positive
                        : root.themeTokens.border
                    border.width: 1

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 6

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: handoffDelegate.modelData.appId + " — " + handoffDelegate.modelData.uri
                                color: root.themeTokens.text
                                font.pixelSize: 12
                                font.bold: true
                            }

                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: handoffDelegate.modelData.peer + " • " + handoffDelegate.modelData.trust
                                color: root.themeTokens.muted
                                font.pixelSize: 11
                            }
                        }

                        Button {
                            activeFocusOnTab: true
                            enabled: !handoffDelegate.modelData.expired
                            text: qsTrId("continuity.handoff.acceptAction")
                            Accessible.name: qsTrId("continuity.handoff.acceptAction")
                            onClicked: {
                                if (root.surfaceCompatible) {
                                    root.surfaceAdapter.stageHandoffAccept(handoffDelegate.modelData.id, false);
                                }
                            }
                        }

                        Button {
                            activeFocusOnTab: true
                            text: qsTrId("continuity.handoff.dismissAction")
                            Accessible.name: qsTrId("continuity.handoff.dismissAction")
                            onClicked: {
                                if (root.surfaceCompatible) {
                                    root.surfaceAdapter.dismissHandoff(handoffDelegate.modelData.id);
                                }
                            }
                        }
                    }
                }
            }
        }

        // 4. RING TAB (Opt-In Locator Arm/Disarm + Rate-Limited Attention Ring)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            visible: root.activeTab === "ring"

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    text: root.surfaceCompatible && root.surfaceAdapter.ringArmed
                        ? qsTrId("continuity.ring.statusArmed")
                        : qsTrId("continuity.ring.statusDisarmed")
                    color: root.surfaceCompatible && root.surfaceAdapter.ringArmed
                        ? root.themeTokens.positive
                        : root.themeTokens.muted
                    font.pixelSize: 13
                    font.bold: true
                }

                Item { Layout.fillWidth: true }

                Button {
                    objectName: "continuityRingToggleButton"
                    activeFocusOnTab: true
                    text: root.surfaceCompatible && root.surfaceAdapter.ringArmed
                        ? qsTrId("continuity.ring.disarmAction")
                        : qsTrId("continuity.ring.armAction")
                    Accessible.name: root.surfaceCompatible && root.surfaceAdapter.ringArmed
                        ? qsTrId("continuity.ring.disarmAction")
                        : qsTrId("continuity.ring.armAction")
                    onClicked: {
                        if (!root.surfaceCompatible) return;
                        if (root.surfaceAdapter.ringArmed) {
                            root.surfaceAdapter.disarmRing();
                        } else {
                            root.surfaceAdapter.armRing(900, root.surfaceAdapter.cryptoRequired);
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                TextField {
                    id: ringNoteField
                    objectName: "continuityRingNoteField"
                    Layout.fillWidth: true
                    activeFocusOnTab: true
                    placeholderText: qsTrId("continuity.ring.notePlaceholder")
                    Accessible.name: qsTrId("continuity.ring.notePlaceholder")
                    text: root.surfaceCompatible ? root.surfaceAdapter.draftRingNote : ""
                    onTextEdited: {
                        if (root.surfaceCompatible) {
                            root.surfaceAdapter.draftRingNote = ringNoteField.text;
                        }
                    }
                }

                Button {
                    objectName: "continuitySendRingButton"
                    activeFocusOnTab: true
                    enabled: root.surfaceCompatible && root.surfaceAdapter.selectedPeerId.length > 0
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

            Label {
                text: qsTrId("continuity.ring.eventsHeading")
                    .arg(root.surfaceCompatible ? root.surfaceAdapter.ringEventCount : 0)
                color: root.themeTokens.text
                font.pixelSize: 13
                font.bold: true
            }

            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: root.surfaceCompatible ? root.surfaceAdapter.ringEvents : []

                delegate: Rectangle {
                    id: ringDelegate
                    required property var modelData
                    width: ListView.view ? ListView.view.width : 420
                    height: 52
                    radius: 8
                    color: root.themeTokens.card
                    border.color: ringDelegate.modelData.originProven
                        ? root.themeTokens.positive
                        : root.themeTokens.border
                    border.width: 1

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            text: ringDelegate.modelData.peer + " — " + (ringDelegate.modelData.note || ringDelegate.modelData.id)
                            color: root.themeTokens.text
                            font.pixelSize: 12
                        }
                    }
                }
            }
        }
    }
}
