// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_TOUCH_SURFACE_ADAPTER_H
#define SYNAPSE_CONTINUITY_TOUCH_SURFACE_ADAPTER_H

#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

// Owned typed Qt6 bridge for Synapse Continuity graphical surfaces:
// - Desktop & Shell Continuity Panel (Appunti e File / Passa Attivita / Multimedia / Trova Dispositivo)
// - Auxiliary Touch Display (TD0/TD1/TD2a/TD2b, surface "window")
// Enforces the Synapse boundary:
//   authoritative C17 core (synapse-continuity) -> versioned JSON -> this typed Qt bridge -> presentation-only QML.
class SynapseTouchSurfaceAdapter : public QObject {
    Q_OBJECT

    // Synapse graphical plugin host contract (synapse.graphical-plugin-manifest/v1)
    Q_PROPERTY(QString surfaceApi READ surfaceApi CONSTANT)
    Q_PROPERTY(bool loaded READ loaded NOTIFY stateChanged)
    Q_PROPERTY(bool canInteract READ canInteract NOTIFY confirmationChanged)

    // TD0 display & input isolation state
    Q_PROPERTY(bool configured READ configured NOTIFY stateChanged)
    Q_PROPERTY(QString displayId READ displayId NOTIFY stateChanged)
    Q_PROPERTY(QString displayLabel READ displayLabel NOTIFY stateChanged)
    Q_PROPERTY(QString powerState READ powerState NOTIFY stateChanged)
    Q_PROPERTY(int brightness READ brightness NOTIFY stateChanged)
    Q_PROPERTY(bool wakeOnTouch READ wakeOnTouch NOTIFY stateChanged)
    Q_PROPERTY(bool touchEnabled READ touchEnabled NOTIFY stateChanged)
    Q_PROPERTY(bool pointerEnabled READ pointerEnabled NOTIFY stateChanged)
    Q_PROPERTY(bool keyboardEnabled READ keyboardEnabled NOTIFY stateChanged)
    Q_PROPERTY(bool touchOnlyActive READ touchOnlyActive NOTIFY stateChanged)
    Q_PROPERTY(qint64 leaseExpiresAt READ leaseExpiresAt NOTIFY stateChanged)

    // TD2a local companion dashboard state & mode routing
    Q_PROPERTY(QString selectedMode READ selectedMode WRITE setSelectedMode NOTIFY modeChanged)
    Q_PROPERTY(QString selectedSuiteTab READ selectedSuiteTab WRITE setSelectedSuiteTab NOTIFY modeChanged)
    Q_PROPERTY(QString activeProfileId READ activeProfileId NOTIFY dashboardChanged)
    Q_PROPERTY(QString activeProfileTitle READ activeProfileTitle NOTIFY dashboardChanged)
    Q_PROPERTY(QString resolveReason READ resolveReason NOTIFY dashboardChanged)
    Q_PROPERTY(bool manualPin READ manualPin NOTIFY dashboardChanged)
    Q_PROPERTY(int gridColumns READ gridColumns NOTIFY dashboardChanged)
    Q_PROPERTY(int gridRows READ gridRows NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantList profiles READ profiles NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantList activeWidgets READ activeWidgets NOTIFY dashboardChanged)

    // Multi-node Peer / Trust / Quick Share / Inbox / Local Device / Providers state
    Q_PROPERTY(QString localPeerId READ localPeerId NOTIFY fleetChanged)
    Q_PROPERTY(QString localFingerprint READ localFingerprint NOTIFY fleetChanged)
    Q_PROPERTY(QVariantMap localDevice READ localDevice NOTIFY fleetChanged)
    Q_PROPERTY(QVariantList providers READ providers NOTIFY fleetChanged)
    Q_PROPERTY(QVariantList peerDevices READ peerDevices NOTIFY fleetChanged)
    Q_PROPERTY(QVariantList discoveredPeers READ discoveredPeers NOTIFY fleetChanged)
    Q_PROPERTY(QVariantList trustedPeers READ trustedPeers NOTIFY fleetChanged)
    Q_PROPERTY(QVariantList remotePeers READ remotePeers NOTIFY fleetChanged)
    Q_PROPERTY(QVariantList pendingTransfers READ pendingTransfers NOTIFY fleetChanged)
    Q_PROPERTY(QVariantList inboxMessages READ inboxMessages NOTIFY fleetChanged)
    Q_PROPERTY(int verifiedPeerCount READ verifiedPeerCount NOTIFY fleetChanged)
    Q_PROPERTY(int pendingTransferCount READ pendingTransferCount NOTIFY fleetChanged)
    Q_PROPERTY(int inboxMessageCount READ inboxMessageCount NOTIFY fleetChanged)

