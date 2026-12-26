// SPDX-License-Identifier: MIT
#include "touch_surface_adapter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>

namespace {

constexpr int kBackendTimeoutMs = 5000;
constexpr qint64 kMaxJsonBytes = 256 * 1024;

bool isValidPowerState(const QString &s) {
    return s == QLatin1String("active") || s == QLatin1String("dimmed") ||
           s == QLatin1String("blank") || s == QLatin1String("sleep");
}

bool isValidSlug(const QString &s) {
    if (s.isEmpty() || s.size() > 64) return false;
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        const bool ok = (c >= QLatin1Char('a') && c <= QLatin1Char('z')) ||
                        (c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
                        c == QLatin1Char('-') || c == QLatin1Char('_') || c == QLatin1Char('.');
        if (!ok) return false;
        if (c == QLatin1Char('.') && i > 0 && s.at(i - 1) == QLatin1Char('.')) return false;
    }
    return true;
}

} // namespace

SynapseTouchSurfaceAdapter::SynapseTouchSurfaceAdapter(const QString &backendBinary,
                                                       const QString &stateDir,
                                                       QObject *parent)
    : QObject(parent), m_backendBinary(backendBinary), m_stateDir(stateDir) {}

void SynapseTouchSurfaceAdapter::setError(const QString &err) {
    if (m_lastError != err) {
        m_lastError = err;
        emit errorChanged();
    }
}

void SynapseTouchSurfaceAdapter::setSelectedMode(const QString &mode) {
    if (mode != QLatin1String("host") && mode != QLatin1String("fleet")) return;
    if (m_selectedMode != mode) {
        m_selectedMode = mode;
        emit modeChanged();
    }
}

bool SynapseTouchSurfaceAdapter::runBackendJson(const QStringList &args, QVariantMap *outObj) {
    if (!outObj) return false;
    outObj->clear();

    QFileInfo binInfo(m_backendBinary);
    if (!binInfo.isAbsolute() || !binInfo.isFile() || !binInfo.isExecutable()) {
        setError(QStringLiteral("backend-binary-unavailable"));
        return false;
    }

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    if (!m_stateDir.isEmpty()) {
        env.insert(QStringLiteral("SYNAPSE_CONTINUITY_STATE_DIR"), m_stateDir);
    }
    proc.setProcessEnvironment(env);
    proc.start(m_backendBinary, args, QIODevice::ReadOnly);
    if (!proc.waitForStarted(kBackendTimeoutMs) || !proc.waitForFinished(kBackendTimeoutMs)) {
        proc.kill();
        proc.waitForFinished(1000);
        setError(QStringLiteral("backend-timeout"));
        return false;
    }

    const QByteArray raw = proc.readAllStandardOutput();
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        setError(QStringLiteral("backend-rejected"));
        return false;
    }
    if (raw.size() <= 0 || raw.size() > kMaxJsonBytes) {
        setError(QStringLiteral("backend-response-bounds"));
        return false;
    }

    QJsonParseError jerr;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &jerr);
    if (jerr.error != QJsonParseError::NoError || !doc.isObject()) {
        setError(QStringLiteral("backend-invalid-json"));
        return false;
    }

    *outObj = doc.object().toVariantMap();
    setError(QString());
    return true;
}

void SynapseTouchSurfaceAdapter::applyDisplayStatus(const QVariantMap &doc) {
    if (doc.value(QStringLiteral("schema")).toString() !=
        QLatin1String("synapse.continuity.touch-display/v1")) {
        return;
    }
    m_configured = doc.value(QStringLiteral("configured")).toBool();
    const QVariantMap disp = doc.value(QStringLiteral("display")).toMap();
    m_displayId = disp.value(QStringLiteral("id")).toString();
    m_displayLabel = disp.value(QStringLiteral("label")).toString();

    const QVariantMap pwr = doc.value(QStringLiteral("power")).toMap();
    m_powerState = pwr.value(QStringLiteral("state"), QStringLiteral("active")).toString();
    m_brightness = pwr.value(QStringLiteral("brightness"), 80).toInt();
    m_wakeOnTouch = pwr.value(QStringLiteral("wakeOnTouch"), true).toBool();

    const QVariantMap inp = doc.value(QStringLiteral("inputPolicy")).toMap();
    m_touchEnabled = inp.value(QStringLiteral("touchEnabled"), true).toBool();
    m_pointerEnabled = inp.value(QStringLiteral("pointerEnabled"), false).toBool();
    m_keyboardEnabled = inp.value(QStringLiteral("keyboardEnabled"), false).toBool();
    m_leaseExpiresAt = inp.value(QStringLiteral("leaseExpiresAt"), 0).toLongLong();

    emit stateChanged();
}

