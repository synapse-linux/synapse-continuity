// SPDX-License-Identifier: MIT
#include "touch_surface_adapter.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>

namespace {

constexpr int kBackendTimeoutMs = 5000;
constexpr qint64 kMaxJsonBytes = 1024 * 1024;
constexpr qint64 kMaxTransferBytes = 8 * 1024 * 1024;

bool isValidPowerState(const QString &s) {
    return s == QLatin1String("active") || s == QLatin1String("dimmed") ||
           s == QLatin1String("blank") || s == QLatin1String("sleep");
}

bool isValidMode(const QString &s) {
    return s == QLatin1String("host") || s == QLatin1String("fleet") ||
           s == QLatin1String("suite");
}

bool isValidSuiteTab(const QString &s) {
    return s == QLatin1String("share") || s == QLatin1String("input") ||
           s == QLatin1String("media") || s == QLatin1String("handoff") ||
           s == QLatin1String("ring") || s == QLatin1String("devices");
}

bool isValidInputEdge(const QString &s) {
    return s == QLatin1String("left") || s == QLatin1String("right") ||
           s == QLatin1String("top") || s == QLatin1String("bottom");
}

bool isValidHexPubkey(const QString &s) {
    static const QRegularExpression re(QStringLiteral("^[0-9A-Fa-f]{64}$"));
    return re.match(s.trimmed()).hasMatch();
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

bool isValidPeerId(const QString &s) {
    static const QRegularExpression re(QStringLiteral("^peer-[a-z0-9-]{4,58}$"));
    return re.match(s).hasMatch();
}

bool isValidToken(const QString &s, const QString &prefix) {
    if (!s.startsWith(prefix) || s.size() > 64) return false;
    static const QRegularExpression re(QStringLiteral("^[a-z]+-[0-9]+-[a-f0-9]{4,16}$"));
    return re.match(s).hasMatch();
}

bool isValidPlayerId(const QString &s) {
    static const QRegularExpression re(QStringLiteral("^player-[0-9a-f]{16}$"));
    return re.match(s).hasMatch();
}

bool isValidMediaAction(const QString &s) {
    return s == QLatin1String("play") || s == QLatin1String("pause") ||
           s == QLatin1String("play-pause") || s == QLatin1String("stop") ||
           s == QLatin1String("next") || s == QLatin1String("previous");
}

bool isValidHostLiteral(const QString &host, int port) {
    if (host.isEmpty() || host.size() > 128 || port < 1 || port > 65535) return false;
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9.:_-]+$"));
    return re.match(host).hasMatch();
}

bool isValidAppId(const QString &appId) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9._-]{3,128}$"));
    return re.match(appId).hasMatch();
}

bool isAllowedHandoffUri(const QString &uriText) {
    if (uriText.isEmpty() || uriText.size() > 1024) return false;
    for (const QChar c : uriText) {
        if (c.unicode() < 0x20 || c.unicode() == 0x7f) return false;
    }
    const QUrl url(uriText, QUrl::StrictMode);
    if (!url.isValid()) return false;
    const QString scheme = url.scheme().toLower();
    return (scheme == QLatin1String("https") || scheme == QLatin1String("http") ||
            scheme == QLatin1String("synapse")) &&
           !url.host().isEmpty();
}

bool isSafeBoundedText(const QString &text, int maxLen) {
    if (text.size() > maxLen) return false;
    for (const QChar c : text) {
        if (c.unicode() < 0x20 || c.unicode() == 0x7f) return false;
    }
    return true;
}

bool isAbsoluteCleanPath(const QString &path) {
    if (path.isEmpty() || path.size() > 2048 || !QDir::isAbsolutePath(path)) {
        return false;
    }
    for (const QChar c : path) {
        if (c.unicode() < 0x20 || c == QChar::Null) return false;
    }
    return true;
}

QString sanitizeFileName(const QString &raw, const QString &fallback) {
    QString base = QFileInfo(raw).fileName().trimmed();
    base.replace(QLatin1Char('/'), QLatin1Char('_'));
    base.replace(QLatin1Char('\\'), QLatin1Char('_'));
    if (base.isEmpty() || base == QLatin1String(".") || base == QLatin1String("..")) {
        return fallback;
    }
    return base;
}

} // namespace

SynapseTouchSurfaceAdapter::SynapseTouchSurfaceAdapter(const QString &backendBinary,
                                                       const QString &stateDir,
                                                       QObject *parent)
    : QObject(parent), m_backendBinary(backendBinary), m_stateDir(stateDir) {
    m_browserDir = QDir::homePath();
}

void SynapseTouchSurfaceAdapter::setError(const QString &err) {
    if (m_lastError != err) {
        m_lastError = err;
        emit errorChanged();
    }
}

void SynapseTouchSurfaceAdapter::setStatus(const QString &status) {
    if (m_lastStatus != status) {
        m_lastStatus = status;
        emit statusChanged();
    }
}

void SynapseTouchSurfaceAdapter::clearFeedback() {
    setError(QString());
    setStatus(QString());
}