    // Media Control (media-control/v1)
    Q_PROPERTY(QVariantList localMediaPlayers READ localMediaPlayers NOTIFY suiteChanged)
    Q_PROPERTY(QVariantList peerMediaReports READ peerMediaReports NOTIFY suiteChanged)
    Q_PROPERTY(int localMediaCount READ localMediaCount NOTIFY suiteChanged)
    Q_PROPERTY(int peerMediaCount READ peerMediaCount NOTIFY suiteChanged)

    // Registered Activity Handoff (activity-handoff/v1)
    Q_PROPERTY(QVariantList handoffOffers READ handoffOffers NOTIFY suiteChanged)
    Q_PROPERTY(int handoffOfferCount READ handoffOfferCount NOTIFY suiteChanged)
    Q_PROPERTY(QVariantList activitiesV2 READ activitiesV2 NOTIFY suiteChanged)
    Q_PROPERTY(int activityV2Count READ activityV2Count NOTIFY suiteChanged)
    Q_PROPERTY(QVariantMap lastActivityResume READ lastActivityResume NOTIFY suiteChanged)

    // Opt-in Peer Attention Ring (find-ring/v1)
    Q_PROPERTY(bool ringArmed READ ringArmed NOTIFY suiteChanged)
    Q_PROPERTY(bool ringRequireVerified READ ringRequireVerified NOTIFY suiteChanged)
    Q_PROPERTY(qint64 ringExpiresAt READ ringExpiresAt NOTIFY suiteChanged)
    Q_PROPERTY(QVariantList ringEvents READ ringEvents NOTIFY suiteChanged)
    Q_PROPERTY(int ringEventCount READ ringEventCount NOTIFY suiteChanged)

    // Native Keyboard & Pointer Sharing (input-sharing/v1)
    Q_PROPERTY(QString selectedInputEdge READ selectedInputEdge WRITE setSelectedInputEdge NOTIFY inputChanged)
    Q_PROPERTY(bool inputSessionActive READ inputSessionActive NOTIFY inputChanged)
    Q_PROPERTY(QString inputSessionMode READ inputSessionMode NOTIFY inputChanged)
    Q_PROPERTY(QVariantList inputTopologyDevices READ inputTopologyDevices NOTIFY inputChanged)
    Q_PROPERTY(QString inputEmergencyHotkey READ inputEmergencyHotkey NOTIFY inputChanged)

