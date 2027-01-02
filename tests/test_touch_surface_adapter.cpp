// SPDX-License-Identifier: MIT
#include "localization.h"
#include "theme.h"
#include "touch_surface_adapter.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

class TestTouchSurfaceAdapter : public QObject {
    Q_OBJECT

private:
    QString m_cliBin;
    QString m_daemonBin;
    QString m_exampleProfile;

    static quint16 pickFreeLocalPort() {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return 0;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        socklen_t len = sizeof(addr);
        quint16 port = 0;
        if (::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0 &&
            ::getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len) == 0) {
            port = ntohs(addr.sin_port);
        }
        ::close(fd);
        return port;
    }

    bool runCli(const QString &stateDir, const QString &peerId, const QStringList &args,
                QByteArray *stdoutOut = nullptr, const QString &socketPath = QString()) {
        QProcess p;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        env.insert(QStringLiteral("SYNAPSE_CONTINUITY_STATE_DIR"), stateDir);
        if (!peerId.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_PEER_ID"), peerId);
        if (!socketPath.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_SOCKET"), socketPath);
        p.setProcessEnvironment(env);
        p.start(m_cliBin, args);
        if (!p.waitForFinished(10000)) return false;
        if (stdoutOut) *stdoutOut = p.readAllStandardOutput();
        return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    }

private slots:
    void initTestCase() {
        m_cliBin = qEnvironmentVariable("SYNAPSE_TEST_CLI_BIN");
        m_daemonBin = qEnvironmentVariable("SYNAPSE_TEST_DAEMON_BIN");
        m_exampleProfile = qEnvironmentVariable("SYNAPSE_TEST_EXAMPLE_PROFILE");
        QVERIFY2(!m_cliBin.isEmpty(), "SYNAPSE_TEST_CLI_BIN required");
        QVERIFY2(!m_exampleProfile.isEmpty(), "SYNAPSE_TEST_EXAMPLE_PROFILE required");
    }

    void testLocalization64CatalogsFallbackAndRtl() {
        ContinuityLocalization loc;
        QVERIFY(loc.initialize(QStringLiteral("en_US")));
        QCOMPARE(loc.availableLocales().size(), 64);
        QCOMPARE(loc.localeId(), QStringLiteral("en_US"));
        QVERIFY(!loc.rightToLeft());
        QVERIFY(loc.setLocale(QStringLiteral("en_US")));
        QCOMPARE(loc.text("continuity.tab.quickShare"), QStringLiteral("Clipboard & Files"));

        // Italian complete catalog resolves Italian translation and maps "it" -> "it_IT"
        QVERIFY(loc.setLocale(QStringLiteral("it")));
        QCOMPARE(loc.localeId(), QStringLiteral("it_IT"));
        QVERIFY(!loc.rightToLeft());
        QCOMPARE(loc.text("continuity.tab.quickShare"), QStringLiteral("Appunti e File"));

        // RTL locales (ar, fa, he) enable rightToLeft while falling back per-message to en_US
        for (const QString &rtl : {QStringLiteral("ar"), QStringLiteral("fa"), QStringLiteral("he")}) {
            QVERIFY(loc.setLocale(rtl));
            QCOMPARE(loc.localeId(), rtl);
            QVERIFY(loc.rightToLeft());
            QCOMPARE(loc.text("continuity.tab.quickShare"), QStringLiteral("Clipboard & Files"));
        }

        // Every one of the 64 pinned locales must exist as an embedded .qm and load cleanly
        for (const QString &pinned : loc.availableLocales()) {
            QVERIFY2(QFile::exists(QStringLiteral(":/i18n/synapse-continuity_%1.qm").arg(pinned)),
                     qPrintable(pinned));
            QVERIFY2(loc.setLocale(pinned), qPrintable(pinned));
            QCOMPARE(loc.localeId(), pinned);
            QVERIFY(!loc.text("continuity.window.panelTitle").isEmpty());
        }

        // Unknown or malformed locale strings fall back deterministically to en_US
        QVERIFY(loc.setLocale(QStringLiteral("zz_ZZ.UTF-8")));
        QCOMPARE(loc.localeId(), QStringLiteral("en_US"));
        QVERIFY(!loc.rightToLeft());
        QVERIFY(loc.setLocale(QStringLiteral("bad;rm -rf /")));
        QCOMPARE(loc.localeId(), QStringLiteral("en_US"));
    }

    void testSynapseThemeProviderAndFallback() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ContinuityTheme missing(QStringLiteral("/nonexistent/synapse-theme"));
        QVERIFY(!missing.reload());
        QVERIFY(!missing.providerValid());
        QCOMPARE(missing.id(), QStringLiteral("tokyo-night"));
        QCOMPARE(missing.fontFamily(), QStringLiteral("monospace"));

        const QString fakeBin = tmp.filePath(QStringLiteral("fake-synapse-theme.sh"));
        QFile f(fakeBin);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("#!/bin/sh\n"
                "cat <<'EOF'\n"
                "{\"schema\":\"synapse.theme.current/v3\",\"id\":\"catppuccin-mocha\","
                "\"theme\":{\"id\":\"catppuccin-mocha\",\"name\":\"Catppuccin Mocha\","
                "\"description\":\"Test\",\"source\":\"omarchy-mit\",\"preview\":\"\","
                "\"wallpaper\":\"\",\"backgrounds\":[],"
                "\"palette\":{\"background\":\"#1e1e2e\",\"surface\":\"#181825\","
                "\"surfaceHover\":\"#313244\",\"border\":\"#45475a\",\"accent\":\"#cba6f7\","
                "\"text\":\"#cdd6f4\",\"muted\":\"#6c7086\",\"urgent\":\"#f38ba8\"}}}\n"
                "EOF\n");
        f.close();
        QVERIFY(QFile::setPermissions(fakeBin,
                                      QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

        ContinuityTheme live(fakeBin);
        QVERIFY(live.reload());
        QVERIFY(live.providerValid());
        QCOMPARE(live.id(), QStringLiteral("catppuccin-mocha"));
        QCOMPARE(live.displayName(), QStringLiteral("Catppuccin Mocha"));
        QCOMPARE(live.accent(), QColor(QStringLiteral("#cba6f7")));

        SynapseTouchSurfaceAdapter helper(m_cliBin);
        QCOMPARE(helper.fileIconKind(QString(), QStringLiteral("text/plain"), false), QStringLiteral("clipboard"));
        QCOMPARE(helper.fileIconKind(QStringLiteral("Docs"), QString(), true), QStringLiteral("folder"));
        QCOMPARE(helper.fileIconKind(QStringLiteral("report.pdf"), QStringLiteral("application/pdf")), QStringLiteral("file-pdf"));
        QCOMPARE(helper.fileIconKind(QStringLiteral("photo.webp"), QStringLiteral("image/webp")), QStringLiteral("file-image"));
        QCOMPARE(helper.fileIconKind(QStringLiteral("backup.tar.zst"), QStringLiteral("application/zstd")), QStringLiteral("file-archive"));
        QCOMPARE(helper.fileIconKind(QStringLiteral("main.cpp"), QStringLiteral("text/plain")), QStringLiteral("file-code"));
        QCOMPARE(helper.fileIconKind(QStringLiteral("notes.md"), QStringLiteral("text/markdown")), QStringLiteral("file-doc"));
    }

    void testTouchPolicyPowerAndInputLease() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString sdir = tmp.filePath(QStringLiteral("state"));

        QVERIFY(runCli(sdir, QString(), {
            QStringLiteral("display"), QStringLiteral("register"),
            QStringLiteral("--id"), QStringLiteral("HDMI-A-2"),
            QStringLiteral("--touch"), QStringLiteral("usb:04f3:2a1c"),
            QStringLiteral("--width"), QStringLiteral("1920"),
            QStringLiteral("--height"), QStringLiteral("1080"),
            QStringLiteral("--refresh"), QStringLiteral("60"),
            QStringLiteral("--label"), QStringLiteral("Desk Touch 14"),
        }));

        SynapseTouchSurfaceAdapter adapter(m_cliBin, sdir);
        QVERIFY(adapter.refresh());
        QVERIFY(adapter.loaded());
        QCOMPARE(adapter.surfaceApi(), QStringLiteral("synapse.continuity.panel/v1"));
        QVERIFY(adapter.configured());
        QCOMPARE(adapter.displayId(), QStringLiteral("HDMI-A-2"));
        QCOMPARE(adapter.displayLabel(), QStringLiteral("Desk Touch 14"));
        QCOMPARE(adapter.powerState(), QStringLiteral("active"));
        QVERIFY(adapter.touchOnlyActive());
        QVERIFY(!adapter.pointerEnabled());
        QVERIFY(!adapter.keyboardEnabled());

        // Explicitly grant opt-in pointer/keyboard lease
        QVERIFY(adapter.requestInputLease(true, false, 120));
        QVERIFY(!adapter.touchOnlyActive());
        QVERIFY(adapter.pointerEnabled());
        QVERIFY(!adapter.keyboardEnabled());
        QVERIFY(adapter.leaseExpiresAt() > 0);

        // Sleeping auxiliary display drops pointer lease automatically
        QVERIFY(adapter.setPowerState(QStringLiteral("sleep"), 0));
        QCOMPARE(adapter.powerState(), QStringLiteral("sleep"));
        QCOMPARE(adapter.brightness(), 0);
        QVERIFY(adapter.touchOnlyActive());
        QVERIFY(!adapter.pointerEnabled());

        // Touch wake restores active state WITHOUT re-enabling pointer/keyboard
        QVERIFY(adapter.touchWake());
        QCOMPARE(adapter.powerState(), QStringLiteral("active"));
        QVERIFY(adapter.touchOnlyActive());
    }

    void testCompanionDashboardsAndManualPin() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString sdir = tmp.filePath(QStringLiteral("state"));

        QVERIFY(runCli(sdir, QString(), {
            QStringLiteral("display"), QStringLiteral("dashboard"), QStringLiteral("install"),
            QStringLiteral("--file"), m_exampleProfile,
        }));

        const QString defPath = tmp.filePath(QStringLiteral("default.json"));
        QFile f(defPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"schema\":\"synapse.continuity.touch-dashboard/v1\",\"id\":\"default\","
                "\"title\":\"Desktop Deck\",\"focusPolicy\":\"non-activating\","
                "\"match\":{\"priority\":10},\"grid\":{\"columns\":4,\"rows\":2},"
                "\"widgets\":[{\"id\":\"w1\",\"kind\":\"note\",\"title\":\"Notes\","
                "\"col\":0,\"row\":0,\"colSpan\":2,\"rowSpan\":2,\"items\":[\"Ready\"]}]}");
        f.close();
        QVERIFY(runCli(sdir, QString(), {
            QStringLiteral("display"), QStringLiteral("dashboard"), QStringLiteral("install"),
            QStringLiteral("--file"), defPath,
        }));

        SynapseTouchSurfaceAdapter adapter(m_cliBin, sdir);
        QVERIFY(adapter.resolveForContext(QStringLiteral("mmorpg-client.exe"), QString()));
        QCOMPARE(adapter.activeProfileId(), QStringLiteral("mmorpg-companion"));
        QCOMPARE(adapter.resolveReason(), QStringLiteral("process-match"));
        QCOMPARE(adapter.activeWidgets().size(), 6);
        QCOMPARE(adapter.gridColumns(), 6);

        QVERIFY(adapter.activateDashboard(QStringLiteral("default")));
        QVERIFY(adapter.manualPin());
        QCOMPARE(adapter.activeProfileId(), QStringLiteral("default"));
        QCOMPARE(adapter.resolveReason(), QStringLiteral("manual-pin"));

        QVERIFY(adapter.setAutoDashboard());
        QVERIFY(!adapter.manualPin());
        QCOMPARE(adapter.activeProfileId(), QStringLiteral("mmorpg-companion"));
    }

    void testFleetAndSuiteQuickShareHandoffRingMedia() {
        if (m_daemonBin.isEmpty()) QSKIP("daemon binary not provided");
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dirA = tmp.filePath(QStringLiteral("peer-a"));
        const QString dirB = tmp.filePath(QStringLiteral("peer-b"));
        const QString sockA = tmp.filePath(QStringLiteral("a-none.sock"));
        const QString sockB = tmp.filePath(QStringLiteral("b.sock"));
        const quint16 port = pickFreeLocalPort();
        QVERIFY(port > 0);

        QByteArray outA, outB;
        QVERIFY(runCli(dirA, QStringLiteral("peer-alpha0000001"),
                       {QStringLiteral("identity"), QStringLiteral("--format"), QStringLiteral("json")}, &outA, sockA));
        QVERIFY(runCli(dirB, QStringLiteral("peer-beta00000002"),
                       {QStringLiteral("identity"), QStringLiteral("--format"), QStringLiteral("json")}, &outB, sockB));
        const QString pubA = QJsonDocument::fromJson(outA).object().value(QStringLiteral("pubkeyHex")).toString();
        const QString pubB = QJsonDocument::fromJson(outB).object().value(QStringLiteral("pubkeyHex")).toString();

        QVERIFY(runCli(dirA, QStringLiteral("peer-alpha0000001"),
                       {QStringLiteral("trust"), QStringLiteral("add"),
                        QStringLiteral("--peer"), QStringLiteral("peer-beta00000002"),
                        QStringLiteral("--pubkey"), pubB}, nullptr, sockA));
        QVERIFY(runCli(dirB, QStringLiteral("peer-beta00000002"),
                       {QStringLiteral("trust"), QStringLiteral("add"),
                        QStringLiteral("--peer"), QStringLiteral("peer-alpha0000001"),
                        QStringLiteral("--pubkey"), pubA}, nullptr, sockB));

        QProcess daemon;
        QProcessEnvironment envB = QProcessEnvironment::systemEnvironment();
        envB.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        envB.insert(QStringLiteral("SYNAPSE_CONTINUITY_STATE_DIR"), dirB);
        envB.insert(QStringLiteral("SYNAPSE_CONTINUITY_PEER_ID"), QStringLiteral("peer-beta00000002"));
        envB.insert(QStringLiteral("SYNAPSE_CONTINUITY_SOCKET"), sockB);
        daemon.setProcessEnvironment(envB);
        daemon.start(m_daemonBin, {
            QStringLiteral("--socket"), sockB,
            QStringLiteral("--tcp-port"), QString::number(port),
            QStringLiteral("--bind"), QStringLiteral("127.0.0.1"),
            QStringLiteral("--mdns"), QStringLiteral("off"),
            QStringLiteral("--crypto"), QStringLiteral("required"),
        });
        QVERIFY(daemon.waitForStarted(5000));
        QVERIFY(daemon.waitForReadyRead(5000));
        (void)daemon.readLine();

        // 1. Send encrypted device status from A -> B
        QVERIFY(runCli(dirA, QStringLiteral("peer-alpha0000001"), {
            QStringLiteral("ntransport"), QStringLiteral("send"), QStringLiteral("--crypto"),
            QStringLiteral("127.0.0.1"), QString::number(port), QStringLiteral("--device"),
        }, nullptr, sockA));
        QVERIFY(daemon.waitForReadyRead(5000));
        (void)daemon.readLine();

        SynapseTouchSurfaceAdapter adapterA(m_cliBin, dirA);
        adapterA.setSocketPath(sockA);
        adapterA.setPeerIdOverride(QStringLiteral("peer-alpha0000001"));
        SynapseTouchSurfaceAdapter adapterB(m_cliBin, dirB);
        adapterB.setSocketPath(sockB);
        adapterB.setPeerIdOverride(QStringLiteral("peer-beta00000002"));

        adapterB.setSelectedMode(QStringLiteral("fleet"));
        QCOMPARE(adapterB.selectedMode(), QStringLiteral("fleet"));
        QVERIFY(adapterB.refresh());
        QCOMPARE(adapterB.verifiedPeerCount(), 1);
        QCOMPARE(adapterB.remotePeers().size(), 1);
        QCOMPARE(adapterB.selectedPeerId(), QStringLiteral("peer-alpha0000001"));

        // 2. Quick Share encrypted file transfer + two-step consent latch
        const QString srcFile = tmp.filePath(QStringLiteral("quick-share.txt"));
        const QByteArray payload("SYNAPSE-GRAPHICAL-PLUGIN-SUITE-PAYLOAD\n");
        {
            QFile sf(srcFile);
            QVERIFY(sf.open(QIODevice::WriteOnly));
            QCOMPARE(sf.write(payload), payload.size());
        }
        QVERIFY(adapterA.sendFileToEndpoint(QStringLiteral("127.0.0.1"), port, srcFile, true));
        QVERIFY(daemon.waitForReadyRead(5000));
        (void)daemon.readLine();

        QVERIFY(adapterB.refresh());
        QCOMPARE(adapterB.pendingTransferCount(), 1);
        const QString trxId = adapterB.pendingTransfers().first().toMap().value(QStringLiteral("id")).toString();
        const QString destFile = tmp.filePath(QStringLiteral("saved-quick-share.txt"));

        // Staging consent blocks requestHide()/requestUnload(); cancelling preserves transfer
        QVERIFY(adapterB.stageTransferSave(trxId, destFile));
        QVERIFY(adapterB.confirmationPending());
        QVERIFY(!adapterB.requestHide());
        QVERIFY(!adapterB.requestUnload());
        adapterB.cancelStagedAction();
        QVERIFY(!adapterB.confirmationPending());
        QVERIFY(adapterB.requestHide());
        QVERIFY(!QFile::exists(destFile));

        // Confirming staged action verifies SHA-256 via broker and writes destination file
        QVERIFY(adapterB.stageTransferSave(trxId, destFile));
        QVERIFY(adapterB.confirmStagedAction());
        QVERIFY(!adapterB.confirmationPending());
        QFile rf(destFile);
        QVERIFY(rf.open(QIODevice::ReadOnly));
        QCOMPARE(rf.readAll(), payload);

        // 3. Registered Activity Handoff: unsafe URI rejected, valid URI accepted via consent latch
        QVERIFY(!adapterA.sendHandoffToEndpoint(QStringLiteral("127.0.0.1"), port,
                                                QStringLiteral("org.synapse.files"),
                                                QStringLiteral("javascript:alert(1)"),
                                                QStringLiteral("Bad"), 120, true));
        QCOMPARE(adapterA.lastError(), QStringLiteral("invalid-handoff-request"));

        QVERIFY(adapterA.sendHandoffToEndpoint(QStringLiteral("127.0.0.1"), port,
                                               QStringLiteral("org.synapse.files"),
                                               QStringLiteral("https://synapse-linux.github.io/docs"),
                                               QStringLiteral("Docs"), 180, true));
        QVERIFY(daemon.waitForReadyRead(5000));
        (void)daemon.readLine();

        QVERIFY(adapterB.refreshSuite());
        QCOMPARE(adapterB.handoffOfferCount(), 1);
        const QString hid = adapterB.handoffOffers().first().toMap().value(QStringLiteral("id")).toString();

        // Stage handoff confirmation, switch mode/tab, confirm latch survives navigation
        QVERIFY(adapterB.stageHandoffAccept(hid, false));
        adapterB.setSelectedMode(QStringLiteral("suite"));
        adapterB.setSelectedSuiteTab(QStringLiteral("ring"));
        QVERIFY(adapterB.confirmationPending());
        QVERIFY(adapterB.confirmStagedAction());
        QCOMPARE(adapterB.handoffOfferCount(), 0);

        // 4. Opt-in Peer Attention Ring + Media Snapshot
        QVERIFY(!adapterB.ringArmed());
        QVERIFY(adapterB.armRing(600, true));
        QVERIFY(adapterB.ringArmed());
        QVERIFY(adapterA.sendRingToEndpoint(QStringLiteral("127.0.0.1"), port,
                                            QStringLiteral("Locate Z13"), true));
        QVERIFY(daemon.waitForReadyRead(5000));
        (void)daemon.readLine();
        QVERIFY(adapterB.refreshSuite());
        QCOMPARE(adapterB.ringEventCount(), 1);
        QVERIFY(adapterB.disarmRing());
        QVERIFY(!adapterB.ringArmed());

        // Media snapshot from A -> B (isolated empty session bus on A yields 0 players cleanly)
        QVERIFY(runCli(dirA, QStringLiteral("peer-alpha0000001"), {
            QStringLiteral("media"), QStringLiteral("send"),
            QStringLiteral("127.0.0.1"), QString::number(port),
            QStringLiteral("--crypto"), QStringLiteral("--format"), QStringLiteral("json"),
        }, nullptr, sockA));
        QVERIFY(daemon.waitForReadyRead(5000));
        (void)daemon.readLine();
        QVERIFY(adapterB.refreshSuite());
        QCOMPARE(adapterB.peerMediaCount(), 1);

        daemon.terminate();
        daemon.waitForFinished(5000);
    }

    void testGraphicalPairingQrAndCapabilityGrantsM04() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dirA = tmp.filePath(QStringLiteral("pair-a"));
        const QString dirB = tmp.filePath(QStringLiteral("pair-b"));
        SynapseTouchSurfaceAdapter a(m_cliBin, dirA);
        a.setSocketPath(tmp.filePath(QStringLiteral("a.sock")));
        a.setPeerIdOverride(QStringLiteral("peer-qralpha00001"));
        SynapseTouchSurfaceAdapter b(m_cliBin, dirB);
        b.setSocketPath(tmp.filePath(QStringLiteral("b.sock")));
        b.setPeerIdOverride(QStringLiteral("peer-qrbeta000002"));

        // Hostile inputs are refused before any backend process is spawned.
        const int spawnedBefore = a.processesSpawnedTotal();
        QVERIFY(!a.createPairInvite(QStringLiteral("evil;rm -rf"), 52419, QString()));
        QVERIFY(!a.acceptPairUri(QStringLiteral("javascript:alert(1)")));
        QVERIFY(!a.acceptPairUri(QStringLiteral("synapse://pair/v1?p=peer-x&l=a b")));
        QVERIFY(!a.setPeerGrant(QStringLiteral("peer-qrbeta000002"), QStringLiteral("root"), true));
        QCOMPARE(a.processesSpawnedTotal(), spawnedBefore);

        QVERIFY(a.createPairInvite(QStringLiteral("127.0.0.1"), 52419, QStringLiteral("Desk")));
        QVERIFY(a.pairInviteUri().startsWith(QStringLiteral("synapse://pair/v1?p=peer-qralpha00001")));
        QVERIFY(a.pairInviteQrDataUri().startsWith(QStringLiteral("data:image/svg+xml;base64,")));
        QVERIFY(b.createPairInvite());

        // Self-import is rejected; cross-import pairs both sides with identical SAS.
        QVERIFY(!a.acceptPairUri(a.pairInviteUri()));
        QVERIFY(b.acceptPairUri(a.pairInviteUri()));
        QVERIFY(a.acceptPairUri(b.pairInviteUri()));
        QCOMPARE(b.lastPairedPeerId(), QStringLiteral("peer-qralpha00001"));
        QCOMPARE(a.lastPairedPeerId(), QStringLiteral("peer-qrbeta000002"));
        QVERIFY(!a.lastPairSas().isEmpty());
        QCOMPARE(a.lastPairSas(), b.lastPairSas());

        // Default grants: files on, input off; toggling persists through the backend.
        QCOMPARE(a.peerGrantsPeerId(), QStringLiteral("peer-qrbeta000002"));
        QVERIFY(a.peerGrants().value(QStringLiteral("files")).toMap().value(QStringLiteral("effective")).toBool());
        QVERIFY(!a.peerGrants().value(QStringLiteral("input")).toMap().value(QStringLiteral("effective")).toBool());
        QVERIFY(a.setPeerGrant(QStringLiteral("peer-qrbeta000002"), QStringLiteral("files"), false));
        QVERIFY(!a.peerGrants().value(QStringLiteral("files")).toMap().value(QStringLiteral("effective")).toBool());
        QVERIFY(a.setPeerGrant(QStringLiteral("peer-qrbeta000002"), QStringLiteral("input"), true, 600));
        const QVariantMap input = a.peerGrants().value(QStringLiteral("input")).toMap();
        QVERIFY(input.value(QStringLiteral("effective")).toBool());
        QVERIFY(input.value(QStringLiteral("expiresAt")).toLongLong() > 0);

        // Revoking trust revokes every grant.
        QVERIFY(a.revokeTrustedPeer(QStringLiteral("peer-qrbeta000002")));
        QVERIFY(a.refreshPeerGrants(QStringLiteral("peer-qrbeta000002")));
        for (const QVariant &g : a.peerGrants()) {
            QVERIFY(!g.toMap().value(QStringLiteral("effective")).toBool());
        }
    }

    void testReactiveWatchAndDynamicCapabilityRegistryV2() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString stateDir = tmp.filePath(QStringLiteral("reactive-state"));
        const QString peerDir = tmp.filePath(QStringLiteral("peer-state"));
        const QString sockPath = tmp.filePath(QStringLiteral("reactive.sock"));

        // Generate identity for a remote peer so we can test dynamic capability transition
        QByteArray peerIdJson;
        QVERIFY(runCli(peerDir, QStringLiteral("peer-gamma0000003"),
                       {QStringLiteral("identity"), QStringLiteral("--format"), QStringLiteral("json")},
                       &peerIdJson));
        const QString peerPub = QJsonDocument::fromJson(peerIdJson).object().value(QStringLiteral("pubkeyHex")).toString();
        QVERIFY(!peerPub.isEmpty());

        SynapseTouchSurfaceAdapter adapter(m_cliBin, stateDir);
        adapter.setSocketPath(sockPath);
        adapter.setPeerIdOverride(QStringLiteral("peer-local0000001"));

        // 1. Measure legacy 15-subprocess refresh vs 1-process aggregated snapshot
        const int beforeLegacy = adapter.processesSpawnedTotal();
        QVERIFY(adapter.refreshLegacyMultiProcess());
        const int legacySpawned = adapter.processesSpawnedTotal() - beforeLegacy;
        QCOMPARE(legacySpawned, 15);

        const int beforeSnapshot = adapter.processesSpawnedTotal();
        QVERIFY(adapter.refresh());
        const int snapshotSpawned = adapter.processesSpawnedTotal() - beforeSnapshot;
        QCOMPARE(snapshotSpawned, 1);
        QVERIFY(adapter.loaded());
        QVERIFY(!adapter.snapshotStale());
        QCOMPARE(adapter.capabilityRegistry().size(), 24);

        // Before pairing any peer, CONT-01 reports userAuthorized=false / no-trusted-peer
        auto findCap = [&](const QString &capId) -> QVariantMap {
            for (const QVariant &v : adapter.capabilityRegistry()) {
                const QVariantMap m = v.toMap();
                if (m.value(QStringLiteral("id")).toString() == capId) return m;
            }
            return {};
        };
        const QVariantMap cont01Before = findCap(QStringLiteral("CONT-01"));
        QCOMPARE(cont01Before.value(QStringLiteral("implemented")).toBool(), true);
        QCOMPARE(cont01Before.value(QStringLiteral("compiled")).toBool(), true);
        QCOMPARE(cont01Before.value(QStringLiteral("userAuthorized")).toBool(), false);
        QCOMPARE(cont01Before.value(QStringLiteral("unavailableReason")).toString(),
                 QStringLiteral("no-trusted-peers"));

        // Pair peer-gamma0000003 and verify CONT-01 dynamically transitions to userAuthorized=true
        QVERIFY(runCli(stateDir, QStringLiteral("peer-local0000001"),
                       {QStringLiteral("trust"), QStringLiteral("add"),
                        QStringLiteral("--peer"), QStringLiteral("peer-gamma0000003"),
                        QStringLiteral("--pubkey"), peerPub}, nullptr, sockPath));
        QVERIFY(adapter.refresh());
        const QVariantMap cont01After = findCap(QStringLiteral("CONT-01"));
        QCOMPARE(cont01After.value(QStringLiteral("userAuthorized")).toBool(), true);
        QCOMPARE(cont01After.value(QStringLiteral("temporarilyUnavailable")).toBool(), false);

        // 2. Start persistent NDJSON watch: 0 extra processes during idle & external state push
        adapter.setSelectedPeerId(QStringLiteral("peer-gamma0000003"));
        adapter.setDraftHandoffUri(QStringLiteral("https://synapse-linux.github.io/preserve-draft"));
        QVERIFY(adapter.startReactiveWatch(120));
        const int afterWatchStart = adapter.processesSpawnedTotal();
        QTest::qWait(450);
        QVERIFY(adapter.watchConnected());
        QCOMPARE(adapter.processesSpawnedTotal(), afterWatchStart);
        QVERIFY(!adapter.ringArmed());

        // Mutate state externally; watch coalesces and pushes snapshot without spawning processes
        QVERIFY(runCli(stateDir, QStringLiteral("peer-local0000001"),
                       {QStringLiteral("ring"), QStringLiteral("arm"),
                        QStringLiteral("--seconds"), QStringLiteral("300")}, nullptr, sockPath));
        QTRY_VERIFY_WITH_TIMEOUT(adapter.ringArmed(), 2500);
        QCOMPARE(adapter.processesSpawnedTotal(), afterWatchStart);
        QCOMPARE(adapter.selectedPeerId(), QStringLiteral("peer-gamma0000003"));
        QCOMPARE(adapter.draftHandoffUri(), QStringLiteral("https://synapse-linux.github.io/preserve-draft"));

        adapter.stopReactiveWatch();
        QVERIFY(!adapter.watchConnected());

        // 3a. Initial failure before any snapshot loads: loaded=false, diagnostic error set
        SynapseTouchSurfaceAdapter failing(QStringLiteral("/nonexistent/synapse-continuity"), stateDir);
        QVERIFY(!failing.refresh());
        QVERIFY(!failing.loaded());
        QCOMPARE(failing.lastError(), QStringLiteral("backend-binary-unavailable"));

        // 3b. Transient backend failure after valid load: snapshotStale=true while preserving last-known-good state
        const QString flakyScript = tmp.filePath(QStringLiteral("flaky-backend.sh"));
        const QString flagFile = tmp.filePath(QStringLiteral("fail-next.flag"));
        {
            QFile sf(flakyScript);
            QVERIFY(sf.open(QIODevice::WriteOnly));
            sf.write(QStringLiteral("#!/bin/sh\nif [ -f \"%1\" ]; then exit 2; fi\nexec \"%2\" \"$@\"\n")
                         .arg(flagFile, m_cliBin)
                         .toUtf8());
            sf.close();
            QVERIFY(QFile::setPermissions(flakyScript,
                                          QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        }
        SynapseTouchSurfaceAdapter resilient(flakyScript, stateDir);
        resilient.setSocketPath(sockPath);
        resilient.setPeerIdOverride(QStringLiteral("peer-local0000001"));
        QVERIFY(resilient.refresh());
        QVERIFY(resilient.loaded());
        QVERIFY(!resilient.snapshotStale());
        QVERIFY(resilient.ringArmed());
        {
            QFile ff(flagFile);
            QVERIFY(ff.open(QIODevice::WriteOnly));
            ff.write("1\n");
        }
        QVERIFY(!resilient.refresh());
        QVERIFY(resilient.loaded());
        QVERIFY(resilient.snapshotStale());
        QVERIFY(resilient.snapshotAgeMs() >= 0);
        QVERIFY(resilient.ringArmed());
    }

    void testDragAndDropMultiFileAndDirectory() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dirA = tmp.filePath(QStringLiteral("dnd-a"));
        const QString dirB = tmp.filePath(QStringLiteral("dnd-b"));
        const QString sockA = tmp.filePath(QStringLiteral("dnd-a.sock"));
        const QString sockB = tmp.filePath(QStringLiteral("dnd-b.sock"));

        SynapseTouchSurfaceAdapter adapterA(m_cliBin, dirA);
        adapterA.setSocketPath(sockA);
        adapterA.setPeerIdOverride(QStringLiteral("peer-dndalpha001"));

        // 1. URL decoding works for percent-encoded paths and Windows file:///C:/ paths
        QCOMPARE(adapterA.localPathFromUrl(QStringLiteral("file:///tmp/my%20report.txt")),
                 QStringLiteral("/tmp/my report.txt"));
        QCOMPARE(adapterA.localPathFromUrl(QStringLiteral("file:///C:/Users/demo/notes.txt")),
                 QStringLiteral("/C:/Users/demo/notes.txt"));

        // Prepare two files + a folder with a nested file
        const QString f1 = tmp.filePath(QStringLiteral("hello one.txt"));
        const QString f2 = tmp.filePath(QStringLiteral("second.bin"));
        const QString subDir = tmp.filePath(QStringLiteral("drop_folder"));
        QVERIFY(QDir().mkpath(subDir));
        const QString f3 = subDir + QStringLiteral("/nested.txt");
        for (const QString &p : {f1, f2, f3}) {
            QFile f(p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("synapse-dnd-payload\n");
        }

        // 2. Dropping with no selected peer stages the first path cleanly without error
        const QVariantList dropUrls = {
            QUrl::fromLocalFile(f1),
            QUrl::fromLocalFile(f2),
            QUrl::fromLocalFile(subDir),
        };
        QCOMPARE(adapterA.sendDroppedUrlsToPeer(QString(), dropUrls, true), 0);
        QCOMPARE(adapterA.draftFilePath(), f1);
        QCOMPARE(adapterA.lastStatus(), QStringLiteral("drop-staged-select-peer"));

        // 3. Pair A <-> B via QR/URI invite (persisting endpoints.json) and drop 2 files + 1 directory onto peer B
        const quint16 port = pickFreeLocalPort();
        QVERIFY(port > 0);
        SynapseTouchSurfaceAdapter adapterB(m_cliBin, dirB);
        adapterB.setSocketPath(sockB);
        adapterB.setPeerIdOverride(QStringLiteral("peer-dndbeta0002"));
        QVERIFY(adapterA.createPairInvite(QStringLiteral("127.0.0.1"), 52419, QStringLiteral("Alpha")));
        QVERIFY(adapterB.createPairInvite(QStringLiteral("127.0.0.1"), port, QStringLiteral("Beta")));
        QVERIFY(adapterA.acceptPairUri(adapterB.pairInviteUri()));
        QVERIFY(adapterB.acceptPairUri(adapterA.pairInviteUri()));

        QProcess daemon;
        QProcessEnvironment envB = QProcessEnvironment::systemEnvironment();
        envB.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        envB.insert(QStringLiteral("SYNAPSE_CONTINUITY_STATE_DIR"), dirB);
        envB.insert(QStringLiteral("SYNAPSE_CONTINUITY_SOCKET"), sockB);
        envB.insert(QStringLiteral("SYNAPSE_CONTINUITY_PEER_ID"), QStringLiteral("peer-dndbeta0002"));
        daemon.setProcessEnvironment(envB);
        daemon.start(m_daemonBin, {
            QStringLiteral("--socket"), sockB,
            QStringLiteral("--tcp-port"), QString::number(port),
            QStringLiteral("--bind"), QStringLiteral("127.0.0.1"),
            QStringLiteral("--mdns"), QStringLiteral("off"),
            QStringLiteral("--crypto"), QStringLiteral("required")});
        QVERIFY(daemon.waitForStarted(5000));
        QVERIFY(daemon.waitForReadyRead(5000));
        (void)daemon.readLine();

        // Directory over unencrypted channel must fail-closed
        QVERIFY(!adapterA.sendFileToPeer(QStringLiteral("peer-dndbeta0002"), subDir, false));
        QCOMPARE(adapterA.lastError(), QStringLiteral("directory-requires-encrypted-channel"));

        // Drop all 3 items (2 files + 1 directory) encrypted onto peer B
        QCOMPARE(adapterA.sendDroppedUrlsToPeer(QStringLiteral("peer-dndbeta0002"), dropUrls, true), 3);
        QCOMPARE(adapterA.lastStatus(), QStringLiteral("files-dropped-sent:3"));

        daemon.terminate();
        daemon.waitForFinished(5000);
    }
};

QTEST_MAIN(TestTouchSurfaceAdapter)
#include "test_touch_surface_adapter.moc"