QString SynapseTouchSurfaceAdapter::formatBytes(qint64 bytes) const {
    if (bytes < 0) return QStringLiteral("0 B");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) {
        return QStringLiteral("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 1));
    }
    return QStringLiteral("%1 MB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 2));
}

QString SynapseTouchSurfaceAdapter::fileIconKind(const QString &fileName, const QString &mime,
                                                 bool isDir) const {
    if (isDir) return QStringLiteral("folder");
    const QString name = fileName.trimmed().toLower();
    const QString m = mime.trimmed().toLower();
    if (name.isEmpty()) {
        if (m.startsWith(QLatin1String("image/"))) return QStringLiteral("file-image");
        if (m.startsWith(QLatin1String("audio/")) || m.startsWith(QLatin1String("video/"))) {
            return QStringLiteral("file-media");
        }
        return QStringLiteral("clipboard");
    }
    const QString ext = QFileInfo(name).suffix();
    if (ext == QLatin1String("pdf") || m == QLatin1String("application/pdf")) {
        return QStringLiteral("file-pdf");
    }
    if (m.startsWith(QLatin1String("image/")) ||
        QStringList{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                    QStringLiteral("webp"), QStringLiteral("svg"), QStringLiteral("gif"),
                    QStringLiteral("bmp"), QStringLiteral("avif")}.contains(ext)) {
        return QStringLiteral("file-image");
    }
    if (m.startsWith(QLatin1String("audio/")) || m.startsWith(QLatin1String("video/")) ||
        QStringList{QStringLiteral("mp3"), QStringLiteral("flac"), QStringLiteral("wav"),
                    QStringLiteral("ogg"), QStringLiteral("opus"), QStringLiteral("mp4"),
                    QStringLiteral("mkv"), QStringLiteral("webm"), QStringLiteral("mov")}.contains(ext)) {
        return QStringLiteral("file-media");
    }
    if (QStringList{QStringLiteral("zip"), QStringLiteral("tar"), QStringLiteral("gz"),
                    QStringLiteral("zst"), QStringLiteral("xz"), QStringLiteral("bz2"),
                    QStringLiteral("7z"), QStringLiteral("rar"), QStringLiteral("pkg")}.contains(ext) ||
        m.contains(QLatin1String("zip")) || m.contains(QLatin1String("tar")) ||
        m.contains(QLatin1String("compressed"))) {
        return QStringLiteral("file-archive");
    }
    if (QStringList{QStringLiteral("c"), QStringLiteral("h"), QStringLiteral("cpp"),
                    QStringLiteral("hpp"), QStringLiteral("py"), QStringLiteral("rs"),
                    QStringLiteral("go"), QStringLiteral("js"), QStringLiteral("ts"),
                    QStringLiteral("qml"), QStringLiteral("json"), QStringLiteral("toml"),
                    QStringLiteral("yaml"), QStringLiteral("yml"), QStringLiteral("sh"),
                    QStringLiteral("lua"), QStringLiteral("html"), QStringLiteral("css")}.contains(ext) ||
        m.contains(QLatin1String("json")) || m.contains(QLatin1String("javascript"))) {
        return QStringLiteral("file-code");
    }
    if (QStringList{QStringLiteral("md"), QStringLiteral("txt"), QStringLiteral("adoc"),
                    QStringLiteral("rst"), QStringLiteral("org"), QStringLiteral("doc"),
                    QStringLiteral("docx"), QStringLiteral("odt"), QStringLiteral("csv")}.contains(ext) ||
        m.startsWith(QLatin1String("text/"))) {
        return QStringLiteral("file-doc");
    }
    return QStringLiteral("file-generic");
}

QString SynapseTouchSurfaceAdapter::peerDisplayName(const QString &peerId) const {
    if (peerId.isEmpty()) return QString();
    for (const QVariant &v : m_trustedPeers) {
        const QVariantMap tp = v.toMap();
        if (tp.value(QStringLiteral("peerId")).toString() == peerId) {
            const QString label = tp.value(QStringLiteral("label")).toString().trimmed();
            if (!label.isEmpty()) return label;
        }
    }
    for (const QVariant &v : m_remotePeers) {
        const QVariantMap rp = v.toMap();
        if (rp.value(QStringLiteral("peer")).toString() == peerId) {
            const QString host = rp.value(QStringLiteral("hostname")).toString().trimmed();
            if (!host.isEmpty()) return host;
        }
    }
    for (const QVariant &v : m_discoveredPeers) {
        const QVariantMap dp = v.toMap();
        if (dp.value(QStringLiteral("id")).toString() == peerId) {
            const QString disp = dp.value(QStringLiteral("display")).toString().trimmed();
            if (!disp.isEmpty()) return disp;
        }
    }
    if (peerId.startsWith(QLatin1String("peer-")) && peerId.size() > 11) {
        return QStringLiteral("Synapse-%1").arg(peerId.right(6));
    }
    return peerId;
}

QString SynapseTouchSurfaceAdapter::defaultSavePathForTransfer(const QString &transferId) const {
    QString dlDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (dlDir.isEmpty() || !QDir(dlDir).exists()) {
        dlDir = QDir::homePath();
    }
    if (dlDir.isEmpty() || !QDir(dlDir).exists()) {
        dlDir = QDir::tempPath();
    }

    QString fname;
    for (const QVariant &v : m_pendingTransfers) {
        const QVariantMap t = v.toMap();
        if (t.value(QStringLiteral("id")).toString() == transferId) {
            fname = t.value(QStringLiteral("fileName")).toString();
            break;
        }
    }
    const QString cleanBase = sanitizeFileName(
        fname, QStringLiteral("ricevuto-%1.txt").arg(transferId.right(8)));
    QString candidate = QDir(dlDir).filePath(cleanBase);
    if (!QFileInfo::exists(candidate)) {
        return candidate;
    }

    const QFileInfo fi(cleanBase);
    const QString stem = fi.completeBaseName().isEmpty() ? cleanBase : fi.completeBaseName();
    const QString ext = fi.suffix().isEmpty() ? QString() : (QLatin1Char('.') + fi.suffix());
    for (int n = 1; n <= 99; ++n) {
        candidate = QDir(dlDir).filePath(QStringLiteral("%1-%2%3").arg(stem).arg(n).arg(ext));
        if (!QFileInfo::exists(candidate)) return candidate;
    }
    return QDir(dlDir).filePath(cleanBase);
}

bool SynapseTouchSurfaceAdapter::browseDirectory(const QString &dirPath) {
    const QString target = dirPath.isEmpty()
        ? (m_browserDir.isEmpty() ? QDir::homePath() : m_browserDir)
        : dirPath;
    QFileInfo dirInfo(target);
    if (!dirInfo.exists() || !dirInfo.isDir() || !dirInfo.isReadable()) {
        setError(QStringLiteral("directory-unreadable"));
        return false;
    }
    QDir dir(dirInfo.canonicalFilePath().isEmpty() ? dirInfo.absoluteFilePath()
                                                   : dirInfo.canonicalFilePath());
    m_browserDir = dir.absolutePath();
    m_browserEntries.clear();

    const QFileInfoList list = dir.entryInfoList(
        QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Readable,
        QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);

    int count = 0;
    for (const QFileInfo &entry : list) {
        if (entry.isSymLink()) continue;
        if (!entry.isDir() && (entry.size() <= 0 || entry.size() > kMaxTransferBytes)) continue;
        QVariantMap item;
        item.insert(QStringLiteral("name"), entry.fileName());
        item.insert(QStringLiteral("path"), entry.absoluteFilePath());
        item.insert(QStringLiteral("isDir"), entry.isDir());
        item.insert(QStringLiteral("iconKind"),
                    fileIconKind(entry.fileName(), QString(), entry.isDir()));
        item.insert(QStringLiteral("sizeText"), entry.isDir() ? QString() : formatBytes(entry.size()));
        m_browserEntries.append(item);
        if (++count >= 200) break;
    }
    emit browserChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::browseParentDirectory() {
    if (m_browserDir.isEmpty()) return browseDirectory(QDir::homePath());
    QDir dir(m_browserDir);
#ifdef Q_OS_WIN
    if (dir.isRoot()) {
        m_browserEntries.clear();
        const QFileInfoList drives = QDir::drives();
        for (const QFileInfo &drv : drives) {
            QVariantMap item;
            item.insert(QStringLiteral("name"), drv.absoluteFilePath());
            item.insert(QStringLiteral("path"), drv.absoluteFilePath());
            item.insert(QStringLiteral("isDir"), true);
            item.insert(QStringLiteral("iconKind"), QStringLiteral("folder"));
            item.insert(QStringLiteral("sizeText"), QString());
            m_browserEntries.append(item);
        }
        emit browserChanged();
        return true;
    }
#endif
    dir.cdUp();
    return browseDirectory(dir.absolutePath());
}

void SynapseTouchSurfaceAdapter::setSelectedMode(const QString &mode) {
    if (!isValidMode(mode)) return;
    if (m_selectedMode != mode) {
        m_selectedMode = mode;
        emit modeChanged();
    }
}

void SynapseTouchSurfaceAdapter::setSelectedSuiteTab(const QString &tab) {
    if (!isValidSuiteTab(tab)) return;
    if (m_selectedSuiteTab != tab) {
        m_selectedSuiteTab = tab;
        emit modeChanged();
    }
}

void SynapseTouchSurfaceAdapter::setSelectedPeerId(const QString &peerId) {
    if (!peerId.isEmpty() && !isValidPeerId(peerId)) {
        setError(QStringLiteral("invalid-peer-id"));
        return;
    }
    if (m_selectedPeerId != peerId) {
        m_selectedPeerId = peerId;
        emit selectionChanged();
    }
}

void SynapseTouchSurfaceAdapter::setCryptoRequired(bool required) {
    if (m_cryptoRequired != required) {
        m_cryptoRequired = required;
        emit selectionChanged();
    }
}

void SynapseTouchSurfaceAdapter::setDraftFilePath(const QString &path) {
    if (m_draftFilePath != path) {
        m_draftFilePath = path;
        emit draftsChanged();
    }
}

void SynapseTouchSurfaceAdapter::setDraftSavePath(const QString &path) {
    if (m_draftSavePath != path) {
        m_draftSavePath = path;
        emit draftsChanged();
    }
}

void SynapseTouchSurfaceAdapter::setDraftHandoffAppId(const QString &appId) {
    if (m_draftHandoffAppId != appId) {
        m_draftHandoffAppId = appId;
        emit draftsChanged();
    }
}

void SynapseTouchSurfaceAdapter::setDraftHandoffUri(const QString &uri) {
    if (m_draftHandoffUri != uri) {
        m_draftHandoffUri = uri;
        emit draftsChanged();
    }
}

void SynapseTouchSurfaceAdapter::setDraftHandoffTitle(const QString &title) {
    if (m_draftHandoffTitle != title) {
        m_draftHandoffTitle = title;
        emit draftsChanged();
    }
}

void SynapseTouchSurfaceAdapter::setDraftRingNote(const QString &note) {
    if (m_draftRingNote != note) {
        m_draftRingNote = note;
        emit draftsChanged();
    }
}

void SynapseTouchSurfaceAdapter::setDraftPairPeerId(const QString &v) {
    if (m_draftPairPeerId != v) {
        m_draftPairPeerId = v;
        emit draftsChanged();
    }
}

void SynapseTouchSurfaceAdapter::setDraftPairPubkey(const QString &v) {
    if (m_draftPairPubkey != v) {
        m_draftPairPubkey = v;
        emit draftsChanged();
    }
}

void SynapseTouchSurfaceAdapter::setDraftPairLabel(const QString &v) {
    if (m_draftPairLabel != v) {
        m_draftPairLabel = v;
        emit draftsChanged();
    }
}

void SynapseTouchSurfaceAdapter::setSelectedInputEdge(const QString &edge) {
    if (!isValidInputEdge(edge)) return;
    if (m_selectedInputEdge != edge) {
        m_selectedInputEdge = edge;
        emit inputChanged();
    }
}

void SynapseTouchSurfaceAdapter::setConfirmationDetail(const QString &detail) {
    if (m_confirmationDetail != detail) {
        m_confirmationDetail = detail;
        emit confirmationChanged();
    }
}

bool SynapseTouchSurfaceAdapter::runBackendJson(const QStringList &args, QVariantMap *outObj,
                                                const QByteArray &stdinBytes,
                                                QByteArray *stderrOut) {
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
    if (!m_socketPath.isEmpty()) {
        env.insert(QStringLiteral("SYNAPSE_CONTINUITY_SOCKET"), m_socketPath);
    }
    if (!m_peerIdOverride.isEmpty()) {
        env.insert(QStringLiteral("SYNAPSE_CONTINUITY_PEER_ID"), m_peerIdOverride);
    }
    proc.setProcessEnvironment(env);
    ++m_processesSpawnedTotal;
    emit telemetryChanged();
    proc.start(m_backendBinary, args,
               stdinBytes.isEmpty() ? QIODevice::ReadOnly : QIODevice::ReadWrite);
    if (!proc.waitForStarted(kBackendTimeoutMs)) {
        setError(QStringLiteral("backend-start-failed"));
        return false;
    }
    if (!stdinBytes.isEmpty()) {
        proc.write(stdinBytes);
        proc.closeWriteChannel();
    }
    if (!proc.waitForFinished(kBackendTimeoutMs)) {
        proc.kill();
        proc.waitForFinished(1000);
        setError(QStringLiteral("backend-timeout"));
        return false;
    }

    const QByteArray raw = proc.readAllStandardOutput();
    const QByteArray errRaw = proc.readAllStandardError();
    if (stderrOut) *stderrOut = errRaw;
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
    const bool wasConfigured = m_configured;
    m_loaded = true;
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

    if (!wasConfigured && m_configured && m_selectedMode == QLatin1String("suite")) {
        m_selectedMode = QStringLiteral("host");
        emit modeChanged();
    }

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

void SynapseTouchSurfaceAdapter::rebuildPeerDevices() {
    m_peerDevices.clear();
    QStringList seenIds;

    const auto findRemote = [this](const QString &pid) -> QVariantMap {
        for (const QVariant &v : m_remotePeers) {
            const QVariantMap rp = v.toMap();
            if (rp.value(QStringLiteral("peer")).toString() == pid) return rp;
        }
        return {};
    };

    const auto findDiscovered = [this](const QString &pid) -> QVariantMap {
        for (const QVariant &v : m_discoveredPeers) {
            const QVariantMap dp = v.toMap();
            if (dp.value(QStringLiteral("id")).toString() == pid) return dp;
        }
        return {};
    };

    const auto enrichDeviceEntry = [](QVariantMap &dev, const QString &name, const QVariantMap &rp) {
        int batt = -1;
        bool ac = false;
        int ramGb = 0;
        if (!rp.isEmpty()) {
            const QVariant bv = rp.value(QStringLiteral("batteryPercent"));
            if (!bv.isNull() && bv.isValid()) batt = bv.toInt();
            ac = rp.value(QStringLiteral("acOnline")).toBool();
            const qint64 memKb = rp.value(QStringLiteral("memTotalKb")).toLongLong();
            if (memKb > 0) ramGb = static_cast<int>((memKb + 524288) / (1024 * 1024));
        }
        const QString lower = name.toLower();
        const QString osLower = rp.value(QStringLiteral("os")).toString().toLower();
        QString osIcon = QStringLiteral("os-linux");
        if (osLower.contains(QLatin1String("windows")) || lower.contains(QLatin1String("windows")) ||
            lower.contains(QLatin1String("win11")) || lower.contains(QLatin1String("win10"))) {
            osIcon = QStringLiteral("os-windows");
        } else if (osLower.contains(QLatin1String("macos")) || osLower.contains(QLatin1String("darwin")) ||
                   lower.contains(QLatin1String("macbook")) || lower.contains(QLatin1String("macos")) ||
                   lower.contains(QLatin1String("imac"))) {
            osIcon = QStringLiteral("os-macos");
        }
        const bool explicitDesktop = lower.contains(QLatin1String("desktop")) ||
                                     lower.contains(QLatin1String("workstation")) ||
                                     lower.contains(QLatin1String("tower")) ||
                                     lower.contains(QLatin1String("server")) ||
                                     lower.contains(QLatin1String("imac"));
        const bool isLaptop = !explicitDesktop &&
                              ((batt >= 0) || lower.contains(QLatin1String("z13")) ||
                               lower.contains(QLatin1String("laptop")) ||
                               lower.contains(QLatin1String("book")) ||
                               lower.contains(QLatin1String("flow")) ||
                               lower.contains(QLatin1String("portatile")));
        dev.insert(QStringLiteral("deviceIcon"),
                   isLaptop ? QStringLiteral("device-laptop") : QStringLiteral("device-desktop"));
        dev.insert(QStringLiteral("osIcon"), osIcon);
        dev.insert(QStringLiteral("batteryPercent"), isLaptop ? batt : -1);
        dev.insert(QStringLiteral("acOnline"), ac);
        dev.insert(QStringLiteral("ramGb"), ramGb);
    };

    for (const QVariant &v : m_trustedPeers) {
        const QVariantMap tp = v.toMap();
        if (tp.value(QStringLiteral("status")).toString() != QLatin1String("trusted")) continue;
        const QString pid = tp.value(QStringLiteral("peerId")).toString();
        if (!isValidPeerId(pid) || seenIds.contains(pid)) continue;
        seenIds.append(pid);

        const QVariantMap rp = findRemote(pid);
        const QVariantMap dp = findDiscovered(pid);
        const QString dname = peerDisplayName(pid);
        QString subtitle;
        if (!rp.isEmpty()) {
            subtitle = QStringLiteral("%1 %2")
                           .arg(rp.value(QStringLiteral("os")).toString(),
                                rp.value(QStringLiteral("arch")).toString())
                           .trimmed();
        } else if (!dp.isEmpty()) {
            subtitle = dp.value(QStringLiteral("address")).toString();
        }

        QVariantMap dev;
        dev.insert(QStringLiteral("peerId"), pid);
        dev.insert(QStringLiteral("name"), dname);
        dev.insert(QStringLiteral("subtitle"), subtitle);
        dev.insert(QStringLiteral("verified"), true);
        dev.insert(QStringLiteral("fingerprint"), tp.value(QStringLiteral("fingerprint")).toString());
        enrichDeviceEntry(dev, dname, rp);
        m_peerDevices.append(dev);
    }

    for (const QVariant &v : m_remotePeers) {
        const QVariantMap rp = v.toMap();
        const QString pid = rp.value(QStringLiteral("peer")).toString();
        if (!isValidPeerId(pid) || seenIds.contains(pid)) continue;
        seenIds.append(pid);

        const QString dname = peerDisplayName(pid);
        QVariantMap dev;
        dev.insert(QStringLiteral("peerId"), pid);
        dev.insert(QStringLiteral("name"), dname);
        dev.insert(QStringLiteral("subtitle"),
                   QStringLiteral("%1 %2")
                       .arg(rp.value(QStringLiteral("os")).toString(),
                            rp.value(QStringLiteral("arch")).toString())
                       .trimmed());
        dev.insert(QStringLiteral("verified"),
                   rp.value(QStringLiteral("originProven")).toBool() &&
                   rp.value(QStringLiteral("trust")).toString() == QLatin1String("verified"));
        enrichDeviceEntry(dev, dname, rp);
        m_peerDevices.append(dev);
    }

    for (const QVariant &v : m_discoveredPeers) {
        const QVariantMap dp = v.toMap();
        const QString pid = dp.value(QStringLiteral("id")).toString();
        if (!isValidPeerId(pid) || seenIds.contains(pid)) continue;
        seenIds.append(pid);

        const QString dname = peerDisplayName(pid);
        QVariantMap dev;
        dev.insert(QStringLiteral("peerId"), pid);
        dev.insert(QStringLiteral("name"), dname);
        dev.insert(QStringLiteral("subtitle"), dp.value(QStringLiteral("address")).toString());
        dev.insert(QStringLiteral("verified"), false);
        enrichDeviceEntry(dev, dname, QVariantMap{});
        m_peerDevices.append(dev);
    }
}

bool SynapseTouchSurfaceAdapter::refreshFleet() {
    const QString savedError = m_lastError;
    m_remotePeers.clear();
    m_pendingTransfers.clear();
    m_inboxMessages.clear();
    m_trustedPeers.clear();
    m_discoveredPeers.clear();
    m_verifiedPeerCount = 0;

    QVariantMap idDoc;
    if (runBackendJson({QStringLiteral("identity"), QStringLiteral("--format"),
                        QStringLiteral("json")},
                       &idDoc)) {
        m_localPeerId = idDoc.value(QStringLiteral("peerId")).toString();
        m_localFingerprint = idDoc.value(QStringLiteral("fingerprint")).toString();
    }

    QVariantMap devDoc;
    if (runBackendJson({QStringLiteral("device"), QStringLiteral("--format"),
                        QStringLiteral("json")},
                       &devDoc)) {
        const qint64 memKb = devDoc.value(QStringLiteral("memTotalKb")).toLongLong();
        if (memKb > 0) {
            devDoc.insert(QStringLiteral("ramGb"),
                          static_cast<int>((memKb + 524288) / (1024 * 1024)));
        }
        const QVariant bv = devDoc.value(QStringLiteral("batteryPercent"));
        const bool isLaptop = (!bv.isNull() && bv.isValid() && bv.toInt() >= 0);
        devDoc.insert(QStringLiteral("deviceIcon"),
                      isLaptop ? QStringLiteral("device-laptop") : QStringLiteral("device-desktop"));
        m_localDevice = devDoc;
    }

    QVariantMap provDoc;
    if (runBackendJson({QStringLiteral("providers"), QStringLiteral("--format"),
                        QStringLiteral("json")},
                       &provDoc)) {
        m_providers = provDoc.value(QStringLiteral("providers")).toList();
    }

    QVariantMap trustDoc;
    if (runBackendJson({QStringLiteral("trust"), QStringLiteral("list"),
                        QStringLiteral("--format"), QStringLiteral("json")},
                       &trustDoc)) {
        m_trustedPeers = trustDoc.value(QStringLiteral("peers")).toList();
    }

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

    rebuildPeerDevices();

    if (m_selectedPeerId.isEmpty() && !m_peerDevices.isEmpty()) {
        m_selectedPeerId = m_peerDevices.first().toMap().value(QStringLiteral("peerId")).toString();
        emit selectionChanged();
    }

    QVariantMap trxDoc;
    if (runBackendJson({QStringLiteral("transfer"), QStringLiteral("pending"),
                        QStringLiteral("--format"), QStringLiteral("json")},
                       &trxDoc)) {
        const QVariantList rawList = trxDoc.value(QStringLiteral("transfers")).toList();
        for (const QVariant &v : rawList) {
            QVariantMap t = v.toMap();
            t.insert(QStringLiteral("peerName"),
                     peerDisplayName(t.value(QStringLiteral("peer")).toString()));
            t.insert(QStringLiteral("sizeText"),
                     formatBytes(t.value(QStringLiteral("bytes")).toLongLong()));
            t.insert(QStringLiteral("iconKind"),
                     fileIconKind(t.value(QStringLiteral("fileName")).toString(),
                                  t.value(QStringLiteral("mime")).toString(), false));
            m_pendingTransfers.append(t);
        }
    }

    QVariantMap msgDoc;
    if (runBackendJson({QStringLiteral("messages"), QStringLiteral("--format"),
                        QStringLiteral("json")},
                       &msgDoc)) {
        const QVariantList rawList = msgDoc.value(QStringLiteral("messages")).toList();
        for (const QVariant &v : rawList) {
            QVariantMap m = v.toMap();
            m.insert(QStringLiteral("peerName"),
                     peerDisplayName(m.value(QStringLiteral("peer")).toString()));
            m_inboxMessages.append(m);
        }
    }

    setError(savedError);
    emit fleetChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::refreshSuite() {
    const QString savedError = m_lastError;
    m_handoffOffers.clear();
    m_peerMediaReports.clear();
    m_ringEvents.clear();

    QVariantMap handoffDoc;
    if (runBackendJson({QStringLiteral("handoff"), QStringLiteral("list"),
                        QStringLiteral("--format"), QStringLiteral("json")},
                       &handoffDoc)) {
        const QVariantList rawList = handoffDoc.value(QStringLiteral("handoffs")).toList();
        for (const QVariant &v : rawList) {
            QVariantMap h = v.toMap();
            h.insert(QStringLiteral("peerName"),
                     peerDisplayName(h.value(QStringLiteral("peer")).toString()));
            m_handoffOffers.append(h);
        }
    }

    QVariantMap pmediaDoc;
    if (runBackendJson({QStringLiteral("peers"), QStringLiteral("media"),
                        QStringLiteral("--format"), QStringLiteral("json")},
                       &pmediaDoc)) {
        const QVariantList rawList = pmediaDoc.value(QStringLiteral("reports")).toList();
        for (const QVariant &v : rawList) {
            QVariantMap r = v.toMap();
            r.insert(QStringLiteral("peerName"),
                     peerDisplayName(r.value(QStringLiteral("peer")).toString()));
            const QVariantList players = r.value(QStringLiteral("players")).toList();
            if (!players.isEmpty()) {
                const QVariantMap fp = players.first().toMap();
                r.insert(QStringLiteral("primaryTitle"),
                         fp.value(QStringLiteral("title")).toString());
                r.insert(QStringLiteral("primaryArtist"),
                         fp.value(QStringLiteral("artist")).toString());
                r.insert(QStringLiteral("primaryStatus"),
                         fp.value(QStringLiteral("playbackStatus")).toString());
            }
            m_peerMediaReports.append(r);
        }
    }

    QVariantMap ringStatDoc;
    if (runBackendJson({QStringLiteral("ring"), QStringLiteral("status"),
                        QStringLiteral("--format"), QStringLiteral("json")},
                       &ringStatDoc)) {
        m_ringArmed = ringStatDoc.value(QStringLiteral("armed")).toBool();
        m_ringRequireVerified = ringStatDoc.value(QStringLiteral("requireVerified")).toBool();
        m_ringExpiresAt = ringStatDoc.value(QStringLiteral("expiresAt")).toLongLong();
    }

    QVariantMap ringListDoc;
    if (runBackendJson({QStringLiteral("ring"), QStringLiteral("list"),
                        QStringLiteral("--format"), QStringLiteral("json")},
                       &ringListDoc)) {
        const QVariantList rawList = ringListDoc.value(QStringLiteral("events")).toList();
        for (const QVariant &v : rawList) {
            QVariantMap ev = v.toMap();
            ev.insert(QStringLiteral("peerName"),
                      peerDisplayName(ev.value(QStringLiteral("peer")).toString()));
            m_ringEvents.append(ev);
        }
    }

    m_localMediaPlayers.clear();
    QVariantMap localMediaDoc;
    if (runBackendJson({QStringLiteral("media"), QStringLiteral("players"),
                        QStringLiteral("--format"), QStringLiteral("json")},
                       &localMediaDoc)) {
        m_localMediaPlayers = localMediaDoc.value(QStringLiteral("players")).toList();
    } else {
        setError(savedError);
    }

    emit suiteChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::applyAggregatedSnapshot(const QVariantMap &snap) {
    if (snap.value(QStringLiteral("schema")).toString() !=
        QLatin1String("synapse.continuity.snapshot/v1")) {
        return false;
    }

    const QVariantMap dispDoc = snap.value(QStringLiteral("display")).toMap();
    if (dispDoc.value(QStringLiteral("schema")).toString() !=
        QLatin1String("synapse.continuity.touch-display/v1")) {
        return false;
    }
    applyDisplayStatus(dispDoc);

    const QVariantMap catDoc = snap.value(QStringLiteral("dashboards")).toMap();
    if (!catDoc.isEmpty()) {
        m_manualPin = catDoc.value(QStringLiteral("manualPin")).toBool();
        m_profiles = catDoc.value(QStringLiteral("profiles")).toList();
    }
    const QVariantMap resDoc = snap.value(QStringLiteral("dashboardResolve")).toMap();
    if (!resDoc.isEmpty()) {
        m_resolveReason = resDoc.value(QStringLiteral("reason")).toString();
        const bool matched = resDoc.value(QStringLiteral("matched")).toBool();
        m_activeProfileId = matched ? resDoc.value(QStringLiteral("profileId")).toString() : QString();
        loadActiveProfileWidgets(m_activeProfileId);
    }
    emit dashboardChanged();

    const QVariantMap idDoc = snap.value(QStringLiteral("identity")).toMap();
    if (!idDoc.isEmpty()) {
        m_localPeerId = idDoc.value(QStringLiteral("peerId")).toString();
        m_localFingerprint = idDoc.value(QStringLiteral("fingerprint")).toString();
    }

    QVariantMap devDoc = snap.value(QStringLiteral("device")).toMap();
    if (!devDoc.isEmpty()) {
        const qint64 memKb = devDoc.value(QStringLiteral("memTotalKb")).toLongLong();
        if (memKb > 0) {
            devDoc.insert(QStringLiteral("ramGb"),
                          static_cast<int>((memKb + 524288) / (1024 * 1024)));
        }
        const QVariant bv = devDoc.value(QStringLiteral("batteryPercent"));
        const bool isLaptop = (!bv.isNull() && bv.isValid() && bv.toInt() >= 0);
        devDoc.insert(QStringLiteral("deviceIcon"),
                      isLaptop ? QStringLiteral("device-laptop") : QStringLiteral("device-desktop"));
        m_localDevice = devDoc;
    }

    const QVariantMap provDoc = snap.value(QStringLiteral("providers")).toMap();
    if (!provDoc.isEmpty()) {
        m_providers = provDoc.value(QStringLiteral("providers")).toList();
    }

    const QVariantMap trustDoc = snap.value(QStringLiteral("trust")).toMap();
    m_trustedPeers = trustDoc.value(QStringLiteral("peers")).toList();

    m_remotePeers.clear();
    m_verifiedPeerCount = 0;
    const QVariantMap peersDoc = snap.value(QStringLiteral("peersStatus")).toMap();
    for (const QVariant &v : peersDoc.value(QStringLiteral("reports")).toList()) {
        const QVariantMap p = v.toMap();
        m_remotePeers.append(p);
        if (p.value(QStringLiteral("originProven")).toBool() &&
            p.value(QStringLiteral("trust")).toString() == QLatin1String("verified")) {
            ++m_verifiedPeerCount;
        }
    }

    rebuildPeerDevices();
    /* Preserve existing user selection across updates; only auto-select when empty! */
    if (m_selectedPeerId.isEmpty() && !m_peerDevices.isEmpty()) {
        m_selectedPeerId = m_peerDevices.first().toMap().value(QStringLiteral("peerId")).toString();
        emit selectionChanged();
    }

    m_pendingTransfers.clear();
    const QVariantMap trxDoc = snap.value(QStringLiteral("transfers")).toMap();
    for (const QVariant &v : trxDoc.value(QStringLiteral("transfers")).toList()) {
        QVariantMap t = v.toMap();
        t.insert(QStringLiteral("peerName"),
                 peerDisplayName(t.value(QStringLiteral("peer")).toString()));
        t.insert(QStringLiteral("sizeText"),
                 formatBytes(t.value(QStringLiteral("bytes")).toLongLong()));
        t.insert(QStringLiteral("iconKind"),
                 fileIconKind(t.value(QStringLiteral("fileName")).toString(),
                              t.value(QStringLiteral("mime")).toString(), false));
        m_pendingTransfers.append(t);
    }

    m_inboxMessages.clear();
    const QVariantMap msgDoc = snap.value(QStringLiteral("messages")).toMap();
    for (const QVariant &v : msgDoc.value(QStringLiteral("messages")).toList()) {
        QVariantMap m = v.toMap();
        m.insert(QStringLiteral("peerName"),
                 peerDisplayName(m.value(QStringLiteral("peer")).toString()));
        m_inboxMessages.append(m);
    }
    emit fleetChanged();

    m_handoffOffers.clear();
    const QVariantMap handoffDoc = snap.value(QStringLiteral("handoffs")).toMap();
    for (const QVariant &v : handoffDoc.value(QStringLiteral("handoffs")).toList()) {
        QVariantMap h = v.toMap();
        h.insert(QStringLiteral("peerName"),
                 peerDisplayName(h.value(QStringLiteral("peer")).toString()));
        m_handoffOffers.append(h);
    }

    m_activitiesV2.clear();
    const QVariantMap actV2Doc = snap.value(QStringLiteral("activitiesV2")).toMap();
    for (const QVariant &v : actV2Doc.value(QStringLiteral("activities")).toList()) {
        QVariantMap a = v.toMap();
        a.insert(QStringLiteral("peerName"),
                 peerDisplayName(a.value(QStringLiteral("peer")).toString()));
        m_activitiesV2.append(a);
    }

    m_peerMediaReports.clear();
    const QVariantMap pmediaDoc = snap.value(QStringLiteral("peerMedia")).toMap();
    for (const QVariant &v : pmediaDoc.value(QStringLiteral("reports")).toList()) {
        QVariantMap r = v.toMap();
        r.insert(QStringLiteral("peerName"),
                 peerDisplayName(r.value(QStringLiteral("peer")).toString()));
        const QVariantList players = r.value(QStringLiteral("players")).toList();
        if (!players.isEmpty()) {
            const QVariantMap fp = players.first().toMap();
            r.insert(QStringLiteral("primaryTitle"),
                     fp.value(QStringLiteral("title")).toString());
            r.insert(QStringLiteral("primaryArtist"),
                     fp.value(QStringLiteral("artist")).toString());
            r.insert(QStringLiteral("primaryStatus"),
                     fp.value(QStringLiteral("playbackStatus")).toString());
        }
        m_peerMediaReports.append(r);
    }

    const QVariantMap ringStatDoc = snap.value(QStringLiteral("ringStatus")).toMap();
    if (!ringStatDoc.isEmpty()) {
        m_ringArmed = ringStatDoc.value(QStringLiteral("armed")).toBool();
        m_ringRequireVerified = ringStatDoc.value(QStringLiteral("requireVerified")).toBool();
        m_ringExpiresAt = ringStatDoc.value(QStringLiteral("expiresAt"),
                          ringStatDoc.value(QStringLiteral("armedUntil"))).toLongLong();
    }

    m_ringEvents.clear();
    const QVariantMap ringListDoc = snap.value(QStringLiteral("rings")).toMap();
    for (const QVariant &v : ringListDoc.value(QStringLiteral("events")).toList()) {
        QVariantMap ev = v.toMap();
        ev.insert(QStringLiteral("peerName"),
                  peerDisplayName(ev.value(QStringLiteral("peer")).toString()));
        m_ringEvents.append(ev);
    }

    const QVariantMap localMediaDoc = snap.value(QStringLiteral("localMedia")).toMap();
    if (!localMediaDoc.isEmpty()) {
        m_localMediaPlayers = localMediaDoc.value(QStringLiteral("players")).toList();
    }
    emit suiteChanged();

    const QVariantMap capDoc = snap.value(QStringLiteral("capabilityRegistry")).toMap();
    if (capDoc.value(QStringLiteral("schema")).toString() ==
        QLatin1String("synapse.continuity.capabilities/v2")) {
        m_capabilityRegistry = capDoc.value(QStringLiteral("capabilities")).toList();
        m_capabilitySummary = capDoc.value(QStringLiteral("summary")).toMap();
        emit capabilitiesChanged();
    }

    m_lastSnapshotEpochMs = snap.value(QStringLiteral("generatedAtMs")).toLongLong();
    m_snapshotClock.restart();
    m_snapshotStale = false;
    setError(QString());
    emit telemetryChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::refreshLegacyMultiProcess() {
    QVariantMap statusDoc;
    if (!runBackendJson({QStringLiteral("display"), QStringLiteral("status"),
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &statusDoc)) {
        if (m_loaded) {
            m_snapshotStale = true;
            emit telemetryChanged();
        }
        return false;
    }
    if (statusDoc.value(QStringLiteral("schema")).toString() !=
        QLatin1String("synapse.continuity.touch-display/v1")) {
        setError(QStringLiteral("backend-schema-incompatible"));
        return false;
    }
    applyDisplayStatus(statusDoc);
    refreshDashboards(m_lastProcess, m_lastWindowTitle);
    refreshFleet();
    refreshSuite();
    m_snapshotClock.restart();
    m_snapshotStale = false;
    emit telemetryChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::refresh() {
    if (m_watchProc && m_watchProc->state() == QProcess::Running) {
        m_watchProc->write("refresh\n");
        if (m_watchProc->waitForReadyRead(1500)) {
            onWatchReadyRead();
            return m_loaded;
        }
    }

    QStringList snapArgs = {QStringLiteral("snapshot"), QStringLiteral("--format"),
                            QStringLiteral("json")};
    if (!m_lastProcess.isEmpty()) {
        snapArgs << QStringLiteral("--process") << m_lastProcess;
    }
    if (!m_lastWindowTitle.isEmpty()) {
        snapArgs << QStringLiteral("--title") << m_lastWindowTitle;
    }
    if (!m_selectedPeerId.isEmpty()) {
        snapArgs << QStringLiteral("--peer") << m_selectedPeerId;
    }

    QVariantMap snapDoc;
    QByteArray errBytes;
    if (runBackendJson(snapArgs, &snapDoc, QByteArray(), &errBytes)) {
        if (applyAggregatedSnapshot(snapDoc)) {
            return true;
        }
        setError(QStringLiteral("backend-schema-incompatible"));
        if (m_loaded) {
            m_snapshotStale = true;
            emit telemetryChanged();
        }
        return false;
    }

    if (errBytes.contains("unknown read-only command") ||
        errBytes.contains("unknown-command")) {
        return refreshLegacyMultiProcess();
    }
    if (m_loaded) {
        m_snapshotStale = true;
        emit telemetryChanged();
    }
    return false;
}

void SynapseTouchSurfaceAdapter::onWatchReadyRead() {
    if (!m_watchProc) return;
    m_watchBuffer.append(m_watchProc->readAllStandardOutput());
    int nl = -1;
    while ((nl = m_watchBuffer.indexOf('\n')) >= 0) {
        const QByteArray line = m_watchBuffer.left(nl).trimmed();
        m_watchBuffer.remove(0, nl + 1);
        if (line.isEmpty() || !line.startsWith('{')) continue;
        QJsonParseError jerr;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &jerr);
        if (jerr.error != QJsonParseError::NoError || !doc.isObject()) continue;
        const QVariantMap obj = doc.object().toVariantMap();
        const QString schema = obj.value(QStringLiteral("schema")).toString();
        if (schema == QLatin1String("synapse.continuity.snapshot/v1")) {
            applyAggregatedSnapshot(obj);
        } else if (schema == QLatin1String("synapse.continuity.watch-heartbeat/v1")) {
            m_snapshotStale = false;
            emit telemetryChanged();
        }
    }
}

bool SynapseTouchSurfaceAdapter::startReactiveWatch(int intervalMs) {
    stopReactiveWatch();
    QFileInfo binInfo(m_backendBinary);
    if (!binInfo.isAbsolute() || !binInfo.isFile() || !binInfo.isExecutable()) {
        setError(QStringLiteral("backend-binary-unavailable"));
        return false;
    }
    const int boundedIv = qBound(150, intervalMs, 5000);
    m_watchProc = new QProcess(this);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    if (!m_stateDir.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_STATE_DIR"), m_stateDir);
    if (!m_socketPath.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_SOCKET"), m_socketPath);
    if (!m_peerIdOverride.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_PEER_ID"), m_peerIdOverride);
    m_watchProc->setProcessEnvironment(env);

    connect(m_watchProc, &QProcess::readyReadStandardOutput,
            this, &SynapseTouchSurfaceAdapter::onWatchReadyRead);
    connect(m_watchProc, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
        if (m_loaded) m_snapshotStale = true;
        emit telemetryChanged();
    });

    QStringList args = {QStringLiteral("watch"),
                        QStringLiteral("--interval-ms"), QString::number(boundedIv),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (!m_lastProcess.isEmpty()) args << QStringLiteral("--process") << m_lastProcess;
    if (!m_lastWindowTitle.isEmpty()) args << QStringLiteral("--title") << m_lastWindowTitle;
    if (!m_selectedPeerId.isEmpty()) args << QStringLiteral("--peer") << m_selectedPeerId;

    ++m_processesSpawnedTotal;
    m_watchBuffer.clear();
    m_watchProc->start(m_backendBinary, args, QIODevice::ReadWrite);
    if (!m_watchProc->waitForStarted(2000)) {
        stopReactiveWatch();
        return false;
    }
    emit telemetryChanged();
    return true;
}

void SynapseTouchSurfaceAdapter::stopReactiveWatch() {
    if (!m_watchProc) return;
    disconnect(m_watchProc, nullptr, this, nullptr);
    if (m_watchProc->state() != QProcess::NotRunning) {
        m_watchProc->write("quit\n");
        m_watchProc->closeWriteChannel();
        if (!m_watchProc->waitForFinished(800)) {
            m_watchProc->terminate();
            if (!m_watchProc->waitForFinished(500)) {
                m_watchProc->kill();
                m_watchProc->waitForFinished(200);
            }
        }
    }
    m_watchProc->deleteLater();
    m_watchProc = nullptr;
    m_watchBuffer.clear();
    emit telemetryChanged();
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

bool SynapseTouchSurfaceAdapter::sendClipboardToPeer(const QString &peerId, bool requireCrypto) {
    if (!isValidPeerId(peerId)) {
        setError(QStringLiteral("invalid-peer-id"));
        return false;
    }
    QStringList args = {QStringLiteral("clipboard"), QStringLiteral("send"),
                        QStringLiteral("--peer"), peerId,
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("clipboard-sent"));
    return true;
}

bool SynapseTouchSurfaceAdapter::sendClipboardToEndpoint(const QString &host, int port,
                                                         bool requireCrypto) {
    if (!isValidHostLiteral(host, port)) {
        setError(QStringLiteral("invalid-endpoint"));
        return false;
    }
    QStringList args = {QStringLiteral("clipboard"), QStringLiteral("send"),
                        host, QString::number(port),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("clipboard-sent"));
    return true;
}

QString SynapseTouchSurfaceAdapter::localPathFromUrl(const QString &urlOrPath) const {
    const QString trimmed = urlOrPath.trimmed();
    if (trimmed.isEmpty()) return QString();
    QString local;
    if (trimmed.startsWith(QLatin1String("file://"), Qt::CaseInsensitive)) {
        const QUrl u(trimmed);
        if (!u.isLocalFile()) return QString();
        local = u.toLocalFile();
    } else {
        local = trimmed;
    }
    if (local.isEmpty()) return QString();
    return QDir::cleanPath(local);
}

bool SynapseTouchSurfaceAdapter::sendFileToPeer(const QString &peerId, const QString &filePath,
                                                bool requireCrypto) {
    if (!isValidPeerId(peerId)) {
        setError(QStringLiteral("invalid-peer-id"));
        return false;
    }
    QFileInfo fi(filePath);
    if (!isAbsoluteCleanPath(filePath) || !fi.exists() || fi.isSymLink() ||
        (!fi.isFile() && !fi.isDir())) {
        setError(QStringLiteral("invalid-file-path"));
        return false;
    }
    if (fi.isDir()) {
        if (!requireCrypto) {
            setError(QStringLiteral("directory-requires-encrypted-channel"));
            return false;
        }
        QStringList args = {QStringLiteral("file"), QStringLiteral("stream-send"),
                            QStringLiteral("--peer"), peerId,
                            QStringLiteral("--path"), filePath,
                            QStringLiteral("--crypto"),
                            QStringLiteral("--format"), QStringLiteral("json")};
        QVariantMap doc;
        if (!runBackendJson(args, &doc)) return false;
        setStatus(QStringLiteral("directory-sent"));
        return true;
    }
    if (requireCrypto && fi.size() > (4LL * 1024LL * 1024LL)) {
        QStringList args = {QStringLiteral("file"), QStringLiteral("stream-send"),
                            QStringLiteral("--peer"), peerId,
                            QStringLiteral("--path"), filePath,
                            QStringLiteral("--crypto"),
                            QStringLiteral("--format"), QStringLiteral("json")};
        QVariantMap doc;
        if (!runBackendJson(args, &doc)) return false;
        setStatus(QStringLiteral("file-sent"));
        return true;
    }
    QStringList args = {QStringLiteral("file"), QStringLiteral("send"),
                        QStringLiteral("--peer"), peerId,
                        QStringLiteral("--file"), filePath,
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("file-sent"));
    return true;
}

bool SynapseTouchSurfaceAdapter::sendFileToEndpoint(const QString &host, int port,
                                                    const QString &filePath, bool requireCrypto) {
    if (!isValidHostLiteral(host, port)) {
        setError(QStringLiteral("invalid-endpoint"));
        return false;
    }
    QFileInfo fi(filePath);
    if (!isAbsoluteCleanPath(filePath) || !fi.exists() || fi.isSymLink() ||
        (!fi.isFile() && !fi.isDir())) {
        setError(QStringLiteral("invalid-file-path"));
        return false;
    }
    if (fi.isDir()) {
        if (!requireCrypto) {
            setError(QStringLiteral("directory-requires-encrypted-channel"));
            return false;
        }
        QStringList args = {QStringLiteral("file"), QStringLiteral("stream-send"),
                            host, QString::number(port),
                            QStringLiteral("--path"), filePath,
                            QStringLiteral("--crypto"),
                            QStringLiteral("--format"), QStringLiteral("json")};
        QVariantMap doc;
        if (!runBackendJson(args, &doc)) return false;
        setStatus(QStringLiteral("directory-sent"));
        return true;
    }
    if (requireCrypto && fi.size() > (4LL * 1024LL * 1024LL)) {
        QStringList args = {QStringLiteral("file"), QStringLiteral("stream-send"),
                            host, QString::number(port),
                            QStringLiteral("--path"), filePath,
                            QStringLiteral("--crypto"),
                            QStringLiteral("--format"), QStringLiteral("json")};
        QVariantMap doc;
        if (!runBackendJson(args, &doc)) return false;
        setStatus(QStringLiteral("file-sent"));
        return true;
    }
    QStringList args = {QStringLiteral("file"), QStringLiteral("send"),
                        host, QString::number(port),
                        QStringLiteral("--file"), filePath,
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("file-sent"));
    return true;
}

int SynapseTouchSurfaceAdapter::sendDroppedUrlsToPeer(const QString &peerId,
                                                      const QVariantList &urls,
                                                      bool requireCrypto) {
    QStringList validPaths;
    for (const QVariant &item : urls) {
        if (validPaths.size() >= 32) break;
        const QString raw = item.typeId() == QMetaType::QUrl
                                ? item.toUrl().toString()
                                : item.toString();
        const QString local = localPathFromUrl(raw);
        if (local.isEmpty() || !isAbsoluteCleanPath(local)) continue;
        QFileInfo fi(local);
        if (!fi.exists() || fi.isSymLink() || (!fi.isFile() && !fi.isDir())) continue;
        if (!validPaths.contains(local)) {
            validPaths.append(local);
        }
    }
    if (validPaths.isEmpty()) {
        setError(QStringLiteral("invalid-dropped-urls"));
        return 0;
    }

    setDraftFilePath(validPaths.first());
    const QString targetPeer = peerId.trimmed();
    if (targetPeer.isEmpty()) {
        setStatus(QStringLiteral("drop-staged-select-peer"));
        return 0;
    }

    int sent = 0;
    for (const QString &path : validPaths) {
        if (sendFileToPeer(targetPeer, path, requireCrypto)) {
            ++sent;
        }
    }
    if (sent > 0) {
        refreshFleet();
        if (sent == validPaths.size()) {
            setStatus(sent == 1 ? QStringLiteral("file-sent")
                                : QStringLiteral("files-dropped-sent:%1").arg(sent));
        }
    }
    return sent;
}

void SynapseTouchSurfaceAdapter::stageConfirmation(const QString &action, const QString &targetId,
                                                   const QString &peer, const QString &trust,
                                                   const QString &detail, const QString &fileName,
                                                   bool openUri) {
    m_confirmationPending = true;
    m_confirmationAction = action;
    m_confirmationTargetId = targetId;
    m_confirmationPeer = peer;
    m_confirmationTrust = trust.isEmpty() ? QStringLiteral("unattested") : trust;
    m_confirmationDetail = detail;
    m_confirmationFileName = fileName;
    m_confirmationOpenUri = openUri;
    setError(QString());
    emit confirmationChanged();
}

void SynapseTouchSurfaceAdapter::clearConfirmation() {
    if (!m_confirmationPending && m_confirmationAction.isEmpty()) return;
    m_confirmationPending = false;
    m_confirmationAction.clear();
    m_confirmationTargetId.clear();
    m_confirmationPeer.clear();
    m_confirmationTrust.clear();
    m_confirmationDetail.clear();
    m_confirmationFileName.clear();
    m_confirmationOpenUri = false;
    emit confirmationChanged();
}

bool SynapseTouchSurfaceAdapter::stageTransferAccept(const QString &transferId) {
    if (!isValidToken(transferId, QStringLiteral("transfer-"))) {
        setError(QStringLiteral("invalid-transfer-id"));
        return false;
    }
    for (const QVariant &v : m_pendingTransfers) {
        const QVariantMap t = v.toMap();
        if (t.value(QStringLiteral("id")).toString() == transferId) {
            stageConfirmation(
                QStringLiteral("transfer-accept"), transferId,
                t.value(QStringLiteral("peer")).toString(),
                t.value(QStringLiteral("trust")).toString(),
                t.value(QStringLiteral("mime")).toString(),
                t.value(QStringLiteral("fileName")).toString());
            return true;
        }
    }
    setError(QStringLiteral("unknown-transfer"));
    return false;
}

bool SynapseTouchSurfaceAdapter::stageTransferSave(const QString &transferId,
                                                   const QString &destinationPath) {
    if (!isValidToken(transferId, QStringLiteral("transfer-"))) {
        setError(QStringLiteral("invalid-transfer-id"));
        return false;
    }
    const QString resolvedDest = destinationPath.trimmed().isEmpty()
        ? defaultSavePathForTransfer(transferId)
        : destinationPath.trimmed();
    if (!isAbsoluteCleanPath(resolvedDest)) {
        setError(QStringLiteral("invalid-destination-path"));
        return false;
    }
    for (const QVariant &v : m_pendingTransfers) {
        const QVariantMap t = v.toMap();
        if (t.value(QStringLiteral("id")).toString() == transferId) {
            stageConfirmation(
                QStringLiteral("transfer-save"), transferId,
                t.value(QStringLiteral("peer")).toString(),
                t.value(QStringLiteral("trust")).toString(),
                resolvedDest,
                t.value(QStringLiteral("fileName")).toString());
            return true;
        }
    }
    setError(QStringLiteral("unknown-transfer"));
    return false;
}

bool SynapseTouchSurfaceAdapter::stageMessageCopy(const QString &messageId) {
    if (!isValidToken(messageId, QStringLiteral("message-"))) {
        setError(QStringLiteral("invalid-message-id"));
        return false;
    }
    for (const QVariant &v : m_inboxMessages) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() == messageId) {
            stageConfirmation(
                QStringLiteral("message-copy"), messageId,
                m.value(QStringLiteral("peer")).toString(),
                m.value(QStringLiteral("trust")).toString(),
                m.value(QStringLiteral("title")).toString());
            return true;
        }
    }
    setError(QStringLiteral("unknown-message"));
    return false;
}

bool SynapseTouchSurfaceAdapter::stageMessageDismiss(const QString &messageId) {
    if (!isValidToken(messageId, QStringLiteral("message-"))) {
        setError(QStringLiteral("invalid-message-id"));
        return false;
    }
    for (const QVariant &v : m_inboxMessages) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() == messageId) {
            stageConfirmation(
                QStringLiteral("message-dismiss"), messageId,
                m.value(QStringLiteral("peer")).toString(),
                m.value(QStringLiteral("trust")).toString(),
                m.value(QStringLiteral("title")).toString());
            return true;
        }
    }
    setError(QStringLiteral("unknown-message"));
    return false;
}

bool SynapseTouchSurfaceAdapter::stageHandoffAccept(const QString &handoffId, bool openUri) {
    if (!isValidToken(handoffId, QStringLiteral("handoff-"))) {
        setError(QStringLiteral("invalid-handoff-id"));
        return false;
    }
    for (const QVariant &v : m_handoffOffers) {
        const QVariantMap h = v.toMap();
        if (h.value(QStringLiteral("id")).toString() == handoffId) {
            if (h.value(QStringLiteral("expired")).toBool()) {
                setError(QStringLiteral("handoff-expired"));
                return false;
            }
            stageConfirmation(
                QStringLiteral("handoff-accept"), handoffId,
                h.value(QStringLiteral("peer")).toString(),
                h.value(QStringLiteral("trust")).toString(),
                h.value(QStringLiteral("uri")).toString(),
                h.value(QStringLiteral("title")).toString(),
                openUri);
            return true;
        }
    }
    setError(QStringLiteral("unknown-handoff"));
    return false;
}

void SynapseTouchSurfaceAdapter::cancelStagedAction() {
    clearConfirmation();
    setStatus(QStringLiteral("confirmation-cancelled"));
}

bool SynapseTouchSurfaceAdapter::confirmStagedAction() {
    if (!m_confirmationPending) {
        setError(QStringLiteral("no-confirmation-pending"));
        return false;
    }

    QStringList args;
    if (m_confirmationAction == QLatin1String("transfer-accept")) {
        args = {QStringLiteral("transfer"), QStringLiteral("accept"), m_confirmationTargetId,
                QStringLiteral("--format"), QStringLiteral("json")};
    } else if (m_confirmationAction == QLatin1String("transfer-save")) {
        if (!isAbsoluteCleanPath(m_confirmationDetail)) {
            setError(QStringLiteral("invalid-destination-path"));
            return false;
        }
        args = {QStringLiteral("transfer"), QStringLiteral("save"), m_confirmationTargetId,
                QStringLiteral("--out"), m_confirmationDetail,
                QStringLiteral("--format"), QStringLiteral("json")};
    } else if (m_confirmationAction == QLatin1String("message-copy")) {
        args = {QStringLiteral("message"), QStringLiteral("copy"), m_confirmationTargetId,
                QStringLiteral("--format"), QStringLiteral("json")};
    } else if (m_confirmationAction == QLatin1String("message-dismiss")) {
        args = {QStringLiteral("message"), QStringLiteral("dismiss"), m_confirmationTargetId,
                QStringLiteral("--format"), QStringLiteral("json")};
    } else if (m_confirmationAction == QLatin1String("handoff-accept")) {
        args = {QStringLiteral("handoff"), QStringLiteral("accept"), m_confirmationTargetId,
                QStringLiteral("--format"), QStringLiteral("json")};
        if (m_confirmationOpenUri) {
            args << QStringLiteral("--open");
        }
    } else {
        clearConfirmation();
        setError(QStringLiteral("invalid-confirmation-action"));
        return false;
    }

    const QString completedAction = m_confirmationAction;
    QVariantMap doc;
    if (!runBackendJson(args, &doc, QByteArrayLiteral("y\n"))) {
        clearConfirmation();
        return false;
    }
    clearConfirmation();
    setStatus(completedAction + QStringLiteral("-ok"));
    refreshFleet();
    refreshSuite();
    return true;
}

bool SynapseTouchSurfaceAdapter::mediaCommand(const QString &playerId, const QString &action) {
    if (!isValidPlayerId(playerId) || !isValidMediaAction(action)) {
        setError(QStringLiteral("invalid-media-command"));
        return false;
    }
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("media"), QStringLiteral("command"),
                         playerId, action,
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &doc)) {
        return false;
    }
    setStatus(QStringLiteral("media-command-ok"));
    refreshSuite();
    return true;
}

bool SynapseTouchSurfaceAdapter::sendMediaSnapshotToPeer(const QString &peerId,
                                                         bool requireCrypto) {
    if (!isValidPeerId(peerId)) {
        setError(QStringLiteral("invalid-peer-id"));
        return false;
    }
    QStringList args = {QStringLiteral("media"), QStringLiteral("send"),
                        QStringLiteral("--peer"), peerId,
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("media-snapshot-sent"));
    return true;
}

bool SynapseTouchSurfaceAdapter::sendMediaSnapshotToEndpoint(const QString &host, int port,
                                                             bool requireCrypto) {
    if (!isValidHostLiteral(host, port)) {
        setError(QStringLiteral("invalid-endpoint"));
        return false;
    }
    QStringList args = {QStringLiteral("media"), QStringLiteral("send"),
                        host, QString::number(port),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("media-snapshot-sent"));
    return true;
}

bool SynapseTouchSurfaceAdapter::sendHandoffToPeer(const QString &peerId, const QString &appId,
                                                   const QString &uri, const QString &title,
                                                   int ttlSeconds, bool requireCrypto) {
    if (!isValidPeerId(peerId)) {
        setError(QStringLiteral("invalid-peer-id"));
        return false;
    }
    if (!isValidAppId(appId) || !isAllowedHandoffUri(uri) ||
        !isSafeBoundedText(title, 128) || ttlSeconds < 30 || ttlSeconds > 3600) {
        setError(QStringLiteral("invalid-handoff-request"));
        return false;
    }
    QStringList args = {QStringLiteral("handoff"), QStringLiteral("send"),
                        QStringLiteral("--peer"), peerId,
                        QStringLiteral("--app"), appId,
                        QStringLiteral("--uri"), uri,
                        QStringLiteral("--ttl"), QString::number(ttlSeconds),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (!title.isEmpty()) args << QStringLiteral("--title") << title;
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("handoff-sent"));
    return true;
}

bool SynapseTouchSurfaceAdapter::sendHandoffToEndpoint(const QString &host, int port,
                                                       const QString &appId, const QString &uri,
                                                       const QString &title, int ttlSeconds,
                                                       bool requireCrypto) {
    if (!isValidHostLiteral(host, port)) {
        setError(QStringLiteral("invalid-endpoint"));
        return false;
    }
    if (!isValidAppId(appId) || !isAllowedHandoffUri(uri) ||
        !isSafeBoundedText(title, 128) || ttlSeconds < 30 || ttlSeconds > 3600) {
        setError(QStringLiteral("invalid-handoff-request"));
        return false;
    }
    QStringList args = {QStringLiteral("handoff"), QStringLiteral("send"),
                        host, QString::number(port),
                        QStringLiteral("--app"), appId,
                        QStringLiteral("--uri"), uri,
                        QStringLiteral("--ttl"), QString::number(ttlSeconds),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (!title.isEmpty()) args << QStringLiteral("--title") << title;
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("handoff-sent"));
    return true;
}

bool SynapseTouchSurfaceAdapter::dismissHandoff(const QString &handoffId) {
    if (!isValidToken(handoffId, QStringLiteral("handoff-"))) {
        setError(QStringLiteral("invalid-handoff-id"));
        return false;
    }
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("handoff"), QStringLiteral("dismiss"),
                         handoffId, QStringLiteral("--format"), QStringLiteral("json")},
                        &doc)) {
        return false;
    }
    if (m_confirmationPending && m_confirmationTargetId == handoffId) {
        clearConfirmation();
    }
    setStatus(QStringLiteral("handoff-dismissed"));
    refreshSuite();
    return true;
}

bool SynapseTouchSurfaceAdapter::armRing(int durationSeconds, bool requireVerified) {
    if (durationSeconds < 60 || durationSeconds > 86400) {
        setError(QStringLiteral("invalid-ring-duration"));
        return false;
    }
    QStringList args = {QStringLiteral("ring"), QStringLiteral("arm"),
                        QStringLiteral("--duration"), QString::number(durationSeconds),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (requireVerified) args << QStringLiteral("--require-verified");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    m_ringArmed = doc.value(QStringLiteral("armed")).toBool();
    m_ringRequireVerified = doc.value(QStringLiteral("requireVerified")).toBool();
    m_ringExpiresAt = doc.value(QStringLiteral("expiresAt")).toLongLong();
    setStatus(QStringLiteral("ring-armed"));
    emit suiteChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::disarmRing() {
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("ring"), QStringLiteral("disarm"),
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &doc)) {
        return false;
    }
    m_ringArmed = doc.value(QStringLiteral("armed")).toBool();
    setStatus(QStringLiteral("ring-disarmed"));
    emit suiteChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::sendRingToPeer(const QString &peerId, const QString &note,
                                                bool requireCrypto) {
    if (!isValidPeerId(peerId) || !isSafeBoundedText(note, 160)) {
        setError(QStringLiteral("invalid-ring-request"));
        return false;
    }
    QStringList args = {QStringLiteral("ring"), QStringLiteral("send"),
                        QStringLiteral("--peer"), peerId,
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (!note.isEmpty()) args << QStringLiteral("--note") << note;
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("ring-sent"));
    return true;
}

bool SynapseTouchSurfaceAdapter::startInputShare(const QString &peerId, const QString &edge) {
    if (!isValidPeerId(peerId) || !isValidInputEdge(edge)) {
        setError(QStringLiteral("invalid-input-request"));
        return false;
    }
    stopInputSession();
    m_inputProc = new QProcess(this);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    if (!m_stateDir.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_STATE_DIR"), m_stateDir);
    if (!m_socketPath.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_SOCKET"), m_socketPath);
    m_inputProc->setProcessEnvironment(env);
    connect(m_inputProc, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
        m_inputSessionMode.clear();
        emit inputChanged();
    });
    m_inputProc->start(m_backendBinary,
                       {QStringLiteral("input"), QStringLiteral("share"),
                        QStringLiteral("--peer"), peerId,
                        QStringLiteral("--edge"), edge,
                        QStringLiteral("--lease-ms"), QStringLiteral("300000")});
    if (!m_inputProc->waitForStarted(2000)) {
        stopInputSession();
        setError(QStringLiteral("backend-start-failed"));
        return false;
    }
    m_inputSessionMode = QStringLiteral("share-") + edge;
    setStatus(QStringLiteral("input-share-started"));
    emit inputChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::startInputReceive(const QString &peerId) {
    if (!isValidPeerId(peerId)) {
        setError(QStringLiteral("invalid-peer-id"));
        return false;
    }
    stopInputSession();
    m_inputProc = new QProcess(this);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    if (!m_stateDir.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_STATE_DIR"), m_stateDir);
    if (!m_socketPath.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_SOCKET"), m_socketPath);
    m_inputProc->setProcessEnvironment(env);
    connect(m_inputProc, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
        m_inputSessionMode.clear();
        emit inputChanged();
    });
    m_inputProc->start(m_backendBinary,
                       {QStringLiteral("input"), QStringLiteral("receive"),
                        QStringLiteral("--peer"), peerId,
                        QStringLiteral("--lease-ms"), QStringLiteral("300000")});
    if (!m_inputProc->waitForStarted(2000)) {
        stopInputSession();
        setError(QStringLiteral("backend-start-failed"));
        return false;
    }
    m_inputSessionMode = QStringLiteral("receive");
    setStatus(QStringLiteral("input-receive-started"));
    emit inputChanged();
    return true;
}

void SynapseTouchSurfaceAdapter::stopInputSession() {
    if (!m_inputProc) return;
    if (m_inputProc->state() != QProcess::NotRunning) {
        m_inputProc->terminate();
        if (!m_inputProc->waitForFinished(1500)) {
            m_inputProc->kill();
            m_inputProc->waitForFinished(500);
        }
    }
    m_inputProc->deleteLater();
    m_inputProc = nullptr;
    m_inputSessionMode.clear();
    setStatus(QStringLiteral("input-stopped"));
    emit inputChanged();
}

bool SynapseTouchSurfaceAdapter::refreshInputTopology() {
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("input"), QStringLiteral("topology"),
                         QStringLiteral("show"), QStringLiteral("--format"),
                         QStringLiteral("json")}, &doc)) {
        return false;
    }
    m_inputTopologyDevices = doc.value(QStringLiteral("devices")).toList();
    const QString hk = doc.value(QStringLiteral("emergencyHotkey")).toString();
    if (!hk.isEmpty()) m_inputEmergencyHotkey = hk;
    emit inputChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::placeInputPeer(const QString &peerId, const QString &edge,
                                                const QString &label, int width, int height,
                                                double dpiScale) {
    if (!isValidPeerId(peerId) || !isValidInputEdge(edge)) {
        setError(QStringLiteral("invalid-input-request"));
        return false;
    }
    QStringList args{QStringLiteral("input"), QStringLiteral("topology"),
                     QStringLiteral("place"),
                     QStringLiteral("--peer"), peerId,
                     QStringLiteral("--edge"), edge,
                     QStringLiteral("--width"), QString::number(qBound(320, width, 16384)),
                     QStringLiteral("--height"), QString::number(qBound(320, height, 16384)),
                     QStringLiteral("--dpi"), QString::number(qBound(0.5, dpiScale, 4.0), 'f', 2),
                     QStringLiteral("--format"), QStringLiteral("json")};
    if (!label.trimmed().isEmpty()) {
        args << QStringLiteral("--label") << label.trimmed();
    }
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    m_inputTopologyDevices = doc.value(QStringLiteral("devices")).toList();
    setStatus(QStringLiteral("input-topology-updated"));
    emit inputChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::removeInputPeer(const QString &peerId) {
    if (!isValidPeerId(peerId)) {
        setError(QStringLiteral("invalid-peer-id"));
        return false;
    }
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("input"), QStringLiteral("topology"),
                         QStringLiteral("remove-device"),
                         QStringLiteral("--peer"), peerId,
                         QStringLiteral("--format"), QStringLiteral("json")}, &doc)) {
        return false;
    }
    m_inputTopologyDevices = doc.value(QStringLiteral("devices")).toList();
    setStatus(QStringLiteral("input-topology-updated"));
    emit inputChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::triggerEmergencyInputReturn() {
    stopInputSession();
    QVariantMap doc;
    (void)runBackendJson({QStringLiteral("input"), QStringLiteral("topology"),
                          QStringLiteral("emergency-return"),
                          QStringLiteral("--format"), QStringLiteral("json")}, &doc);
    setStatus(QStringLiteral("input-emergency-return"));
    return true;
}

bool SynapseTouchSurfaceAdapter::pairTrustedPeer(const QString &peerId, const QString &pubkeyHex,
                                                 const QString &label) {
    const QString cleanId = peerId.trimmed();
    const QString cleanPub = pubkeyHex.trimmed().toLower();
    const QString cleanLabel = label.trimmed();
    if (!isValidPeerId(cleanId) || !isValidHexPubkey(cleanPub) ||
        !isSafeBoundedText(cleanLabel, 64)) {
        setError(QStringLiteral("invalid-pair-request"));
        return false;
    }
    QStringList args = {QStringLiteral("trust"), QStringLiteral("add"),
                        QStringLiteral("--peer"), cleanId,
                        QStringLiteral("--pubkey"), cleanPub,
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (!cleanLabel.isEmpty()) args << QStringLiteral("--label") << cleanLabel;
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    m_draftPairPeerId.clear();
    m_draftPairPubkey.clear();
    m_draftPairLabel.clear();
    emit draftsChanged();
    setStatus(QStringLiteral("peer-paired"));
    refreshFleet();
    return true;
}

// ---- M07: Rich Cross-Platform Activity Handoff v2 ----
bool SynapseTouchSurfaceAdapter::inspectActivityV2(const QString &activityId, const QString &localFile) {
    if (activityId.isEmpty() || !activityId.startsWith(QStringLiteral("act-"))) {
        setError(QStringLiteral("invalid-activity-id"));
        return false;
    }
    QStringList args = {QStringLiteral("handoff"), QStringLiteral("resume"), activityId,
                        QStringLiteral("--dry-run"), QStringLiteral("--format"), QStringLiteral("json")};
    if (!localFile.isEmpty()) args << QStringLiteral("--local-file") << localFile;
    QVariantMap doc;
    /* Dry-run conflict returns non-zero with a valid JSON plan; parse stdout via QProcess when needed. */
    runBackendJson(args, &doc);
    if (!doc.isEmpty()) {
        m_lastActivityResume = doc;
        emit suiteChanged();
        return true;
    }
    return false;
}

bool SynapseTouchSurfaceAdapter::resumeActivityV2(const QString &activityId,
                                                  const QString &conflictPolicy,
                                                  bool launch,
                                                  const QString &localFile) {
    if (activityId.isEmpty() || !activityId.startsWith(QStringLiteral("act-"))) {
        setError(QStringLiteral("invalid-activity-id"));
        return false;
    }
    QStringList args = {QStringLiteral("handoff"), QStringLiteral("resume"), activityId,
                        QStringLiteral("--on-conflict"), conflictPolicy,
                        QStringLiteral("--yes"), QStringLiteral("--format"), QStringLiteral("json")};
    if (launch) args << QStringLiteral("--launch");
    if (!localFile.isEmpty()) args << QStringLiteral("--local-file") << localFile;
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    m_lastActivityResume = doc;
    setStatus(QStringLiteral("activity-resumed"));
    emit suiteChanged();
    refresh();
    return true;
}

bool SynapseTouchSurfaceAdapter::dismissActivityV2(const QString &activityId) {
    if (activityId.isEmpty() || !activityId.startsWith(QStringLiteral("act-"))) {
        setError(QStringLiteral("invalid-activity-id"));
        return false;
    }
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("handoff"), QStringLiteral("dismiss-v2"), activityId,
                         QStringLiteral("--format"), QStringLiteral("json")}, &doc)) {
        return false;
    }
    setStatus(QStringLiteral("activity-dismissed"));
    refresh();
    return true;
}

// ---- M04: Graphical pairing invite / import and per-peer capability grants ----
namespace {
bool isKnownGrantScope(const QString &scope) {
    static const QStringList scopes = {
        QStringLiteral("files"), QStringLiteral("clipboard"), QStringLiteral("clipboard-sync"),
        QStringLiteral("handoff"), QStringLiteral("input"), QStringLiteral("media"),
        QStringLiteral("ring"), QStringLiteral("ai-agent")};
    return scopes.contains(scope);
}

bool isSafePairUri(const QString &uri) {
    if (!uri.startsWith(QStringLiteral("synapse://pair/v1?")) || uri.size() > 384) return false;
    for (const QChar c : uri) {
        const ushort u = c.unicode();
        if (u < 0x21 || u > 0x7E) return false; // printable ASCII only, no spaces/controls
    }
    return true;
}

bool isSafeHost(const QString &host) {
    if (host.size() > 63) return false;
    for (const QChar c : host) {
        if (!(c.isLetterOrNumber() && c.unicode() < 0x80) && c != QLatin1Char('.') &&
            c != QLatin1Char('-') && c != QLatin1Char(':'))
            return false;
    }
    return true;
}
} // namespace

bool SynapseTouchSurfaceAdapter::createPairInvite(const QString &host, int port, const QString &label) {
    const QString cleanHost = host.trimmed();
    const QString cleanLabel = label.trimmed();
    if (!isSafeHost(cleanHost) || port < 0 || port > 65535 || !isSafeBoundedText(cleanLabel, 31)) {
        setError(QStringLiteral("invalid-invite-request"));
        return false;
    }
    QStringList args = {QStringLiteral("trust"), QStringLiteral("invite"),
                        QStringLiteral("--qr"), QStringLiteral("svg"),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (!cleanHost.isEmpty()) args << QStringLiteral("--host") << cleanHost;
    if (port > 0) args << QStringLiteral("--port") << QString::number(port);
    if (!cleanLabel.isEmpty()) args << QStringLiteral("--label") << cleanLabel;
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    const QString uri = doc.value(QStringLiteral("uri")).toString();
    const QString svg = doc.value(QStringLiteral("qrSvg")).toString();
    if (doc.value(QStringLiteral("schema")).toString() != QStringLiteral("synapse.continuity.pair-invite/v1") ||
        !isSafePairUri(uri) || !svg.startsWith(QStringLiteral("<svg"))) {
        setError(QStringLiteral("backend-schema-incompatible"));
        return false;
    }
    m_pairInviteUri = uri;
    m_pairInviteQrDataUri = QStringLiteral("data:image/svg+xml;base64,") +
                            QString::fromLatin1(svg.toUtf8().toBase64());
    emit pairingChanged();
    setStatus(QStringLiteral("pair-invite-ready"));
    return true;
}

bool SynapseTouchSurfaceAdapter::acceptPairUri(const QString &uri, const QString &label) {
    const QString cleanUri = uri.trimmed();
    const QString cleanLabel = label.trimmed();
    if (!isSafePairUri(cleanUri) || !isSafeBoundedText(cleanLabel, 64)) {
        setError(QStringLiteral("invalid-pair-uri"));
        return false;
    }
    QStringList args = {QStringLiteral("trust"), QStringLiteral("accept-uri"),
                        QStringLiteral("--uri"), cleanUri,
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (!cleanLabel.isEmpty()) args << QStringLiteral("--label") << cleanLabel;
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    if (doc.value(QStringLiteral("status")).toString() != QStringLiteral("trusted")) {
        setError(doc.value(QStringLiteral("reason"), QStringLiteral("pair-uri-rejected")).toString());
        return false;
    }
    m_lastPairSas = doc.value(QStringLiteral("sas")).toString();
    m_lastPairedPeerId = doc.value(QStringLiteral("peerId")).toString();
    emit pairingChanged();
    setStatus(QStringLiteral("peer-paired"));
    refreshFleet();
    (void)refreshPeerGrants(m_lastPairedPeerId);
    return true;
}

bool SynapseTouchSurfaceAdapter::refreshPeerGrants(const QString &peerId) {
    if (!isValidPeerId(peerId)) {
        setError(QStringLiteral("invalid-peer-id"));
        return false;
    }
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("grants"), QStringLiteral("list"),
                         QStringLiteral("--peer"), peerId,
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &doc)) {
        return false;
    }
    QVariantMap grants;
    const QVariantList peers = doc.value(QStringLiteral("peers")).toList();
    for (const QVariant &p : peers) {
        const QVariantMap pm = p.toMap();
        if (pm.value(QStringLiteral("peerId")).toString() == peerId) {
            grants = pm.value(QStringLiteral("grants")).toMap();
            break;
        }
    }
    m_peerGrants = grants;
    m_peerGrantsPeerId = peerId;
    emit pairingChanged();
    return true;
}

bool SynapseTouchSurfaceAdapter::setPeerGrant(const QString &peerId, const QString &scope,
                                              bool allowed, int ttlSeconds) {
    if (!isValidPeerId(peerId) || !isKnownGrantScope(scope) || ttlSeconds < 0 ||
        ttlSeconds > 31536000) {
        setError(QStringLiteral("invalid-grant-request"));
        return false;
    }
    QStringList args = {QStringLiteral("grants"), QStringLiteral("set"),
                        QStringLiteral("--peer"), peerId,
                        QStringLiteral("--scope"), scope,
                        allowed ? QStringLiteral("--allow") : QStringLiteral("--deny"),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (allowed && ttlSeconds > 0) args << QStringLiteral("--ttl") << QString::number(ttlSeconds);
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(allowed ? QStringLiteral("grant-allowed") : QStringLiteral("grant-denied"));
    return refreshPeerGrants(peerId);
}

bool SynapseTouchSurfaceAdapter::revokeTrustedPeer(const QString &peerId) {
    if (!isValidPeerId(peerId)) {
        setError(QStringLiteral("invalid-peer-id"));
        return false;
    }
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("trust"), QStringLiteral("revoke"),
                         QStringLiteral("--peer"), peerId,
                         QStringLiteral("--format"), QStringLiteral("json")},
                        &doc)) {
        return false;
    }
    setStatus(QStringLiteral("peer-revoked"));
    refreshFleet();
    return true;
}