    // Operational selection & drafts owned by C++ bridge (preserved across hide/reload/theme/locale)
    Q_PROPERTY(QString selectedPeerId READ selectedPeerId WRITE setSelectedPeerId NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedPeerName READ selectedPeerName NOTIFY selectionChanged)
    Q_PROPERTY(bool cryptoRequired READ cryptoRequired WRITE setCryptoRequired NOTIFY selectionChanged)
    Q_PROPERTY(QString draftFilePath READ draftFilePath WRITE setDraftFilePath NOTIFY draftsChanged)
    Q_PROPERTY(QString draftSavePath READ draftSavePath WRITE setDraftSavePath NOTIFY draftsChanged)
    Q_PROPERTY(QString draftHandoffAppId READ draftHandoffAppId WRITE setDraftHandoffAppId NOTIFY draftsChanged)
    Q_PROPERTY(QString draftHandoffUri READ draftHandoffUri WRITE setDraftHandoffUri NOTIFY draftsChanged)
    Q_PROPERTY(QString draftHandoffTitle READ draftHandoffTitle WRITE setDraftHandoffTitle NOTIFY draftsChanged)
    Q_PROPERTY(QString draftRingNote READ draftRingNote WRITE setDraftRingNote NOTIFY draftsChanged)
    Q_PROPERTY(QString draftPairPeerId READ draftPairPeerId WRITE setDraftPairPeerId NOTIFY draftsChanged)
    Q_PROPERTY(QString draftPairPubkey READ draftPairPubkey WRITE setDraftPairPubkey NOTIFY draftsChanged)
    Q_PROPERTY(QString draftPairLabel READ draftPairLabel WRITE setDraftPairLabel NOTIFY draftsChanged)
    Q_PROPERTY(QString pairInviteUri READ pairInviteUri NOTIFY pairingChanged)
    Q_PROPERTY(QString pairInviteQrDataUri READ pairInviteQrDataUri NOTIFY pairingChanged)
    Q_PROPERTY(QString lastPairSas READ lastPairSas NOTIFY pairingChanged)
    Q_PROPERTY(QString lastPairedPeerId READ lastPairedPeerId NOTIFY pairingChanged)
    Q_PROPERTY(QVariantMap peerGrants READ peerGrants NOTIFY pairingChanged)
    Q_PROPERTY(QString peerGrantsPeerId READ peerGrantsPeerId NOTIFY pairingChanged)

    // Read-only themed in-window file chooser state
    Q_PROPERTY(QString browserDir READ browserDir NOTIFY browserChanged)
    Q_PROPERTY(QVariantList browserEntries READ browserEntries NOTIFY browserChanged)

    // Two-step explicit operator consent latch (blocks hide/unload while pending)
    Q_PROPERTY(bool confirmationPending READ confirmationPending NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationAction READ confirmationAction NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationTargetId READ confirmationTargetId NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationPeer READ confirmationPeer NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationPeerName READ confirmationPeerName NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationTrust READ confirmationTrust NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationDetail READ confirmationDetail WRITE setConfirmationDetail NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationFileName READ confirmationFileName NOTIFY confirmationChanged)

    // M06-UI: Multimedia Clipboard History & Quick Picker
    Q_PROPERTY(QVariantList clipboardHistory READ clipboardHistory NOTIFY clipboardHistoryChanged)
    Q_PROPERTY(int clipboardHistoryCount READ clipboardHistoryCount NOTIFY clipboardHistoryChanged)
    Q_PROPERTY(QString clipboardSearchQuery READ clipboardSearchQuery WRITE setClipboardSearchQuery NOTIFY clipboardHistoryChanged)
    Q_PROPERTY(QString clipboardKindFilter READ clipboardKindFilter WRITE setClipboardKindFilter NOTIFY clipboardHistoryChanged)

    // Diagnostics & M02/M03 Reactive Telemetry / Dynamic Capability Registry
    Q_PROPERTY(QString lastError READ lastError NOTIFY errorChanged)
    Q_PROPERTY(QString lastStatus READ lastStatus NOTIFY statusChanged)
    Q_PROPERTY(QVariantList capabilityRegistry READ capabilityRegistry NOTIFY capabilitiesChanged)
    Q_PROPERTY(QVariantMap capabilitySummary READ capabilitySummary NOTIFY capabilitiesChanged)
    Q_PROPERTY(qint64 lastSnapshotEpochMs READ lastSnapshotEpochMs NOTIFY telemetryChanged)
    Q_PROPERTY(qint64 snapshotAgeMs READ snapshotAgeMs NOTIFY telemetryChanged)
    Q_PROPERTY(bool snapshotStale READ snapshotStale NOTIFY telemetryChanged)
    Q_PROPERTY(bool watchConnected READ watchConnected NOTIFY telemetryChanged)
    Q_PROPERTY(int processesSpawnedTotal READ processesSpawnedTotal NOTIFY telemetryChanged)

public:
    explicit SynapseTouchSurfaceAdapter(const QString &backendBinary,
                                        const QString &stateDir = QString(),
                                        QObject *parent = nullptr);

