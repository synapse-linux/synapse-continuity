// SPDX-License-Identifier: MIT
#include "touch_surface_adapter.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest/QtTest>

class TestTouchSurfaceAdapter : public QObject {
    Q_OBJECT

private:
    QString m_cliBin;
    QString m_daemonBin;
    QString m_exampleProfile;

    bool runCli(const QString &stateDir, const QString &peerId, const QStringList &args,
                QByteArray *stdoutOut = nullptr) {
        QProcess p;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        env.insert(QStringLiteral("SYNAPSE_CONTINUITY_STATE_DIR"), stateDir);
        if (!peerId.isEmpty()) env.insert(QStringLiteral("SYNAPSE_CONTINUITY_PEER_ID"), peerId);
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

    void testFleetModeSeesAuthenticatedEncryptedPeer() {
        if (m_daemonBin.isEmpty()) QSKIP("daemon binary not provided");
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dirA = tmp.filePath(QStringLiteral("peer-a"));
        const QString dirB = tmp.filePath(QStringLiteral("peer-b"));
        const QString sockB = tmp.filePath(QStringLiteral("b.sock"));

        QByteArray outA, outB;
        QVERIFY(runCli(dirA, QStringLiteral("peer-alpha0000001"),
                       {QStringLiteral("identity"), QStringLiteral("--format"), QStringLiteral("json")}, &outA));
        QVERIFY(runCli(dirB, QStringLiteral("peer-beta00000002"),
                       {QStringLiteral("identity"), QStringLiteral("--format"), QStringLiteral("json")}, &outB));
        const QString pubA = QJsonDocument::fromJson(outA).object().value(QStringLiteral("pubkeyHex")).toString();
        const QString pubB = QJsonDocument::fromJson(outB).object().value(QStringLiteral("pubkeyHex")).toString();

        QVERIFY(runCli(dirA, QStringLiteral("peer-alpha0000001"),
                       {QStringLiteral("trust"), QStringLiteral("add"),
                        QStringLiteral("--peer"), QStringLiteral("peer-beta00000002"),
                        QStringLiteral("--pubkey"), pubB}));
        QVERIFY(runCli(dirB, QStringLiteral("peer-beta00000002"),
                       {QStringLiteral("trust"), QStringLiteral("add"),
                        QStringLiteral("--peer"), QStringLiteral("peer-alpha0000001"),
                        QStringLiteral("--pubkey"), pubA}));

        // Start encrypted daemon B on a fixed local test port
        QProcess daemon;
        QProcessEnvironment envB = QProcessEnvironment::systemEnvironment();
        envB.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        envB.insert(QStringLiteral("SYNAPSE_CONTINUITY_STATE_DIR"), dirB);
        envB.insert(QStringLiteral("SYNAPSE_CONTINUITY_PEER_ID"), QStringLiteral("peer-beta00000002"));
        envB.insert(QStringLiteral("SYNAPSE_CONTINUITY_SOCKET"), sockB);
        daemon.setProcessEnvironment(envB);
        daemon.start(m_daemonBin, {
            QStringLiteral("--socket"), sockB,
            QStringLiteral("--tcp-port"), QStringLiteral("45891"),
            QStringLiteral("--bind"), QStringLiteral("127.0.0.1"),
            QStringLiteral("--mdns"), QStringLiteral("off"),
            QStringLiteral("--crypto"), QStringLiteral("required"),
        });
        QVERIFY(daemon.waitForStarted(5000));
        QVERIFY(daemon.waitForReadyRead(5000));
        (void)daemon.readLine();

        // Send encrypted device status from A -> B
        QVERIFY(runCli(dirA, QStringLiteral("peer-alpha0000001"), {
            QStringLiteral("ntransport"), QStringLiteral("send"), QStringLiteral("--crypto"),
            QStringLiteral("127.0.0.1"), QStringLiteral("45891"), QStringLiteral("--device"),
        }));
        QVERIFY(daemon.waitForReadyRead(5000));
        (void)daemon.readLine();

        SynapseTouchSurfaceAdapter adapterB(m_cliBin, dirB);
        adapterB.setSelectedMode(QStringLiteral("fleet"));
        QCOMPARE(adapterB.selectedMode(), QStringLiteral("fleet"));
        QVERIFY(adapterB.refresh());
        QCOMPARE(adapterB.verifiedPeerCount(), 1);
        QCOMPARE(adapterB.remotePeers().size(), 1);

        daemon.terminate();
        daemon.waitForFinished(5000);
    }
};

QTEST_MAIN(TestTouchSurfaceAdapter)
#include "test_touch_surface_adapter.moc"
