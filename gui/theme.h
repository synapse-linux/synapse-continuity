// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_GUI_THEME_H
#define SYNAPSE_CONTINUITY_GUI_THEME_H

#include <QColor>
#include <QFileSystemWatcher>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

// Owned Qt6 bridge to `synapse-theme current --format json` (synapse.theme.current/v3).
// Matches Synapse / Omarchy active template tokens and reloads live when the user
// switches themes in the desktop session.
class ContinuityTheme final : public QObject {
    Q_OBJECT

    Q_PROPERTY(QString id READ id NOTIFY paletteChanged)
    Q_PROPERTY(QString displayName READ displayName NOTIFY paletteChanged)
    Q_PROPERTY(QColor background READ background NOTIFY paletteChanged)
    Q_PROPERTY(QColor surface READ surface NOTIFY paletteChanged)
    Q_PROPERTY(QColor surfaceHover READ surfaceHover NOTIFY paletteChanged)
    Q_PROPERTY(QColor border READ border NOTIFY paletteChanged)
    Q_PROPERTY(QColor accent READ accent NOTIFY paletteChanged)
    Q_PROPERTY(QColor text READ text NOTIFY paletteChanged)
    Q_PROPERTY(QColor muted READ muted NOTIFY paletteChanged)
    Q_PROPERTY(QColor urgent READ urgent NOTIFY paletteChanged)
    Q_PROPERTY(QColor accentSoft READ accentSoft NOTIFY paletteChanged)
    Q_PROPERTY(QColor urgentSoft READ urgentSoft NOTIFY paletteChanged)
    Q_PROPERTY(QColor onAccent READ onAccent NOTIFY paletteChanged)
    Q_PROPERTY(QColor onUrgent READ onUrgent NOTIFY paletteChanged)
    Q_PROPERTY(QString fontFamily READ fontFamily CONSTANT)
    Q_PROPERTY(int radius READ radius CONSTANT)
    Q_PROPERTY(bool providerValid READ providerValid NOTIFY statusChanged)
    Q_PROPERTY(QString reasonId READ reasonId NOTIFY statusChanged)
    Q_PROPERTY(quint64 revision READ revision NOTIFY paletteChanged)

public:
    struct Palette {
        QString id;
        QString displayName;
        QColor background;
        QColor surface;
        QColor surfaceHover;
        QColor border;
        QColor accent;
        QColor text;
        QColor muted;
        QColor urgent;
    };

    explicit ContinuityTheme(QString providerPath = QStringLiteral("/usr/bin/synapse-theme"),
                             QObject *parent = nullptr);

    QString id() const { return m_palette.id; }
    QString displayName() const { return m_palette.displayName; }
    QColor background() const { return m_palette.background; }
    QColor surface() const { return m_palette.surface; }
    QColor surfaceHover() const { return m_palette.surfaceHover; }
    QColor border() const { return m_palette.border; }
    QColor accent() const { return m_palette.accent; }
    QColor text() const { return m_palette.text; }
    QColor muted() const { return m_palette.muted; }
    QColor urgent() const { return m_palette.urgent; }
    QColor accentSoft() const;
    QColor urgentSoft() const;
    QColor onAccent() const;
    QColor onUrgent() const;
    QString fontFamily() const { return QStringLiteral("monospace"); }
    int radius() const { return 8; }
    bool providerValid() const { return m_providerValid; }
    QString reasonId() const { return m_reasonId; }
    quint64 revision() const { return m_revision; }

    Q_INVOKABLE bool reload();
    void watchDefaultSessionPaths();

signals:
    void paletteChanged();
    void statusChanged();

private:
    static Palette fallbackPalette();
    static bool parsePayload(const QByteArray &payload, Palette *out, QString *reasonOut);
    static QColor contrastingText(const QColor &color);
    static QColor translucent(const QColor &color, int alpha);
    void setFailure(const QString &reasonId);
    void refreshWatchPaths();

    QString m_providerPath;
    QStringList m_watchTargets;
    Palette m_palette;
    bool m_providerValid = false;
    QString m_reasonId = QStringLiteral("provider-unavailable");
    quint64 m_revision = 0;
    QFileSystemWatcher m_watcher;
    QTimer m_reloadTimer;
};

#endif