    void setSocketPath(const QString &socketPath) { m_socketPath = socketPath; }
    QString socketPath() const { return m_socketPath; }
    void setPeerIdOverride(const QString &peerId) { m_peerIdOverride = peerId; }
    QString peerIdOverride() const { return m_peerIdOverride; }

    QString surfaceApi() const { return QStringLiteral("synapse.continuity.panel/v1"); }
    bool loaded() const { return m_loaded; }
    bool canInteract() const { return m_loaded; }

    bool configured() const { return m_configured; }
    QString displayId() const { return m_displayId; }
    QString displayLabel() const { return m_displayLabel; }
    QString powerState() const { return m_powerState; }
    int brightness() const { return m_brightness; }
    bool wakeOnTouch() const { return m_wakeOnTouch; }
    bool touchEnabled() const { return m_touchEnabled; }
    bool pointerEnabled() const { return m_pointerEnabled; }
    bool keyboardEnabled() const { return m_keyboardEnabled; }
    bool touchOnlyActive() const { return m_touchEnabled && !m_pointerEnabled && !m_keyboardEnabled; }
    qint64 leaseExpiresAt() const { return m_leaseExpiresAt; }

    QString selectedMode() const { return m_selectedMode; }
    void setSelectedMode(const QString &mode);
    QString selectedSuiteTab() const { return m_selectedSuiteTab; }
    void setSelectedSuiteTab(const QString &tab);

    QString activeProfileId() const { return m_activeProfileId; }
    QString activeProfileTitle() const { return m_activeProfileTitle; }
    QString resolveReason() const { return m_resolveReason; }
    bool manualPin() const { return m_manualPin; }
    int gridColumns() const { return m_gridColumns; }
    int gridRows() const { return m_gridRows; }
    QVariantList profiles() const { return m_profiles; }
    QVariantList activeWidgets() const { return m_activeWidgets; }

    QString localPeerId() const { return m_localPeerId; }
    QString localFingerprint() const { return m_localFingerprint; }
    QVariantMap localDevice() const { return m_localDevice; }
    QVariantList providers() const { return m_providers; }
    QVariantList peerDevices() const { return m_peerDevices; }
    QVariantList discoveredPeers() const { return m_discoveredPeers; }
    QVariantList trustedPeers() const { return m_trustedPeers; }
    QVariantList remotePeers() const { return m_remotePeers; }
    QVariantList pendingTransfers() const { return m_pendingTransfers; }
    QVariantList inboxMessages() const { return m_inboxMessages; }
    int verifiedPeerCount() const { return m_verifiedPeerCount; }
    int pendingTransferCount() const { return m_pendingTransfers.size(); }
    int inboxMessageCount() const { return m_inboxMessages.size(); }

    QVariantList localMediaPlayers() const { return m_localMediaPlayers; }
    QVariantList peerMediaReports() const { return m_peerMediaReports; }
    int localMediaCount() const { return m_localMediaPlayers.size(); }
    int peerMediaCount() const { return m_peerMediaReports.size(); }

    QVariantList handoffOffers() const { return m_handoffOffers; }
    int handoffOfferCount() const { return m_handoffOffers.size(); }
    QVariantList activitiesV2() const { return m_activitiesV2; }
    int activityV2Count() const { return m_activitiesV2.size(); }
    QVariantMap lastActivityResume() const { return m_lastActivityResume; }

    bool ringArmed() const { return m_ringArmed; }
    bool ringRequireVerified() const { return m_ringRequireVerified; }
    qint64 ringExpiresAt() const { return m_ringExpiresAt; }
    QVariantList ringEvents() const { return m_ringEvents; }
    int ringEventCount() const { return m_ringEvents.size(); }

    QString selectedPeerId() const { return m_selectedPeerId; }
    void setSelectedPeerId(const QString &peerId);
    QString selectedPeerName() const { return peerDisplayName(m_selectedPeerId); }
    bool cryptoRequired() const { return m_cryptoRequired; }
    void setCryptoRequired(bool required);

