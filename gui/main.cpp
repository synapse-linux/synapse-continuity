// SPDX-License-Identifier: MIT
// Standalone Qt6 host for Synapse Continuity graphical surfaces (Continuity Desktop Panel
// and non-activating Auxiliary Touch Surface) with live Synapse Theme and 64-locale catalogs.
#include "localization.h"
#include "theme.h"
#include "touch_surface_adapter.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#ifdef _WIN32
#include <windows.h>
#endif

static void applyPlatformNonActivatingPolicy(QQuickWindow *win) {
    if (!win) return;
    win->setFlags(win->flags() | Qt::WindowDoesNotAcceptFocus);
#ifdef _WIN32
    HWND hwnd = reinterpret_cast<HWND>(win->winId());
    if (hwnd) {
        LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exStyle | WS_EX_NOACTIVATE | WS_EX_TOPMOST);
    }
#endif
}

static QScreen *findTargetScreen(const QString &screenName) {
    if (screenName.isEmpty()) return nullptr;
    const auto screens = QGuiApplication::screens();
    for (QScreen *scr : screens) {
        if (scr && scr->name().compare(screenName, Qt::CaseInsensitive) == 0) {
            return scr;
        }
    }
    return nullptr;
}

static QString resolveDefaultExecutable(const char *envVar, const QString &baseName,
                                         const QString &posixFallback) {
    const QString fromEnv = qEnvironmentVariable(envVar);
    if (!fromEnv.isEmpty()) return fromEnv;

#ifdef Q_OS_WIN
    const QString fileName = baseName + QStringLiteral(".exe");
#else
    const QString fileName = baseName;
#endif
    const QString sibling = QDir(QCoreApplication::applicationDirPath()).filePath(fileName);
    if (QFileInfo::exists(sibling)) return QFileInfo(sibling).absoluteFilePath();

    const QString inPath = QStandardPaths::findExecutable(baseName);
    if (!inPath.isEmpty()) return inPath;

    return posixFallback;
}

