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
        property var trustedPeers: [{"peerId": "peer-beta00000002", "status": "trusted"}]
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
        property string confirmationTrust: ""
        property int cancelCount: 0
        property int confirmCount: 0

        function requestHide() { return !mockAdapter.confirmationPending; }
        function requestUnload() { return !mockAdapter.confirmationPending; }
        function refresh() { return true; }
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
                "background": "#1a1b26",
                "surface": "#13141c",
                "card": "#24283b",
                "border": "#414868",
                "accent": "#7aa2f7",
                "positive": "#9ece6a",
                "warning": "#e0af68",
                "urgent": "#f7768e",
                "text": "#a9b1d6",
                "muted": "#565f89"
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