    QString draftFilePath() const { return m_draftFilePath; }
    void setDraftFilePath(const QString &path);
    QString draftSavePath() const { return m_draftSavePath; }
    void setDraftSavePath(const QString &path);
    QString draftHandoffAppId() const { return m_draftHandoffAppId; }
    void setDraftHandoffAppId(const QString &appId);
    QString draftHandoffUri() const { return m_draftHandoffUri; }
    void setDraftHandoffUri(const QString &uri);
    QString draftHandoffTitle() const { return m_draftHandoffTitle; }
    void setDraftHandoffTitle(const QString &title);
    QString selectedInputEdge() const { return m_selectedInputEdge; }
    void setSelectedInputEdge(const QString &edge);
    bool inputSessionActive() const { return m_inputProc && m_inputProc->state() != QProcess::NotRunning; }
    QString inputSessionMode() const { return m_inputSessionMode; }
    QVariantList inputTopologyDevices() const { return m_inputTopologyDevices; }
    QString inputEmergencyHotkey() const { return m_inputEmergencyHotkey; }

    QString draftRingNote() const { return m_draftRingNote; }
    void setDraftRingNote(const QString &note);
    QString draftPairPeerId() const { return m_draftPairPeerId; }
    void setDraftPairPeerId(const QString &v);
    QString draftPairPubkey() const { return m_draftPairPubkey; }
    void setDraftPairPubkey(const QString &v);
    QString draftPairLabel() const { return m_draftPairLabel; }
    void setDraftPairLabel(const QString &v);

    QString browserDir() const { return m_browserDir; }
    QVariantList browserEntries() const { return m_browserEntries; }

    bool confirmationPending() const { return m_confirmationPending; }
    QString confirmationAction() const { return m_confirmationAction; }
    QString confirmationTargetId() const { return m_confirmationTargetId; }
    QString confirmationPeer() const { return m_confirmationPeer; }
    QString confirmationPeerName() const { return peerDisplayName(m_confirmationPeer); }
    QString confirmationTrust() const { return m_confirmationTrust; }
    QString confirmationDetail() const { return m_confirmationDetail; }
    void setConfirmationDetail(const QString &detail);
    QString confirmationFileName() const { return m_confirmationFileName; }

    QString lastError() const { return m_lastError; }
    QString lastStatus() const { return m_lastStatus; }
    QVariantList capabilityRegistry() const { return m_capabilityRegistry; }
    QVariantMap capabilitySummary() const { return m_capabilitySummary; }
    qint64 lastSnapshotEpochMs() const { return m_lastSnapshotEpochMs; }
    qint64 snapshotAgeMs() const {
        return m_snapshotClock.isValid() ? m_snapshotClock.elapsed() : -1;
    }
    bool snapshotStale() const { return m_snapshotStale; }
    bool watchConnected() const {
        return m_watchProc && m_watchProc->state() == QProcess::Running;
    }
    int processesSpawnedTotal() const { return m_processesSpawnedTotal; }

    // Plugin lifecycle boundaries
    Q_INVOKABLE bool requestHide() const { return !m_confirmationPending; }
    Q_INVOKABLE bool requestUnload() const { return !m_confirmationPending; }

    // Presentation helpers
    Q_INVOKABLE QString peerDisplayName(const QString &peerId) const;
    Q_INVOKABLE QString formatBytes(qint64 bytes) const;
    Q_INVOKABLE QString fileIconKind(const QString &fileName, const QString &mime, bool isDir = false) const;
    Q_INVOKABLE QString defaultSavePathForTransfer(const QString &transferId) const;
    Q_INVOKABLE void clearFeedback();

    // Keyboard & Pointer Sharing (input-sharing/v1)
    Q_INVOKABLE bool startInputShare(const QString &peerId, const QString &edge);
    Q_INVOKABLE bool startInputReceive(const QString &peerId);
    Q_INVOKABLE void stopInputSession();
    Q_INVOKABLE bool refreshInputTopology();
    Q_INVOKABLE bool placeInputPeer(const QString &peerId, const QString &edge,
                                    const QString &label = QString(),
                                    int width = 1920, int height = 1080,
                                    double dpiScale = 1.0);
    Q_INVOKABLE bool removeInputPeer(const QString &peerId);
    Q_INVOKABLE bool triggerEmergencyInputReturn();