int main(int argc, char *argv[]) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("synapse-continuity-touch"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0-alpha.2"));
    QCoreApplication::setOrganizationName(QStringLiteral("Synapse"));

    QFont uiFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (uiFont.family().isEmpty()) {
        uiFont.setFamily(QStringLiteral("monospace"));
    }
    uiFont.setStyleHint(QFont::Monospace, QFont::PreferMatch);
    uiFont.setFixedPitch(true);
    app.setFont(uiFont);

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Qt6 Cross-Platform Graphical Surface Host for Synapse Continuity"));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption backendOpt(
        QStringLiteral("backend"),
        QStringLiteral("Absolute path to synapse-continuity CLI binary"),
        QStringLiteral("path"),
        resolveDefaultExecutable("SYNAPSE_CONTINUITY_BIN",
                                 QStringLiteral("synapse-continuity"),
                                 QStringLiteral("/usr/bin/synapse-continuity")));
    QCommandLineOption themeProviderOpt(
        QStringLiteral("theme-provider"),
        QStringLiteral("Absolute path to synapse-theme CLI binary"),
        QStringLiteral("path"),
        resolveDefaultExecutable("SYNAPSE_THEME_BIN",
                                 QStringLiteral("synapse-theme"),
                                 QStringLiteral("/usr/bin/synapse-theme")));
    QCommandLineOption stateDirOpt(
        QStringLiteral("state-dir"),
        QStringLiteral("Optional state directory for isolated testing"),
        QStringLiteral("dir"));
    QCommandLineOption surfaceOpt(
        QStringLiteral("surface"),
        QStringLiteral("Surface to host: panel (default), touch, or clipboard"),
        QStringLiteral("kind"),
        QStringLiteral("panel"));
    QCommandLineOption localeOpt(
        QStringLiteral("locale"),
        QStringLiteral("Requested locale from the 64 pinned Synapse locales (fallback en_US)"),
        QStringLiteral("id"));
    QCommandLineOption screenOpt(
        QStringLiteral("screen"),
        QStringLiteral("Optional target monitor/output name (e.g. HDMI-A-2)"),
        QStringLiteral("name"));
    QCommandLineOption fullscreenOpt(
        QStringLiteral("fullscreen"),
        QStringLiteral("Open fullscreen on the selected auxiliary monitor"));
    QCommandLineOption pollOpt(
        QStringLiteral("poll-ms"),
        QStringLiteral("Periodic refresh interval in milliseconds (0 disables)"),
        QStringLiteral("ms"),
        QStringLiteral("2500"));
    QCommandLineOption smokeOpt(
        QStringLiteral("smoke-exit"),
        QStringLiteral("Verify QML load, theme, localization, and initial refresh then exit cleanly"));
    QCommandLineOption screenshotOpt(
        QStringLiteral("screenshot-png"),
        QStringLiteral("Render surface, write PNG screenshot to path, and exit cleanly"),
        QStringLiteral("path"));
    QCommandLineOption shareFileOpt(
        QStringLiteral("share-file"),
        QStringLiteral("Pre-populate the share file draft path (for .desktop Send-To actions)"),
        QStringLiteral("path"));

    parser.addOption(backendOpt);
    parser.addOption(themeProviderOpt);
    parser.addOption(stateDirOpt);
    parser.addOption(surfaceOpt);
    parser.addOption(localeOpt);
    parser.addOption(screenOpt);
    parser.addOption(fullscreenOpt);
    parser.addOption(pollOpt);
    parser.addOption(smokeOpt);
    parser.addOption(screenshotOpt);
    parser.addOption(shareFileOpt);
    parser.process(app);

    const QString surfaceKind = parser.value(surfaceOpt);
    if (surfaceKind != QLatin1String("touch") &&
        surfaceKind != QLatin1String("panel") &&
        surfaceKind != QLatin1String("clipboard")) {
        qCritical("synapse-continuity-touch: --surface must be panel, touch, or clipboard");
        return 2;
    }
    if (surfaceKind == QLatin1String("clipboard")) {
        QGuiApplication::setDesktopFileName(QStringLiteral("synapse-continuity-clipboard"));
    }

    const QString backendPath = parser.value(backendOpt);
    QFileInfo backendInfo(backendPath);
    if (!backendInfo.isAbsolute() || !backendInfo.isFile() || !backendInfo.isExecutable()) {
        qCritical("synapse-continuity-touch: invalid or non-executable --backend: %s",
                  qPrintable(backendPath));
        return 2;
    }

    ContinuityLocalization localization;
    if (!localization.initialize(parser.value(localeOpt))) {
        qCritical("synapse-continuity-touch: failed to initialize 64-locale catalog inventory");
        return 2;
    }

    ContinuityTheme theme(parser.value(themeProviderOpt));
    theme.reload();
    theme.watchDefaultSessionPaths();

    SynapseTouchSurfaceAdapter adapter(backendPath, parser.value(stateDirOpt));
    const bool initialRefreshOk = (surfaceKind == QLatin1String("clipboard"))
        ? adapter.refreshClipboardHistory()
        : adapter.refresh();
    if (!initialRefreshOk && adapter.lastError().isEmpty()) {
        qWarning("synapse-continuity-touch: initial backend refresh returned false without error tag");
    }
    if (parser.isSet(shareFileOpt)) {
        adapter.setDraftFilePath(parser.value(shareFileOpt));
    }

    QQmlApplicationEngine engine;
    QObject::connect(&localization, &ContinuityLocalization::localeChanged,
                     &engine, &QQmlEngine::retranslate);

    bool loadFailed = false;
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
        [&]() {
            loadFailed = true;
            app.exit(3);
        },
        Qt::QueuedConnection);

    QVariantMap initialProps{
        {QStringLiteral("surfaceAdapter"), QVariant::fromValue(&adapter)},
        {QStringLiteral("localization"), QVariant::fromValue(&localization)},
        {QStringLiteral("theme"), QVariant::fromValue(&theme)},
    };
    const QUrl entryUrl = (surfaceKind == QLatin1String("touch"))
        ? QUrl(QStringLiteral("qrc:/gui/TouchHostWindow.qml"))
        : (surfaceKind == QLatin1String("clipboard"))
            ? QUrl(QStringLiteral("qrc:/gui/ClipboardPickerWindow.qml"))
            : QUrl(QStringLiteral("qrc:/gui/PanelHostWindow.qml"));
    if (surfaceKind == QLatin1String("touch")) {
        initialProps.insert(QStringLiteral("fullscreenSurface"), parser.isSet(fullscreenOpt));
    }

    engine.setInitialProperties(initialProps);
    engine.load(entryUrl);

    if (loadFailed || engine.rootObjects().isEmpty()) {
        qCritical("synapse-continuity-touch: failed to instantiate QML surface");
        return 3;
    }

    auto *win = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (!win) {
        qCritical("synapse-continuity-touch: root object is not a QQuickWindow");
        return 3;
    }

    if (QScreen *targetScreen = findTargetScreen(parser.value(screenOpt))) {
        win->setScreen(targetScreen);
        win->setPosition(targetScreen->geometry().topLeft());
        if (parser.isSet(fullscreenOpt)) {
            win->resize(targetScreen->geometry().size());
        }
    }
    if (surfaceKind == QLatin1String("touch")) {
        applyPlatformNonActivatingPolicy(win);
    } else if (surfaceKind == QLatin1String("clipboard")) {
        win->setFlags(win->flags() | Qt::FramelessWindowHint | Qt::Dialog);
    }

    if (parser.isSet(screenshotOpt)) {
        const QString outPng = parser.value(screenshotOpt);
        win->show();
        QTimer::singleShot(180, &app, [win, outPng, &app]() {
            const QImage img = win->grabWindow();
            const bool ok = !img.isNull() && img.save(outPng, "PNG");
            app.exit(ok ? 0 : 4);
        });
        return app.exec();
    }

    if (parser.isSet(smokeOpt)) {
        if (!initialRefreshOk || !adapter.loaded() || !adapter.lastError().isEmpty()) {
            qCritical("synapse-continuity-touch: backend smoke check failed (refreshOk=%d loaded=%d error=%s)",
                      initialRefreshOk ? 1 : 0,
                      adapter.loaded() ? 1 : 0,
                      qPrintable(adapter.lastError()));
            return 5;
        }
        QTimer::singleShot(0, &app, [&]() { app.exit(0); });
        return app.exec();
    }

    bool okPoll = false;
    int pollMs = parser.value(pollOpt).toInt(&okPoll);
    if (surfaceKind != QLatin1String("clipboard") && okPoll && pollMs > 0) {
        /* M03: Prefer persistent non-blocking NDJSON watch stream (0 child processes/min idle);
         * fall back to single-snapshot QTimer only if persistent watcher fails to start. */
        if (!adapter.startReactiveWatch(qBound(250, pollMs, 5000))) {
            if (pollMs < 500) pollMs = 500;
            if (pollMs > 60000) pollMs = 60000;
            auto *timer = new QTimer(&app);
            timer->setInterval(pollMs);
            QObject::connect(timer, &QTimer::timeout, &adapter, &SynapseTouchSurfaceAdapter::refresh);
            timer->start();
        }
    }
    QObject::connect(&app, &QCoreApplication::aboutToQuit,
                     &adapter, &SynapseTouchSurfaceAdapter::stopReactiveWatch);

    return app.exec();
}
