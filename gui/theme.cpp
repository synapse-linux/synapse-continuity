// SPDX-License-Identifier: MIT
#include "theme.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>

#include <cmath>
#include <utility>

namespace {

constexpr int kThemeTimeoutMs = 1500;
constexpr qint64 kMaxThemeBytes = 32 * 1024;

bool parseHexColor(const QJsonObject &obj, const char *key, QColor *out) {
    const QJsonValue v = obj.value(QLatin1String(key));
    if (!v.isString()) return false;
    const QString s = v.toString();
    static const QRegularExpression hexRe(QStringLiteral("^#[0-9A-Fa-f]{6}$"));
    if (!hexRe.match(s).hasMatch()) return false;
    const QColor c(s);
    if (!c.isValid()) return false;
    *out = c;
    return true;
}

} // namespace

ContinuityTheme::Palette ContinuityTheme::fallbackPalette() {
    return {
        QStringLiteral("tokyo-night"),
        QStringLiteral("Tokyo Night"),
        QColor(QStringLiteral("#1a1b26")),
        QColor(QStringLiteral("#13141c")),
        QColor(QStringLiteral("#24283b")),
        QColor(QStringLiteral("#414868")),
        QColor(QStringLiteral("#7aa2f7")),
        QColor(QStringLiteral("#a9b1d6")),
        QColor(QStringLiteral("#565f89")),
        QColor(QStringLiteral("#f7768e")),
    };
}

ContinuityTheme::ContinuityTheme(QString providerPath, QObject *parent)
    : QObject(parent), m_providerPath(std::move(providerPath)), m_palette(fallbackPalette()) {
    m_reloadTimer.setSingleShot(true);
    m_reloadTimer.setInterval(120);
    connect(&m_reloadTimer, &QTimer::timeout, this, [this]() {
        refreshWatchPaths();
        reload();
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this,
            [this](const QString &) { m_reloadTimer.start(); });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this,
            [this](const QString &) { m_reloadTimer.start(); });
}

QColor ContinuityTheme::translucent(const QColor &color, int alpha) {
    QColor c(color);
    c.setAlpha(alpha);
    return c;
}

QColor ContinuityTheme::contrastingText(const QColor &color) {
    const auto lin = [](double v) {
        return v <= 0.04045 ? (v / 12.92) : std::pow((v + 0.055) / 1.055, 2.4);
    };
    const double lum = 0.2126 * lin(color.redF()) +
                       0.7152 * lin(color.greenF()) +
                       0.0722 * lin(color.blueF());
    const double blackContrast = (lum + 0.05) / 0.05;
    const double whiteContrast = 1.05 / (lum + 0.05);
    return blackContrast >= whiteContrast ? QColor(QStringLiteral("#0d1117"))
                                          : QColor(QStringLiteral("#ffffff"));
}

QColor ContinuityTheme::accentSoft() const { return translucent(m_palette.accent, 48); }
QColor ContinuityTheme::urgentSoft() const { return translucent(m_palette.urgent, 44); }
QColor ContinuityTheme::onAccent() const { return contrastingText(m_palette.accent); }
QColor ContinuityTheme::onUrgent() const { return contrastingText(m_palette.urgent); }

void ContinuityTheme::setFailure(const QString &reasonId) {
    const bool changed = m_providerValid || m_reasonId != reasonId;
    m_providerValid = false;
    m_reasonId = reasonId;
    if (changed) emit statusChanged();
}

bool ContinuityTheme::parsePayload(const QByteArray &payload, Palette *out, QString *reasonOut) {
    if (!out || payload.isEmpty() || payload.size() > kMaxThemeBytes) {
        if (reasonOut) *reasonOut = QStringLiteral("provider-output-invalid");
        return false;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(payload, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (reasonOut) *reasonOut = QStringLiteral("provider-output-invalid");
        return false;
    }
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("schema")).toString() !=
        QLatin1String("synapse.theme.current/v3")) {
        if (reasonOut) *reasonOut = QStringLiteral("provider-contract-mismatch");
        return false;
    }
    const QJsonObject theme = root.value(QStringLiteral("theme")).toObject();
    const QJsonObject pal = theme.value(QStringLiteral("palette")).toObject();
    const QString id = root.value(QStringLiteral("id")).toString();
    if (id.isEmpty() || id.size() > 64 || pal.isEmpty()) {
        if (reasonOut) *reasonOut = QStringLiteral("provider-contract-mismatch");
        return false;
    }

    Palette parsed;
    parsed.id = id;
    parsed.displayName = theme.value(QStringLiteral("name")).toString(id);
    if (!parseHexColor(pal, "background", &parsed.background) ||
        !parseHexColor(pal, "surface", &parsed.surface) ||
        !parseHexColor(pal, "surfaceHover", &parsed.surfaceHover) ||
        !parseHexColor(pal, "border", &parsed.border) ||
        !parseHexColor(pal, "accent", &parsed.accent) ||
        !parseHexColor(pal, "text", &parsed.text) ||
        !parseHexColor(pal, "muted", &parsed.muted) ||
        !parseHexColor(pal, "urgent", &parsed.urgent)) {
        if (reasonOut) *reasonOut = QStringLiteral("provider-contract-mismatch");
        return false;
    }
    *out = parsed;
    return true;
}