    // Device Trust Pairing & Revocation (Ed25519 + SAS)
    Q_INVOKABLE bool pairTrustedPeer(const QString &peerId, const QString &pubkeyHex,
                                     const QString &label);
    Q_INVOKABLE bool revokeTrustedPeer(const QString &peerId);

    // M04: Graphical pairing invite (URI + QR SVG), URI import and per-peer capability grants
    Q_INVOKABLE bool createPairInvite(const QString &host = QString(), int port = 0,
                                      const QString &label = QString());
    Q_INVOKABLE bool acceptPairUri(const QString &uri, const QString &label = QString());
    Q_INVOKABLE bool refreshPeerGrants(const QString &peerId);
    Q_INVOKABLE bool setPeerGrant(const QString &peerId, const QString &scope, bool allowed,
                                  int ttlSeconds = 0);
    QString pairInviteUri() const { return m_pairInviteUri; }
    QString pairInviteQrDataUri() const { return m_pairInviteQrDataUri; }
    QString lastPairSas() const { return m_lastPairSas; }
    QString lastPairedPeerId() const { return m_lastPairedPeerId; }
    QVariantMap peerGrants() const { return m_peerGrants; }
    QString peerGrantsPeerId() const { return m_peerGrantsPeerId; }

    // Themed in-window file browser
    Q_INVOKABLE bool browseDirectory(const QString &dirPath = QString());
    Q_INVOKABLE bool browseParentDirectory();

    // Refresh, Reactive Persistent Watch (M03) & TD0/TD2a display operations
    // M06-UI: Multimedia Clipboard History actions
    QVariantList clipboardHistory() const { return m_clipboardHistory; }
    int clipboardHistoryCount() const { return static_cast<int>(m_clipboardHistory.size()); }
    QString clipboardSearchQuery() const { return m_clipboardSearchQuery; }
    QString clipboardKindFilter() const { return m_clipboardKindFilter; }
    Q_INVOKABLE void setClipboardSearchQuery(const QString &query);
    Q_INVOKABLE void setClipboardKindFilter(const QString &kind);
    Q_INVOKABLE bool refreshClipboardHistory();
    Q_INVOKABLE QString readClipboardItemFullText(const QString &id) const;
    Q_INVOKABLE bool openClipboardItem(const QString &id);
    Q_INVOKABLE bool dispatchCompositorPaste();
    Q_INVOKABLE bool restoreClipboardItem(const QString &id);
    Q_INVOKABLE bool togglePinClipboardItem(const QString &id, bool pinned);
    Q_INVOKABLE bool deleteClipboardItem(const QString &id);
    Q_INVOKABLE bool clearClipboardHistory(bool includePinned = false);

    Q_INVOKABLE bool refresh();
    Q_INVOKABLE bool refreshLegacyMultiProcess();
    Q_INVOKABLE bool startReactiveWatch(int intervalMs = 400);
    Q_INVOKABLE void stopReactiveWatch();
    Q_INVOKABLE bool refreshSuite();
    Q_INVOKABLE bool setPowerState(const QString &state, int brightness = -1);
    Q_INVOKABLE bool touchWake();
    Q_INVOKABLE bool requestInputLease(bool enablePointer, bool enableKeyboard, int ttlSeconds);
    Q_INVOKABLE bool revokeInputLease();
    Q_INVOKABLE bool activateDashboard(const QString &profileId);
    Q_INVOKABLE bool setAutoDashboard();
    Q_INVOKABLE bool resolveForContext(const QString &processName, const QString &windowTitle);

