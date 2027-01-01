// SPDX-License-Identifier: MIT
import QtQuick
import QtTest
import "../../gui"

Item {
    id: testRoot
    width: 600
    height: 700

    QtObject {
        id: mockAdapter
        property string surfaceApi: "synapse.continuity.panel/v1"
        property bool loaded: true
        property bool canInteract: true
        property string selectedSuiteTab: "share"
        property string selectedPeerId: "peer-beta00000002"
        property bool cryptoRequired: true
        property string localPeerId: "peer-alpha0000001"
        property string localFingerprint: "0123456789abcdef"
        property var localDevice: ({"os": "Synapse Linux", "kernel": "7.3.9", "ramGb": 128, "batteryPercent": 100, "deviceIcon": "device-laptop"})
        property var providers: [{"id": "deskflow", "installed": true, "ready": true}]
        property var peerDevices: [{"peerId": "peer-beta00000002", "name": "Workstation Studio", "subtitle": "Synapse Linux x86_64", "verified": true, "deviceIcon": "device-desktop", "batteryPercent": -1, "ramGb": 64}]
        property var trustedPeers: [{"peerId": "peer-beta00000002", "status": "trusted", "label": "Workstation Studio"}]
        property string selectedInputEdge: "right"
        property bool inputSessionActive: false
        property string draftPairPeerId: ""
        property string draftPairPubkey: ""
        property string draftPairLabel: ""
        property string pairInviteUri: ""
        property string pairInviteQrDataUri: ""
        property string lastPairSas: ""
        property string lastPairedPeerId: ""
        property var peerGrants: ({})
        property string peerGrantsPeerId: ""
        property var remotePeers: []
        property var pendingTransfers: []
        property int pendingTransferCount: 0
        property var inboxMessages: []
        property int inboxMessageCount: 0
        property var localMediaPlayers: []
        property int localMediaCount: 0
        property var peerMediaReports: []
        property int peerMediaCount: 0
        property var handoffOffers: []
        property int handoffOfferCount: 0
        property bool ringArmed: false
        property var ringEvents: []
        property int ringEventCount: 0
        property string draftFilePath: "/tmp/artifact.tar.zst"
        property string draftSavePath: "/tmp/incoming.tar.zst"
        property string draftHandoffAppId: "org.synapse.files"
        property string draftHandoffUri: "https://synapse-linux.github.io/docs"
        property string draftHandoffTitle: "Docs"
        property string draftRingNote: "Desk"
        property bool confirmationPending: false
        property string confirmationAction: ""
        property string confirmationPeer: ""
        property string confirmationPeerName: ""
        property string confirmationTrust: ""
        property string confirmationDetail: ""
        property string lastError: ""
        property string lastStatus: ""
        property string browserDir: "/tmp"
        property var browserEntries: []
        property int cancelCount: 0
        property int confirmCount: 0

        function requestHide() { return !mockAdapter.confirmationPending; }
        function requestUnload() { return !mockAdapter.confirmationPending; }
        function refresh() { return true; }
        function clearFeedback() { mockAdapter.lastError = ""; mockAdapter.lastStatus = ""; }
        function browseDirectory() { return true; }
        function browseParentDirectory() { return true; }
        function cancelStagedAction() {
            mockAdapter.cancelCount += 1;
            mockAdapter.confirmationPending = false;
        }
        function confirmStagedAction() {
            mockAdapter.confirmCount += 1;
            mockAdapter.confirmationPending = false;
            return true;
        }
    }

    QtObject {
        id: incompatibleAdapter
        property string surfaceApi: "foreign.unsupported/v2"
        property bool loaded: true
        property bool canInteract: true
        function requestHide() { return true; }
        function requestUnload() { return true; }
    }

    QtObject {
        id: mockLocalization
        property bool rightToLeft: false
    }

    ContinuityPopupContent {
        id: validPopup
        anchors.fill: parent
        surfaceAdapter: mockAdapter
        localization: mockLocalization
    }

    ContinuityPopupContent {
        id: rejectedPopup
        visible: false
        surfaceAdapter: incompatibleAdapter
    }

    QtObject {
        id: gestureToken
    }

    TestCase {
        name: "ContinuityPluginLifecycle"
        when: windowShown

        function test_manifestIdentityAndCompatibilityRejection() {
            compare(validPopup.pluginId, "org.synapse.continuity");
            compare(validPopup.hostApiId, "synapse.shell.graphical-plugin");
            compare(validPopup.hostApiVersion, 1);
            compare(validPopup.pluginSurface, "shell-panel");
            verify(validPopup.surfaceCompatible);
            verify(validPopup.functionalReady);
            verify(validPopup.interactionAllowed);

            // Incompatible surfaceApi must fail closed without enabling interaction
            verify(!rejectedPopup.surfaceCompatible);
            verify(!rejectedPopup.functionalReady);
            verify(!rejectedPopup.interactionAllowed);
            verify(!rejectedPopup.enabled);
        }

        function test_confirmationAndGestureBlockHideAndUnload() {
            verify(validPopup.requestHide());
            verify(validPopup.requestUnload());

            // Pending security consent latch blocks hide/unload instead of dropping confirmation
            mockAdapter.confirmationPending = true;
            mockAdapter.confirmationAction = "transfer-save";
            mockAdapter.confirmationPeer = "peer-beta00000002";
            mockAdapter.confirmationTrust = "verified";
            verify(!validPopup.requestHide());
            verify(!validPopup.requestUnload());

            mockAdapter.cancelStagedAction();
            compare(mockAdapter.cancelCount, 1);
            verify(validPopup.requestHide());
            verify(validPopup.requestUnload());

            // Active gesture ownership also blocks hide/unload until closed
            validPopup.gestureOpened(gestureToken);
            verify(!validPopup.requestHide());
            verify(!validPopup.requestUnload());
            validPopup.gestureClosed(gestureToken);
            verify(validPopup.requestHide());
            verify(validPopup.requestUnload());
        }

        function test_draftsSelectionPreservedAcrossHideTabTemplateAndRtl() {
            validPopup.active = false;
            verify(!validPopup.enabled);
            validPopup.active = true;
            verify(validPopup.enabled);

            // Switch tabs and swap theme template tokens
            mockAdapter.selectedSuiteTab = "handoff";
            compare(validPopup.activeTab, "handoff");

            validPopup.themeTokens = {
                "displayName": "Catppuccin Mocha",
                "background": "#1e1e2e",
                "surface": "#181825",
                "surfaceHover": "#313244",
                "border": "#45475a",
                "accent": "#cba6f7",
                "accentSoft": "#30cba6f7",
                "onAccent": "#0d1117",
                "urgent": "#f38ba8",
                "urgentSoft": "#2cf38ba8",
                "onUrgent": "#0d1117",
                "text": "#cdd6f4",
                "muted": "#6c7086",
                "fontFamily": "monospace",
                "radius": 8
            };

            // Selection and drafts remain intact in the C++ owner
            compare(mockAdapter.selectedPeerId, "peer-beta00000002");
            compare(mockAdapter.draftFilePath, "/tmp/artifact.tar.zst");
            compare(mockAdapter.draftHandoffUri, "https://synapse-linux.github.io/docs");

            // RTL layout mirroring follows localization direction
            verify(!validPopup.LayoutMirroring.enabled);
            mockLocalization.rightToLeft = true;
            verify(validPopup.LayoutMirroring.enabled);
            mockLocalization.rightToLeft = false;
            verify(!validPopup.LayoutMirroring.enabled);
        }
    }
}
