// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_TOUCH_SURFACE_ADAPTER_H
#define SYNAPSE_CONTINUITY_TOUCH_SURFACE_ADAPTER_H

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

// Owned typed Qt6 bridge for Synapse Continuity graphical surfaces:
// - Auxiliary Touch Display (TD0/TD1/TD2a/TD2b, surface "window")
// - Desktop & Shell Continuity Panel (Quick Share / Media / Handoff / Ring, surface "shell-panel")
// Enforces the Synapse boundary:
//   authoritative C17 core (synapse-continuity) -> versioned JSON -> this typed Qt bridge -> presentation-only QML.
// QML never parses transport, constructs argv, discovers binaries, or performs direct system mutations.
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

    // TD2b & Multi-node Peer / Trust / Quick Share / Inbox state
    Q_PROPERTY(QString localPeerId READ localPeerId NOTIFY fleetChanged)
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

    // Opt-in Peer Attention Ring (find-ring/v1)
    Q_PROPERTY(bool ringArmed READ ringArmed NOTIFY suiteChanged)
    Q_PROPERTY(bool ringRequireVerified READ ringRequireVerified NOTIFY suiteChanged)
    Q_PROPERTY(qint64 ringExpiresAt READ ringExpiresAt NOTIFY suiteChanged)
    Q_PROPERTY(QVariantList ringEvents READ ringEvents NOTIFY suiteChanged)
    Q_PROPERTY(int ringEventCount READ ringEventCount NOTIFY suiteChanged)

    // Operational selection & drafts owned by C++ bridge (preserved across hide/reload/theme/locale)
    Q_PROPERTY(QString selectedPeerId READ selectedPeerId WRITE setSelectedPeerId NOTIFY selectionChanged)
    Q_PROPERTY(bool cryptoRequired READ cryptoRequired WRITE setCryptoRequired NOTIFY selectionChanged)
    Q_PROPERTY(QString draftFilePath READ draftFilePath WRITE setDraftFilePath NOTIFY draftsChanged)
    Q_PROPERTY(QString draftSavePath READ draftSavePath WRITE setDraftSavePath NOTIFY draftsChanged)
    Q_PROPERTY(QString draftHandoffAppId READ draftHandoffAppId WRITE setDraftHandoffAppId NOTIFY draftsChanged)
    Q_PROPERTY(QString draftHandoffUri READ draftHandoffUri WRITE setDraftHandoffUri NOTIFY draftsChanged)
    Q_PROPERTY(QString draftHandoffTitle READ draftHandoffTitle WRITE setDraftHandoffTitle NOTIFY draftsChanged)
    Q_PROPERTY(QString draftRingNote READ draftRingNote WRITE setDraftRingNote NOTIFY draftsChanged)

    // Two-step explicit operator consent latch (blocks hide/unload while pending)
    Q_PROPERTY(bool confirmationPending READ confirmationPending NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationAction READ confirmationAction NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationTargetId READ confirmationTargetId NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationPeer READ confirmationPeer NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationTrust READ confirmationTrust NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationDetail READ confirmationDetail NOTIFY confirmationChanged)

    // Diagnostics (bounded machine codes, never raw transport dumps)
    Q_PROPERTY(QString lastError READ lastError NOTIFY errorChanged)
    Q_PROPERTY(QString lastStatus READ lastStatus NOTIFY statusChanged)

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

    bool ringArmed() const { return m_ringArmed; }
    bool ringRequireVerified() const { return m_ringRequireVerified; }
    qint64 ringExpiresAt() const { return m_ringExpiresAt; }
    QVariantList ringEvents() const { return m_ringEvents; }
    int ringEventCount() const { return m_ringEvents.size(); }

    QString selectedPeerId() const { return m_selectedPeerId; }
    void setSelectedPeerId(const QString &peerId);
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
    QString draftRingNote() const { return m_draftRingNote; }
    void setDraftRingNote(const QString &note);

    bool confirmationPending() const { return m_confirmationPending; }
    QString confirmationAction() const { return m_confirmationAction; }
    QString confirmationTargetId() const { return m_confirmationTargetId; }
    QString confirmationPeer() const { return m_confirmationPeer; }
    QString confirmationTrust() const { return m_confirmationTrust; }
    QString confirmationDetail() const { return m_confirmationDetail; }

    QString lastError() const { return m_lastError; }
    QString lastStatus() const { return m_lastStatus; }

    // Plugin lifecycle boundaries
    Q_INVOKABLE bool requestHide() const { return !m_confirmationPending; }
    Q_INVOKABLE bool requestUnload() const { return !m_confirmationPending; }

    // Refresh & TD0/TD2a display operations
    Q_INVOKABLE bool refresh();
    Q_INVOKABLE bool refreshSuite();
    Q_INVOKABLE bool setPowerState(const QString &state, int brightness = -1);
    Q_INVOKABLE bool touchWake();
    Q_INVOKABLE bool requestInputLease(bool enablePointer, bool enableKeyboard, int ttlSeconds);
    Q_INVOKABLE bool revokeInputLease();
    Q_INVOKABLE bool activateDashboard(const QString &profileId);
    Q_INVOKABLE bool setAutoDashboard();
    Q_INVOKABLE bool resolveForContext(const QString &processName, const QString &windowTitle);

    // Quick Share (Clipboard & SHA-256 File Transfer)
    Q_INVOKABLE bool sendClipboardToPeer(const QString &peerId, bool requireCrypto = true);
    Q_INVOKABLE bool sendClipboardToEndpoint(const QString &host, int port, bool requireCrypto = true);
    Q_INVOKABLE bool sendFileToPeer(const QString &peerId, const QString &filePath,
                                    bool requireCrypto = true);
    Q_INVOKABLE bool sendFileToEndpoint(const QString &host, int port, const QString &filePath,
                                        bool requireCrypto = true);

    // Two-step consented actions (never bypasses [y/N] operator confirmation)
    Q_INVOKABLE bool stageTransferAccept(const QString &transferId);
    Q_INVOKABLE bool stageTransferSave(const QString &transferId, const QString &destinationPath);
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
    void selectionChanged();
    void draftsChanged();
    void confirmationChanged();
    void errorChanged();
    void statusChanged();