    // Quick Share (Clipboard & SHA-256 File Transfer + Multi-File/Folder Drag-and-Drop)
    Q_INVOKABLE bool sendClipboardToPeer(const QString &peerId, bool requireCrypto = true);
    Q_INVOKABLE bool sendClipboardToEndpoint(const QString &host, int port, bool requireCrypto = true);
    Q_INVOKABLE bool sendFileToPeer(const QString &peerId, const QString &filePath,
                                    bool requireCrypto = true);
    Q_INVOKABLE bool sendFileToEndpoint(const QString &host, int port, const QString &filePath,
                                        bool requireCrypto = true);
    Q_INVOKABLE QString localPathFromUrl(const QString &urlOrPath) const;
    Q_INVOKABLE int sendDroppedUrlsToPeer(const QString &peerId, const QVariantList &urls,
                                          bool requireCrypto = true);

    // Two-step consented actions (never bypasses [y/N] operator confirmation)
    Q_INVOKABLE bool stageTransferAccept(const QString &transferId);
    Q_INVOKABLE bool stageTransferSave(const QString &transferId,
                                       const QString &destinationPath = QString());
    Q_INVOKABLE bool stageMessageCopy(const QString &messageId);
    Q_INVOKABLE bool stageMessageDismiss(const QString &messageId);
    Q_INVOKABLE bool stageHandoffAccept(const QString &handoffId, bool openUri = false);
    Q_INVOKABLE bool confirmStagedAction();
    Q_INVOKABLE void cancelStagedAction();

    // Media Control & Cross-Node Snapshots
    Q_INVOKABLE bool mediaCommand(const QString &playerId, const QString &action);
    Q_INVOKABLE bool sendMediaSnapshotToPeer(const QString &peerId, bool requireCrypto = true);
    Q_INVOKABLE bool sendMediaSnapshotToEndpoint(const QString &host, int port,
                                                 bool requireCrypto = true);

    // Activity Handoff
    Q_INVOKABLE bool sendHandoffToPeer(const QString &peerId, const QString &appId,
                                       const QString &uri, const QString &title,
                                       int ttlSeconds = 300, bool requireCrypto = true);
    Q_INVOKABLE bool sendHandoffToEndpoint(const QString &host, int port, const QString &appId,
                                           const QString &uri, const QString &title,
                                           int ttlSeconds = 300, bool requireCrypto = true);
    Q_INVOKABLE bool dismissHandoff(const QString &handoffId);
    // M07: Rich Cross-Platform Activity Handoff v2
    Q_INVOKABLE bool inspectActivityV2(const QString &activityId, const QString &localFile = QString());
    Q_INVOKABLE bool resumeActivityV2(const QString &activityId,
                                      const QString &conflictPolicy = QStringLiteral("abort"),
                                      bool launch = true,
                                      const QString &localFile = QString());
    Q_INVOKABLE bool dismissActivityV2(const QString &activityId);

    // Peer Attention Ring
    Q_INVOKABLE bool armRing(int durationSeconds = 900, bool requireVerified = true);
    Q_INVOKABLE bool disarmRing();
    Q_INVOKABLE bool sendRingToPeer(const QString &peerId, const QString &note,
                                    bool requireCrypto = true);
    Q_INVOKABLE bool sendRingToEndpoint(const QString &host, int port, const QString &note,
                                        bool requireCrypto = true);

signals:
    void stateChanged();
    void modeChanged();
    void dashboardChanged();
    void fleetChanged();
    void suiteChanged();
    void inputChanged();
    void selectionChanged();
    void draftsChanged();
    void browserChanged();
    void confirmationChanged();
    void capabilitiesChanged();
    void telemetryChanged();
    void clipboardHistoryChanged();
    void errorChanged();
    void statusChanged();
    void pairingChanged();

private:
    bool runBackendJson(const QStringList &args, QVariantMap *outObj,
                        const QByteArray &stdinBytes = QByteArray(),
                        QByteArray *stderrOut = nullptr);
    bool applyAggregatedSnapshot(const QVariantMap &snap);
    void onWatchReadyRead();
    void applyDisplayStatus(const QVariantMap &doc);
    bool refreshDashboards(const QString &processName, const QString &windowTitle);
    bool loadActiveProfileWidgets(const QString &profileId);
    bool refreshFleet();
    void rebuildPeerDevices();
    void stageConfirmation(const QString &action, const QString &targetId,
                           const QString &peer, const QString &trust,
                           const QString &detail, const QString &fileName = QString(),
                           bool openUri = false);
    void clearConfirmation();
    void setError(const QString &err);
    void setStatus(const QString &status);

