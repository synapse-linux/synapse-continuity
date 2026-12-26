// SPDX-License-Identifier: MIT
// Standalone non-activating Qt6 host for Synapse Continuity Touch Auxiliary Surface.
#include "touch_surface_adapter.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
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

int main(int argc, char *argv[]) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("synapse-continuity-touch"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0-alpha.1"));
    QCoreApplication::setOrganizationName(QStringLiteral("Synapse"));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Non-activating Touch Auxiliary Surface for Synapse Continuity"));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption backendOpt(
        QStringLiteral("backend"),
        QStringLiteral("Absolute path to synapse-continuity CLI binary"),
        QStringLiteral("path"),
        qEnvironmentVariable("SYNAPSE_CONTINUITY_BIN",
                             QStringLiteral("/usr/bin/synapse-continuity")));
    QCommandLineOption stateDirOpt(
        QStringLiteral("state-dir"),
        QStringLiteral("Optional state directory for isolated testing"),
        QStringLiteral("dir"));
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
        QStringLiteral("2000"));
    QCommandLineOption smokeOpt(
        QStringLiteral("smoke-exit"),
        QStringLiteral("Verify QML load and initial refresh then exit cleanly"));

    parser.addOption(backendOpt);
    parser.addOption(stateDirOpt);
    parser.addOption(screenOpt);
    parser.addOption(fullscreenOpt);
    parser.addOption(pollOpt);
    parser.addOption(smokeOpt);
    parser.process(app);

    const QString backendPath = parser.value(backendOpt);
    QFileInfo backendInfo(backendPath);
    if (!backendInfo.isAbsolute() || !backendInfo.isFile() || !backendInfo.isExecutable()) {
        qCritical("synapse-continuity-touch: invalid or non-executable --backend: %s",
                  qPrintable(backendPath));
        return 2;
    }

    SynapseTouchSurfaceAdapter adapter(backendPath, parser.value(stateDirOpt));
    adapter.refresh();

    QQmlApplicationEngine engine;
    bool loadFailed = false;
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
        [&]() {
            loadFailed = true;
            app.exit(3);
        },
        Qt::QueuedConnection);

    engine.setInitialProperties(QVariantMap{
        {QStringLiteral("surfaceAdapter"), QVariant::fromValue(&adapter)},
        {QStringLiteral("fullscreenSurface"), parser.isSet(fullscreenOpt)},
    });
    engine.load(QUrl(QStringLiteral("qrc:/gui/TouchHostWindow.qml")));

    if (loadFailed || engine.rootObjects().isEmpty()) {
        qCritical("synapse-continuity-touch: failed to instantiate TouchHostWindow.qml");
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
    applyPlatformNonActivatingPolicy(win);

    if (parser.isSet(smokeOpt)) {
        QTimer::singleShot(0, &app, [&]() { app.exit(0); });
        return app.exec();
    }

    bool okPoll = false;
    int pollMs = parser.value(pollOpt).toInt(&okPoll);
    if (okPoll && pollMs > 0) {
        if (pollMs < 500) pollMs = 500;
        if (pollMs > 60000) pollMs = 60000;
        auto *timer = new QTimer(&app);
        timer->setInterval(pollMs);
        QObject::connect(timer, &QTimer::timeout, &adapter, &SynapseTouchSurfaceAdapter::refresh);
        timer->start();
    }

    return app.exec();
}