bool SynapseTouchSurfaceAdapter::sendRingToEndpoint(const QString &host, int port,
                                                    const QString &note, bool requireCrypto) {
    if (!isValidHostLiteral(host, port) || !isSafeBoundedText(note, 160)) {
        setError(QStringLiteral("invalid-ring-request"));
        return false;
    }
    QStringList args = {QStringLiteral("ring"), QStringLiteral("send"),
                        host, QString::number(port),
                        QStringLiteral("--format"), QStringLiteral("json")};
    if (!note.isEmpty()) args << QStringLiteral("--note") << note;
    if (requireCrypto) args << QStringLiteral("--crypto");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    setStatus(QStringLiteral("ring-sent"));
    return true;
}

void SynapseTouchSurfaceAdapter::setClipboardSearchQuery(const QString &query) {
    if (m_clipboardSearchQuery == query) return;
    m_clipboardSearchQuery = query;
    refreshClipboardHistory();
}

void SynapseTouchSurfaceAdapter::setClipboardKindFilter(const QString &kind) {
    const QString k = kind.isEmpty() ? QStringLiteral("all") : kind;
    if (m_clipboardKindFilter == k) return;
    m_clipboardKindFilter = k;
    refreshClipboardHistory();
}

bool SynapseTouchSurfaceAdapter::refreshClipboardHistory() {
    QStringList args{QStringLiteral("clipboard"), QStringLiteral("history"),
                     QStringLiteral("list"), QStringLiteral("--include-preview"),
                     QStringLiteral("--format"), QStringLiteral("json")};
    if (!m_clipboardSearchQuery.trimmed().isEmpty()) {
        args << QStringLiteral("--query") << m_clipboardSearchQuery.trimmed();
    }
    if (!m_clipboardKindFilter.isEmpty() && m_clipboardKindFilter != QLatin1String("all")) {
        args << QStringLiteral("--kind") << m_clipboardKindFilter;
    }
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) {
        m_clipboardHistory.clear();
        emit clipboardHistoryChanged();
        return false;
    }
    m_clipboardHistory = doc.value(QStringLiteral("items")).toList();
    setError(QString());
    if (!m_loaded) {
        m_loaded = true;
        emit stateChanged();
    }
    emit clipboardHistoryChanged();
    return true;
}