    QString m_backendBinary;
    QString m_stateDir;
    QString m_socketPath;
    QString m_peerIdOverride;
    QString m_lastProcess;
    QString m_lastWindowTitle;

    bool m_loaded = false;
    bool m_configured = false;
    QString m_displayId;
    QString m_displayLabel;
    QString m_powerState = QStringLiteral("active");
    int m_brightness = 80;
    bool m_wakeOnTouch = true;
    bool m_touchEnabled = true;
    bool m_pointerEnabled = false;
    bool m_keyboardEnabled = false;
    qint64 m_leaseExpiresAt = 0;

    QString m_selectedMode = QStringLiteral("suite");
    QString m_selectedSuiteTab = QStringLiteral("share");
    QString m_activeProfileId;
    QString m_activeProfileTitle;
    QString m_resolveReason;
    bool m_manualPin = false;
    int m_gridColumns = 6;
    int m_gridRows = 4;
    QVariantList m_profiles;
    QVariantList m_activeWidgets;

    QString m_localPeerId;
    QString m_localFingerprint;
    QVariantMap m_localDevice;
    QVariantList m_providers;
    QVariantList m_peerDevices;
    QVariantList m_discoveredPeers;
    QVariantList m_trustedPeers;
    QVariantList m_remotePeers;
    QVariantList m_pendingTransfers;
    QVariantList m_inboxMessages;
    int m_verifiedPeerCount = 0;

    QVariantList m_localMediaPlayers;
    QVariantList m_peerMediaReports;
    QVariantList m_handoffOffers;
    QVariantList m_activitiesV2;
    QVariantMap m_lastActivityResume;

    bool m_ringArmed = false;
    bool m_ringRequireVerified = true;
    qint64 m_ringExpiresAt = 0;
    QVariantList m_ringEvents;

    QString m_selectedPeerId;
    bool m_cryptoRequired = true;
    QString m_draftFilePath;
    QString m_draftSavePath;
    QString m_draftHandoffAppId = QStringLiteral("org.synapse.browser");
    QString m_draftHandoffUri;
    QString m_draftHandoffTitle;
    QString m_draftRingNote;
    QString m_draftPairPeerId;
    QString m_draftPairPubkey;
    QString m_draftPairLabel;
    QString m_pairInviteUri;
    QString m_pairInviteQrDataUri;
    QString m_lastPairSas;
    QString m_lastPairedPeerId;
    QVariantMap m_peerGrants;
    QString m_peerGrantsPeerId;

    QString m_selectedInputEdge = QStringLiteral("right");
    QString m_inputSessionMode;
    QVariantList m_inputTopologyDevices;
    QString m_inputEmergencyHotkey = QStringLiteral("Ctrl+Alt+Shift+Escape");
    QProcess *m_inputProc = nullptr;

    QString m_browserDir;
    QVariantList m_browserEntries;

    bool m_confirmationPending = false;
    QString m_confirmationAction;
    QString m_confirmationTargetId;
    QString m_confirmationPeer;
    QString m_confirmationTrust;
    QString m_confirmationDetail;
    QString m_confirmationFileName;
    bool m_confirmationOpenUri = false;

    QString m_lastError;
    QString m_lastStatus;
    QVariantList m_clipboardHistory;
    QString m_clipboardSearchQuery;
    QString m_clipboardKindFilter = QStringLiteral("all");
    QVariantList m_capabilityRegistry;
    QVariantMap m_capabilitySummary;
    qint64 m_lastSnapshotEpochMs = 0;
    QElapsedTimer m_snapshotClock;
    bool m_snapshotStale = false;
    int m_processesSpawnedTotal = 0;
    QProcess *m_watchProc = nullptr;
    QByteArray m_watchBuffer;
};

#endif
