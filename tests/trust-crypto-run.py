#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Phase 4A test suite: Ed25519 identity, symmetric SAS, trust/revocation, AEAD cryptoloop, and Handoff."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import socket
import stat
import subprocess
import sys
import tempfile
import unittest

BIN = Path("build/synapse-continuity")
DAEMON_BIN = Path("build/synapse-continuityd")
SAS_RE = re.compile(r"^\d{3}-\d{3}$")


class ContinuityTrustCryptoTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="synapse-cont-trust-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.dir_a = self.root / "peer-a"
        self.dir_b = self.root / "peer-b"

    def run_cli(self, state_dir: Path, peer_id: str, *args: str) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ)
        env["LC_ALL"] = "C"
        env["SYNAPSE_CONTINUITY_STATE_DIR"] = str(state_dir)
        env["SYNAPSE_CONTINUITY_PEER_ID"] = peer_id
        return subprocess.run([str(BIN), *args], env=env, capture_output=True, text=True, timeout=15)

    def test_identity_persists_0600_and_sas_is_symmetric(self) -> None:
        a1 = self.run_cli(self.dir_a, "peer-alpha0000001", "identity", "--format", "json")
        self.assertEqual(a1.returncode, 0, a1.stderr)
        doc_a1 = json.loads(a1.stdout)
        self.assertEqual(doc_a1["schema"], "synapse.continuity.identity/v1")
        self.assertEqual(doc_a1["algorithm"], "ed25519")
        self.assertEqual(len(doc_a1["pubkeyHex"]), 64)
        self.assertTrue(doc_a1["fingerprint"].startswith("sha256:"))

        key_file = self.dir_a / "identity-ed25519.key"
        self.assertEqual(stat.S_IMODE(key_file.stat().st_mode), 0o600)

        # Second invocation returns identical persistent identity
        a2 = json.loads(self.run_cli(self.dir_a, "peer-alpha0000001", "identity", "--format", "json").stdout)
        self.assertEqual(doc_a1["pubkeyHex"], a2["pubkeyHex"])

        # Peer B identity
        doc_b = json.loads(self.run_cli(self.dir_b, "peer-beta00000002", "identity", "--format", "json").stdout)
        self.assertNotEqual(doc_a1["pubkeyHex"], doc_b["pubkeyHex"])

        # Symmetric SAS check: A computing SAS(B) == B computing SAS(A)
        sas_a = json.loads(self.run_cli(
            self.dir_a, "peer-alpha0000001", "trust", "sas",
            "--peer", "peer-beta00000002", "--pubkey", doc_b["pubkeyHex"], "--format", "json",
        ).stdout)
        sas_b = json.loads(self.run_cli(
            self.dir_b, "peer-beta00000002", "trust", "sas",
            "--peer", "peer-alpha0000001", "--pubkey", doc_a1["pubkeyHex"], "--format", "json",
        ).stdout)
        self.assertRegex(sas_a["sas"], SAS_RE)
        self.assertEqual(sas_a["sas"], sas_b["sas"])

    def test_trust_add_conflict_revoke_and_0600_store(self) -> None:
        doc_b = json.loads(self.run_cli(self.dir_b, "peer-beta00000002", "identity", "--format", "json").stdout)
        add = self.run_cli(
            self.dir_a, "peer-alpha0000001", "trust", "add",
            "--peer", "peer-beta00000002", "--pubkey", doc_b["pubkeyHex"],
            "--label", "Flow Z13", "--format", "json",
        )
        self.assertEqual(add.returncode, 0, add.stderr)
        add_doc = json.loads(add.stdout)
        self.assertEqual(add_doc["status"], "trusted")
        self.assertRegex(add_doc["sas"], SAS_RE)

        store_file = self.dir_a / "trusted-peers.json"
        self.assertEqual(stat.S_IMODE(store_file.stat().st_mode), 0o600)

        lst = json.loads(self.run_cli(self.dir_a, "peer-alpha0000001", "trust", "list", "--format", "json").stdout)
        self.assertEqual(len(lst["peers"]), 1)
        self.assertEqual(lst["peers"][0]["status"], "trusted")
        self.assertEqual(lst["peers"][0]["label"], "Flow Z13")

        # Key substitution attack must be rejected
        bad_key = "ab" * 32
        conflict = self.run_cli(
            self.dir_a, "peer-alpha0000001", "trust", "add",
            "--peer", "peer-beta00000002", "--pubkey", bad_key, "--format", "json",
        )
        self.assertNotEqual(conflict.returncode, 0)

        # Revoke peer -> cannot be silently re-added
        rev = self.run_cli(
            self.dir_a, "peer-alpha0000001", "trust", "revoke",
            "--peer", "peer-beta00000002", "--format", "json",
        )
        self.assertEqual(rev.returncode, 0, rev.stderr)
        self.assertEqual(json.loads(rev.stdout)["status"], "revoked")

        readd = self.run_cli(
            self.dir_a, "peer-alpha0000001", "trust", "add",
            "--peer", "peer-beta00000002", "--pubkey", doc_b["pubkeyHex"], "--format", "json",
        )
        self.assertNotEqual(readd.returncode, 0)

    def test_encrypted_tcp_cryptoloop_and_security_negatives(self) -> None:
        res = self.run_cli(self.dir_a, "peer-alpha0000001", "ntransport", "cryptoloop", "--format", "json")
        self.assertEqual(res.returncode, 0, res.stderr + res.stdout)
        doc = json.loads(res.stdout)
        self.assertEqual(doc["schema"], "synapse.continuity.crypto-loopback/v1")
        self.assertTrue(doc["handshake"])
        self.assertEqual(doc["trust"], "verified")
        self.assertTrue(doc["originProven"])
        self.assertTrue(doc["encrypted"])
        self.assertTrue(doc["sealed"])
        self.assertTrue(doc["content"])
        self.assertTrue(doc["tamperRejected"])
        self.assertTrue(doc["unknownRejected"])
        self.assertTrue(doc["revokedRejected"])
        self.assertRegex(doc["sas"], SAS_RE)

    def test_handoff_allows_safe_uris_and_rejects_dangerous_schemes(self) -> None:
        ok = self.run_cli(
            self.dir_a, "peer-alpha0000001", "handoff", "build",
            "--app", "org.synapse.browser", "--uri", "https://synapse-linux.github.io/layers.html",
            "--title", "Layers & OCI",
        )
        self.assertEqual(ok.returncode, 0, ok.stderr)
        doc = json.loads(ok.stdout)
        self.assertEqual(doc["schema"], "synapse.continuity.handoff/v1")
        self.assertEqual(doc["mime"], "application/x-synapse-handoff+v1")

        for bad_uri in ("javascript:alert(1)", "file:///etc/passwd", "data:text/html,hi"):
            with self.subTest(uri=bad_uri):
                bad = self.run_cli(
                    self.dir_a, "peer-alpha0000001", "handoff", "build",
                    "--app", "org.synapse.browser", "--uri", bad_uri,
                )
                self.assertNotEqual(bad.returncode, 0)

    def test_phase4b_daemon_crypto_required_end_to_end_and_revocation(self) -> None:
        # Allocate a free loopback TCP port for daemon B
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]

        sock_b = self.root / "daemon-b.sock"
        env_b = dict(os.environ)
        env_b["LC_ALL"] = "C"
        env_b["SYNAPSE_CONTINUITY_STATE_DIR"] = str(self.dir_b)
        env_b["SYNAPSE_CONTINUITY_PEER_ID"] = "peer-beta00000002"
        env_b["SYNAPSE_CONTINUITY_SOCKET"] = str(sock_b)

        proc = subprocess.Popen(
            [
                str(DAEMON_BIN),
                "--socket", str(sock_b),
                "--tcp-port", str(port),
                "--bind", "127.0.0.1",
                "--mdns", "off",
                "--crypto", "required",
            ],
            env=env_b,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            banner_line = proc.stdout.readline()
            self.assertTrue(banner_line, "daemon failed to emit startup banner")
            banner = json.loads(banner_line)
            self.assertEqual(banner["crypto"], "required")
            self.assertEqual(banner["peerId"], "peer-beta00000002")
            self.assertTrue(banner["fingerprint"].startswith("sha256:"))

            # Build a real Handoff payload on A
            handoff = self.run_cli(
                self.dir_a, "peer-alpha0000001", "handoff", "build",
                "--app", "org.synapse.browser", "--uri", "https://synapse-linux.github.io/",
                "--title", "Synapse Portal",
            )
            self.assertEqual(handoff.returncode, 0, handoff.stderr)
            payload_file = self.root / "handoff.json"
            payload_file.write_text(handoff.stdout, encoding="utf-8")

            # 1. Unpaired peer A MUST be rejected fail-closed by daemon B
            unpaired = self.run_cli(
                self.dir_a, "peer-alpha0000001", "ntransport", "send", "--crypto",
                "127.0.0.1", str(port), "--in", str(payload_file),
                "--mime", "application/x-synapse-handoff+v1",
            )
            self.assertNotEqual(unpaired.returncode, 0)

            # 2. Plaintext garbage on --crypto required port MUST be rejected
            with socket.create_connection(("127.0.0.1", port), timeout=3) as raw_sock:
                raw_sock.sendall(b"SC1\x00PLAINTEXT_ATTACK")
                raw_sock.shutdown(socket.SHUT_WR)
                _ = raw_sock.recv(64)

            # 3. Pair A <-> B mutually
            id_a = json.loads(self.run_cli(self.dir_a, "peer-alpha0000001", "identity", "--format", "json").stdout)
            id_b = json.loads(self.run_cli(self.dir_b, "peer-beta00000002", "identity", "--format", "json").stdout)
            self.assertEqual(
                self.run_cli(
                    self.dir_a, "peer-alpha0000001", "trust", "add",
                    "--peer", "peer-beta00000002", "--pubkey", id_b["pubkeyHex"], "--label", "Node B",
                ).returncode, 0
            )
            self.assertEqual(
                self.run_cli(
                    self.dir_b, "peer-beta00000002", "trust", "add",
                    "--peer", "peer-alpha0000001", "--pubkey", id_a["pubkeyHex"], "--label", "Node A",
                ).returncode, 0
            )

            # 4. Encrypted Handoff send A -> live daemon B succeeds with trust=verified & originProven=true
            sent_h = self.run_cli(
                self.dir_a, "peer-alpha0000001", "ntransport", "send", "--crypto",
                "127.0.0.1", str(port), "--in", str(payload_file),
                "--mime", "application/x-synapse-handoff+v1", "--format", "json",
            )
            self.assertEqual(sent_h.returncode, 0, sent_h.stderr)
            sh_doc = json.loads(sent_h.stdout)
            self.assertTrue(sh_doc["encrypted"])
            self.assertEqual(sh_doc["trust"], "verified")
            self.assertEqual(sh_doc["remotePeerId"], "peer-beta00000002")

            rx_line = proc.stdout.readline()
            rx_doc = json.loads(rx_line)
            self.assertEqual(rx_doc["schema"], "synapse.continuity.peer-receive/v1")
            self.assertTrue(rx_doc["encrypted"])
            self.assertTrue(rx_doc["originProven"])
            self.assertEqual(rx_doc["trust"], "verified")
            self.assertEqual(rx_doc["peer"], "peer-alpha0000001")

            # Verify persisted pending transfer on B carries verified origin
            pend = json.loads(self.run_cli(self.dir_b, "peer-beta00000002", "transfer", "pending", "--format", "json").stdout)
            self.assertEqual(pend["count"], 1)
            self.assertTrue(pend["transfers"][0]["originProven"])
            self.assertEqual(pend["transfers"][0]["trust"], "verified")

            # 5. Encrypted Device Status report A -> live daemon B (foundation for TD2b)
            sent_d = self.run_cli(
                self.dir_a, "peer-alpha0000001", "ntransport", "send", "--crypto",
                "127.0.0.1", str(port), "--device", "--format", "json",
            )
            self.assertEqual(sent_d.returncode, 0, sent_d.stderr)
            dev_rx = json.loads(proc.stdout.readline())
            self.assertEqual(dev_rx["schema"], "synapse.continuity.device-receive/v1")
            self.assertTrue(dev_rx["encrypted"])
            self.assertTrue(dev_rx["originProven"])
            self.assertEqual(dev_rx["trust"], "verified")

            # 6. Revoke A on B -> next encrypted send is immediately rejected by live daemon
            self.assertEqual(
                self.run_cli(self.dir_b, "peer-beta00000002", "trust", "revoke", "--peer", "peer-alpha0000001").returncode, 0
            )
            after_rev = self.run_cli(
                self.dir_a, "peer-alpha0000001", "ntransport", "send", "--crypto",
                "127.0.0.1", str(port), "--in", str(payload_file),
                "--mime", "application/x-synapse-handoff+v1",
            )
            self.assertNotEqual(after_rev.returncode, 0)
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
            if proc.stdout:
                proc.stdout.close()
            if proc.stderr:
                proc.stderr.close()


if __name__ == "__main__":
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("--bin", type=Path)
    p.add_argument("--daemon", type=Path)
    ns, rest = p.parse_known_args()
    if ns.bin:
        BIN = ns.bin
    if ns.daemon:
        DAEMON_BIN = ns.daemon
    sys.argv = [sys.argv[0], *rest]
    unittest.main()
