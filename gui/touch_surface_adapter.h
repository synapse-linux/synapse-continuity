// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_TOUCH_SURFACE_ADAPTER_H
#define SYNAPSE_CONTINUITY_TOUCH_SURFACE_ADAPTER_H

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

// Owned typed Qt6 bridge for the Synapse Continuity Touch Auxiliary Surface (TD0/TD1/TD2a/TD2b).
// Enforces the Synapse boundary:
//   authoritative C17 core (synapse-continuity) -> versioned JSON -> this typed Qt bridge -> presentation-only QML.
// QML never parses transport, constructs argv, discovers binaries, or performs direct system mutations.
class SynapseTouchSurfaceAdapter : public QObject {
    Q_OBJECT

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

    // TD2a local companion dashboard state
    Q_PROPERTY(QString selectedMode READ selectedMode WRITE setSelectedMode NOTIFY modeChanged)
    Q_PROPERTY(QString activeProfileId READ activeProfileId NOTIFY dashboardChanged)
    Q_PROPERTY(QString activeProfileTitle READ activeProfileTitle NOTIFY dashboardChanged)
    Q_PROPERTY(QString resolveReason READ resolveReason NOTIFY dashboardChanged)
    Q_PROPERTY(bool manualPin READ manualPin NOTIFY dashboardChanged)
    Q_PROPERTY(int gridColumns READ gridColumns NOTIFY dashboardChanged)
    Q_PROPERTY(int gridRows READ gridRows NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantList profiles READ profiles NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantList activeWidgets READ activeWidgets NOTIFY dashboardChanged)

    // TD2b authenticated remote Synapse fleet state
    Q_PROPERTY(QVariantList remotePeers READ remotePeers NOTIFY fleetChanged)
    Q_PROPERTY(QVariantList pendingTransfers READ pendingTransfers NOTIFY fleetChanged)
    Q_PROPERTY(int verifiedPeerCount READ verifiedPeerCount NOTIFY fleetChanged)
    Q_PROPERTY(int pendingTransferCount READ pendingTransferCount NOTIFY fleetChanged)

    // Diagnostics (bounded, never raw transport dumps)
    Q_PROPERTY(QString lastError READ lastError NOTIFY errorChanged)

public:
    explicit SynapseTouchSurfaceAdapter(const QString &backendBinary,
                                        const QString &stateDir = QString(),
                                        QObject *parent = nullptr);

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

    QString activeProfileId() const { return m_activeProfileId; }
    QString activeProfileTitle() const { return m_activeProfileTitle; }
    QString resolveReason() const { return m_resolveReason; }
    bool manualPin() const { return m_manualPin; }
    int gridColumns() const { return m_gridColumns; }
    int gridRows() const { return m_gridRows; }
    QVariantList profiles() const { return m_profiles; }
    QVariantList activeWidgets() const { return m_activeWidgets; }

    QVariantList remotePeers() const { return m_remotePeers; }
    QVariantList pendingTransfers() const { return m_pendingTransfers; }
    int verifiedPeerCount() const { return m_verifiedPeerCount; }
    int pendingTransferCount() const { return m_pendingTransfers.size(); }

    QString lastError() const { return m_lastError; }

    Q_INVOKABLE bool refresh();
    Q_INVOKABLE bool setPowerState(const QString &state, int brightness = -1);
    Q_INVOKABLE bool touchWake();
    Q_INVOKABLE bool requestInputLease(bool enablePointer, bool enableKeyboard, int ttlSeconds);
    Q_INVOKABLE bool revokeInputLease();
    Q_INVOKABLE bool activateDashboard(const QString &profileId);
    Q_INVOKABLE bool setAutoDashboard();
    Q_INVOKABLE bool resolveForContext(const QString &processName, const QString &windowTitle);

signals:
    void stateChanged();
    void modeChanged();
    void dashboardChanged();
    void fleetChanged();
    void errorChanged();

private:
    bool runBackendJson(const QStringList &args, QVariantMap *outObj);
    void applyDisplayStatus(const QVariantMap &doc);
    bool refreshDashboards(const QString &processName, const QString &windowTitle);
    bool loadActiveProfileWidgets(const QString &profileId);
    bool refreshFleet();
    void setError(const QString &err);

    QString m_backendBinary;
    QString m_stateDir;
    QString m_lastProcess;
    QString m_lastWindowTitle;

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
    QString m_activeProfileId;
    QString m_activeProfileTitle;
    QString m_resolveReason;
    bool m_manualPin = false;
    int m_gridColumns = 6;
    int m_gridRows = 4;
    QVariantList m_profiles;
    QVariantList m_activeWidgets;

    QVariantList m_remotePeers;
    QVariantList m_pendingTransfers;
    int m_verifiedPeerCount = 0;

    QString m_lastError;
};

#endif