bool SynapseTouchSurfaceAdapter::loadActiveProfileWidgets(const QString &profileId) {
    m_activeWidgets.clear();
    m_activeProfileTitle.clear();
    m_gridColumns = 6;
    m_gridRows = 4;

    if (profileId.isEmpty() || !isValidSlug(profileId) || m_stateDir.isEmpty()) {
        return true;
    }

    const QString path = QDir(m_stateDir).filePath(
        QStringLiteral("dashboards/%1.json").arg(profileId));
    QFile f(path);
    if (!f.exists() || f.size() <= 0 || f.size() > 65536 || !f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return false;

    const QJsonObject root = doc.object();
    m_activeProfileTitle = root.value(QStringLiteral("title")).toString();
    const QJsonObject grid = root.value(QStringLiteral("grid")).toObject();
    m_gridColumns = qBound(1, grid.value(QStringLiteral("columns")).toInt(6), 12);
    m_gridRows = qBound(1, grid.value(QStringLiteral("rows")).toInt(4), 8);

    const QJsonArray widgets = root.value(QStringLiteral("widgets")).toArray();
    for (const QJsonValue &v : widgets) {
        if (!v.isObject()) continue;
        const QJsonObject w = v.toObject();
        QVariantMap item;
        item.insert(QStringLiteral("id"), w.value(QStringLiteral("id")).toString());
        item.insert(QStringLiteral("kind"), w.value(QStringLiteral("kind")).toString());
        item.insert(QStringLiteral("title"), w.value(QStringLiteral("title")).toString());
        item.insert(QStringLiteral("col"), w.value(QStringLiteral("col")).toInt());
        item.insert(QStringLiteral("row"), w.value(QStringLiteral("row")).toInt());
        item.insert(QStringLiteral("colSpan"), w.value(QStringLiteral("colSpan")).toInt(1));
        item.insert(QStringLiteral("rowSpan"), w.value(QStringLiteral("rowSpan")).toInt(1));
        item.insert(QStringLiteral("sourceId"), w.value(QStringLiteral("sourceId")).toString());
        item.insert(QStringLiteral("items"), w.value(QStringLiteral("items")).toArray().toVariantList());
        m_activeWidgets.append(item);
    }
    return true;
}

bool SynapseTouchSurfaceAdapter::refreshDashboards(const QString &processName,
                                                   const QString &windowTitle) {
    QVariantMap catDoc;
    if (!runBackendJson({QStringLiteral("display"), QStringLiteral("dashboard"),
                         QStringLiteral("list"), QStringLiteral("--format"), QStringLiteral("json")},
                        &catDoc)) {
        return false;
    }
    m_manualPin = catDoc.value(QStringLiteral("manualPin")).toBool();
    m_profiles = catDoc.value(QStringLiteral("profiles")).toList();

    QStringList resolveArgs = {QStringLiteral("display"), QStringLiteral("dashboard"),
                               QStringLiteral("resolve"), QStringLiteral("--format"),
                               QStringLiteral("json")};
    if (!processName.isEmpty()) {
        resolveArgs << QStringLiteral("--process") << processName;
    }
    if (!windowTitle.isEmpty()) {
        resolveArgs << QStringLiteral("--title") << windowTitle;
    }
    QVariantMap resDoc;
    if (!runBackendJson(resolveArgs, &resDoc)) {
        return false;
    }
    m_resolveReason = resDoc.value(QStringLiteral("reason")).toString();
    const bool matched = resDoc.value(QStringLiteral("matched")).toBool();
    m_activeProfileId = matched ? resDoc.value(QStringLiteral("profileId")).toString() : QString();
    loadActiveProfileWidgets(m_activeProfileId);

    emit dashboardChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::refreshFleet() {
    m_remotePeers.clear();
    m_pendingTransfers.clear();
    m_verifiedPeerCount = 0;

    QVariantMap peersDoc;
    if (runBackendJson({QStringLiteral("peers"), QStringLiteral("status"),
                        QStringLiteral("--format"), QStringLiteral("json")},
                       &peersDoc)) {
        const QVariantList list = peersDoc.value(QStringLiteral("reports")).toList();
        for (const QVariant &v : list) {
            const QVariantMap p = v.toMap();
            m_remotePeers.append(p);
            if (p.value(QStringLiteral("originProven")).toBool() &&
                p.value(QStringLiteral("trust")).toString() == QLatin1String("verified")) {
                m_verifiedPeerCount++;
            }
        }
    }

    QVariantMap trxDoc;
    if (runBackendJson({QStringLiteral("transfer"), QStringLiteral("pending"),
                        QStringLiteral("--format"), QStringLiteral("json")},
                       &trxDoc)) {
        m_pendingTransfers = trxDoc.value(QStringLiteral("transfers")).toList();
    }

    emit fleetChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::refresh() {
    QVariantMap statusDoc;
    if (!runBackendJson({QStringLiteral("display"), QStringLiteral("status"),
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &statusDoc)) {
        return false;
    }
    applyDisplayStatus(statusDoc);
    refreshDashboards(m_lastProcess, m_lastWindowTitle);
    refreshFleet();
    return true;
}

bool SynapseTouchSurfaceAdapter::setPowerState(const QString &state, int brightness) {
    if (!isValidPowerState(state)) {
        setError(QStringLiteral("invalid-power-state"));
        return false;
    }
    QStringList args = {QStringLiteral("display"), QStringLiteral("power"),
                        QStringLiteral("--state"), state,
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (brightness >= 0 && brightness <= 100) {
        args << QStringLiteral("--brightness") << QString::number(brightness);
    }
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    applyDisplayStatus(doc);
    return true;
}

bool SynapseTouchSurfaceAdapter::touchWake() {
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("display"), QStringLiteral("touch-wake"),
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &doc)) {
        return false;
    }
    applyDisplayStatus(doc);
    return true;
}

bool SynapseTouchSurfaceAdapter::requestInputLease(bool enablePointer, bool enableKeyboard,
                                                   int ttlSeconds) {
    if ((!enablePointer && !enableKeyboard) || ttlSeconds < 15 || ttlSeconds > 3600) {
        setError(QStringLiteral("invalid-lease-request"));
        return false;
    }
    QStringList args = {QStringLiteral("display"), QStringLiteral("grant-input"),
                        QStringLiteral("--ttl"), QString::number(ttlSeconds),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (enablePointer) args << QStringLiteral("--pointer");
    if (enableKeyboard) args << QStringLiteral("--keyboard");

    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    applyDisplayStatus(doc);
    return true;
}

bool SynapseTouchSurfaceAdapter::revokeInputLease() {
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("display"), QStringLiteral("revoke-input"),
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &doc)) {
        return false;
    }
    applyDisplayStatus(doc);
    return true;
}

bool SynapseTouchSurfaceAdapter::activateDashboard(const QString &profileId) {
    if (!isValidSlug(profileId)) {
        setError(QStringLiteral("invalid-profile-id"));
        return false;
    }
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("display"), QStringLiteral("dashboard"),
                         QStringLiteral("activate"), QStringLiteral("--id"), profileId,
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &doc)) {
        return false;
    }
    return refreshDashboards(m_lastProcess, m_lastWindowTitle);
}

bool SynapseTouchSurfaceAdapter::setAutoDashboard() {
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("display"), QStringLiteral("dashboard"),
                         QStringLiteral("activate"), QStringLiteral("--auto"),
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &doc)) {
        return false;
    }
    return refreshDashboards(m_lastProcess, m_lastWindowTitle);
}

bool SynapseTouchSurfaceAdapter::resolveForContext(const QString &processName,
                                                   const QString &windowTitle) {
    m_lastProcess = processName;
    m_lastWindowTitle = windowTitle;
    return refreshDashboards(m_lastProcess, m_lastWindowTitle);
}