QString SynapseTouchSurfaceAdapter::readClipboardItemFullText(const QString &id) const {
    if (id.isEmpty()) return QString();
    QVariantMap found;
    for (const QVariant &v : m_clipboardHistory) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() == id) {
            found = m;
            break;
        }
    }
    if (found.isEmpty()) return QString();
    if (found.value(QStringLiteral("kind")).toString() == QLatin1String("image")) {
        return QString();
    }
    const QString spoolPath = found.value(QStringLiteral("spoolPath")).toString();
    if (!spoolPath.isEmpty()) {
        QFileInfo fi(spoolPath);
        if (fi.exists() && fi.isFile()) {
            QFile f(spoolPath);
            if (f.open(QIODevice::ReadOnly)) {
                constexpr qint64 kMaxPreviewBytes = 8192;
                const QByteArray bytes = f.read(kMaxPreviewBytes + 1);
                if (bytes.size() > kMaxPreviewBytes) {
                    return QString::fromUtf8(bytes.left(kMaxPreviewBytes)) + QStringLiteral("\n…");
                }
                return QString::fromUtf8(bytes);
            }
        }
    }
    return found.value(QStringLiteral("preview")).toString();
}

bool SynapseTouchSurfaceAdapter::openClipboardItem(const QString &id) {
    if (id.isEmpty()) return false;
    QVariantMap found;
    for (const QVariant &v : m_clipboardHistory) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() == id) {
            found = m;
            break;
        }
    }
    if (found.isEmpty()) {
        setError(QStringLiteral("item-not-found"));
        return false;
    }
    const QString kind = found.value(QStringLiteral("kind")).toString();
    if (kind == QLatin1String("url")) {
        const QString text = readClipboardItemFullText(id).trimmed();
        if (text.size() > 2048 ||
            (!text.startsWith(QLatin1String("http://")) &&
             !text.startsWith(QLatin1String("https://")))) {
            setError(QStringLiteral("item-not-openable"));
            return false;
        }
        for (const QChar c : text) {
            if (c.unicode() < 0x20 || c.unicode() == 0x7F) {
                setError(QStringLiteral("item-not-openable"));
                return false;
            }
        }
        return QDesktopServices::openUrl(QUrl(text));
    }
    if (kind == QLatin1String("image")) {
        const QString spoolPath = found.value(QStringLiteral("spoolPath")).toString();
        if (!spoolPath.isEmpty() && QFileInfo::exists(spoolPath)) {
            return QDesktopServices::openUrl(QUrl::fromLocalFile(spoolPath));
        }
        setError(QStringLiteral("item-not-openable"));
        return false;
    }
    if (kind == QLatin1String("files")) {
        const QString text = readClipboardItemFullText(id);
        const QString firstLine = text.section(QLatin1Char('\n'), 0, 0).trimmed();
        if (firstLine.startsWith(QLatin1String("file://"))) {
            const QString localPath = QUrl(firstLine).toLocalFile();
            if (!localPath.isEmpty() && QFileInfo::exists(localPath)) {
                return QDesktopServices::openUrl(QUrl::fromLocalFile(localPath));
            }
        }
        setError(QStringLiteral("item-not-openable"));
        return false;
    }
    setError(QStringLiteral("item-not-openable"));
    return false;
}