private:
    bool runBackendJson(const QStringList &args, QVariantMap *outObj,
                        const QByteArray &stdinBytes = QByteArray());
    void applyDisplayStatus(const QVariantMap &doc);
    bool refreshDashboards(const QString &processName, const QString &windowTitle);
    bool loadActiveProfileWidgets(const QString &profileId);
    bool refreshFleet();
    void stageConfirmation(const QString &action, const QString &targetId,
                           const QString &peer, const QString &trust,
                           const QString &detail, bool openUri = false);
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

    QString m_selectedMode = QStringLiteral("host");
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
    QVariantList m_discoveredPeers;
    QVariantList m_trustedPeers;
    QVariantList m_remotePeers;
    QVariantList m_pendingTransfers;
    QVariantList m_inboxMessages;
    int m_verifiedPeerCount = 0;

    QVariantList m_localMediaPlayers;
    QVariantList m_peerMediaReports;
    QVariantList m_handoffOffers;

    bool m_ringArmed = false;
    bool m_ringRequireVerified = true;
    qint64 m_ringExpiresAt = 0;
    QVariantList m_ringEvents;

    QString m_selectedPeerId;
    bool m_cryptoRequired = true;
    QString m_draftFilePath;
    QString m_draftSavePath;
    QString m_draftHandoffAppId = QStringLiteral("org.synapse.files");
    QString m_draftHandoffUri;
    QString m_draftHandoffTitle;
    QString m_draftRingNote;

    bool m_confirmationPending = false;
    QString m_confirmationAction;
    QString m_confirmationTargetId;
    QString m_confirmationPeer;
    QString m_confirmationTrust;
    QString m_confirmationDetail;
    bool m_confirmationOpenUri = false;

    QString m_lastError;
    QString m_lastStatus;
};

#endif