bool ContinuityTheme::reload() {
    QFileInfo provider(m_providerPath);
    if (!provider.isAbsolute() || !provider.isFile() || !provider.isExecutable()) {
        /* On Windows, macOS, and non-Synapse Linux distros where /usr/bin/synapse-theme
         * is not installed, check for a portable user theme.json (synapse.theme.current/v3)
         * before falling back to the built-in Tokyo Night palette. */
        if (m_providerPath == QLatin1String("/usr/bin/synapse-theme") || m_providerPath.isEmpty()) {
            const QStringList candidates = {
                QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) +
                    QStringLiteral("/theme.json"),
                QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) +
                    QStringLiteral("/synapse/theme.json"),
            };
            for (const QString &cand : candidates) {
                QFile tf(cand);
                if (tf.exists() && tf.size() > 0 && tf.size() <= kMaxThemeBytes &&
                    tf.open(QIODevice::ReadOnly)) {
                    Palette parsed;
                    QString reason;
                    if (parsePayload(tf.readAll(), &parsed, &reason)) {
                        m_palette = parsed;
                        m_providerValid = true;
                        m_reasonId = QStringLiteral("portable-theme-file");
                        ++m_revision;
                        emit paletteChanged();
                        emit statusChanged();
                        return true;
                    }
                }
            }
        }
        setFailure(QStringLiteral("provider-unavailable"));
        return false;
    }

    QProcess proc;
    QProcessEnvironment env;
    env.insert(QStringLiteral("HOME"), QDir::homePath());
    for (const char *var : {"XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_DIRS"}) {
        const QByteArray v = qgetenv(var);
        if (!v.isEmpty()) env.insert(QString::fromLatin1(var), QString::fromLocal8Bit(v));
    }
    env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
    proc.setProcessEnvironment(env);
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    proc.start(provider.canonicalFilePath(),
               {QStringLiteral("current"), QStringLiteral("--format"), QStringLiteral("json")},
               QIODevice::ReadOnly);
    if (!proc.waitForStarted(500) || !proc.waitForFinished(kThemeTimeoutMs)) {
        proc.kill();
        proc.waitForFinished(250);
        setFailure(QStringLiteral("provider-timeout"));
        return false;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        setFailure(QStringLiteral("provider-failed"));
        return false;
    }
    const QByteArray out = proc.readAllStandardOutput();
    Palette parsed;
    QString reason;
    if (!parsePayload(out, &parsed, &reason)) {
        setFailure(reason);
        return false;
    }

    const bool palChanged =
        parsed.id != m_palette.id || parsed.displayName != m_palette.displayName ||
        parsed.background != m_palette.background || parsed.surface != m_palette.surface ||
        parsed.surfaceHover != m_palette.surfaceHover || parsed.border != m_palette.border ||
        parsed.accent != m_palette.accent || parsed.text != m_palette.text ||
        parsed.muted != m_palette.muted || parsed.urgent != m_palette.urgent;
    const bool statChanged = !m_providerValid || m_reasonId != QLatin1String("provider-ok");

    m_palette = parsed;
    m_providerValid = true;
    m_reasonId = QStringLiteral("provider-ok");
    if (palChanged) {
        ++m_revision;
        emit paletteChanged();
    }
    if (statChanged) emit statusChanged();
    return true;
}

void ContinuityTheme::watchDefaultSessionPaths() {
    m_watchTargets.clear();
    const QString cfgBase = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    const QString stateBase = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation);
    if (!cfgBase.isEmpty()) m_watchTargets.append(cfgBase + QStringLiteral("/synapse"));
    if (!stateBase.isEmpty()) m_watchTargets.append(stateBase + QStringLiteral("/synapse"));
    refreshWatchPaths();
}

void ContinuityTheme::refreshWatchPaths() {
    if (!m_watcher.files().isEmpty()) m_watcher.removePaths(m_watcher.files());
    if (!m_watcher.directories().isEmpty()) m_watcher.removePaths(m_watcher.directories());
    QStringList dirs;
    for (const QString &target : std::as_const(m_watchTargets)) {
        const QFileInfo fi(target);
        if (fi.exists() && fi.isDir() && !dirs.contains(fi.absoluteFilePath())) {
            dirs.append(fi.absoluteFilePath());
        }
        const QString parent = fi.absolutePath();
        if (QFileInfo(parent).isDir() && !dirs.contains(parent)) {
            dirs.append(parent);
        }
    }
    if (!dirs.isEmpty()) m_watcher.addPaths(dirs);
}