bool SynapseTouchSurfaceAdapter::dispatchCompositorPaste() {
    if (qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE").isEmpty()) {
        return false;
    }
    const QString hyprctl = QStandardPaths::findExecutable(QStringLiteral("hyprctl"));
    if (hyprctl.isEmpty()) {
        return false;
    }
    bool isTerminal = false;
    {
        QProcess winProc;
        winProc.start(hyprctl, {QStringLiteral("-j"), QStringLiteral("activewindow")});
        if (winProc.waitForFinished(1500) && winProc.exitCode() == 0) {
            const QJsonDocument doc = QJsonDocument::fromJson(winProc.readAllStandardOutput());
            const QString cls = doc.object().value(QStringLiteral("class")).toString().toLower();
            static const QStringList kTerminals = {
                QStringLiteral("foot"), QStringLiteral("footclient"),
                QStringLiteral("kitty"), QStringLiteral("alacritty"),
                QStringLiteral("wezterm"), QStringLiteral("org.wezfurlong.wezterm"),
                QStringLiteral("ghostty"), QStringLiteral("com.mitchellh.ghostty"),
                QStringLiteral("konsole"), QStringLiteral("org.gnome.Terminal"),
                QStringLiteral("xterm"), QStringLiteral("urxvt"),
                QStringLiteral("tilix"), QStringLiteral("terminator")
            };
            isTerminal = kTerminals.contains(cls);
        }
    }
    QProcess pasteProc;
    const QString shortcut = isTerminal
        ? QStringLiteral("CTRL SHIFT, V,")
        : QStringLiteral("CTRL, V,");
    pasteProc.start(hyprctl, {QStringLiteral("dispatch"), QStringLiteral("sendshortcut"), shortcut});
    return pasteProc.waitForFinished(1500) && pasteProc.exitCode() == 0;
}

bool SynapseTouchSurfaceAdapter::restoreClipboardItem(const QString &id) {
    if (id.isEmpty()) return false;
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("clipboard"), QStringLiteral("history"),
                         QStringLiteral("restore"), id,
                         QStringLiteral("--format"), QStringLiteral("json")}, &doc)) {
        return false;
    }
    setStatus(QStringLiteral("clipboard-restored"));
    return true;
}

bool SynapseTouchSurfaceAdapter::togglePinClipboardItem(const QString &id, bool pinned) {
    if (id.isEmpty()) return false;
    QStringList args{QStringLiteral("clipboard"), QStringLiteral("history"),
                     QStringLiteral("pin"), id};
    if (!pinned) args << QStringLiteral("--unpin");
    args << QStringLiteral("--format") << QStringLiteral("json");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    return refreshClipboardHistory();
}

bool SynapseTouchSurfaceAdapter::deleteClipboardItem(const QString &id) {
    if (id.isEmpty()) return false;
    QVariantMap doc;
    if (!runBackendJson({QStringLiteral("clipboard"), QStringLiteral("history"),
                         QStringLiteral("delete"), id,
                         QStringLiteral("--format"), QStringLiteral("json")}, &doc)) {
        return false;
    }
    return refreshClipboardHistory();
}

bool SynapseTouchSurfaceAdapter::clearClipboardHistory(bool includePinned) {
    QStringList args{QStringLiteral("clipboard"), QStringLiteral("history"),
                     QStringLiteral("clear")};
    if (includePinned) args << QStringLiteral("--all");
    args << QStringLiteral("--format") << QStringLiteral("json");
    QVariantMap doc;
    if (!runBackendJson(args, &doc)) return false;
    return refreshClipboardHistory();
}
