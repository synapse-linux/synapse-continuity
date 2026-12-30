#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Bidirectional SYC4 wire interoperability test across Continuity engines & OSes.

Verifies bit-for-bit Ed25519 + X25519 + HKDF-SHA256 + ChaCha20-Poly1305 AEAD + SHA-256
compatibility between:
  1. Native Synapse Linux engine (OpenSSL libcrypto + libsynapse-core)
  2. Portable Cross-Platform C17 engine (built-in RFC 8032 / 7748 / 8439 crypto)
  3. Optional Windows x86_64 .exe engine executed under Wine (--win-cli)
"""

import argparse
import hashlib
import json
import os
import socket
import subprocess
import tempfile
import time
from pathlib import Path


def pick_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def run_cmd(cmd_prefix: list[str], state_dir: Path, peer_id: str,
            args: list[str], sdk_lib: str | None = None, is_wine: bool = False) -> dict:
    env = os.environ.copy()
    env["LC_ALL"] = "C"
    env["SYNAPSE_CONTINUITY_PEER_ID"] = peer_id
    if is_wine:
        env["WINEDEBUG"] = "-all"
        # Convert Linux /tmp path to Z:\tmp\... for native Win32 file APIs under Wine
        win_state = "Z:" + str(state_dir).replace("/", "\\")
        env["SYNAPSE_CONTINUITY_STATE_DIR"] = win_state
    else:
        env["SYNAPSE_CONTINUITY_STATE_DIR"] = str(state_dir)
        env["SYNAPSE_CONTINUITY_SOCKET"] = str(state_dir / "daemon.sock")
        if sdk_lib:
            env["LD_LIBRARY_PATH"] = sdk_lib

    out = subprocess.check_output([*cmd_prefix, *args], env=env, text=True, timeout=15)
    for line in reversed(out.strip().splitlines()):
        line = line.strip()
        if line.startswith("{") and line.endswith("}"):
            return json.loads(line)
    return {}


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--linux-cli", required=True)
    ap.add_argument("--linux-daemon", required=True)
    ap.add_argument("--portable-cli", required=True)
    ap.add_argument("--portable-daemon", required=True)
    ap.add_argument("--sdk-lib", default="/tmp/continuity-sdk/usr/lib")
    ap.add_argument("--win-cli", default="")
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="syc4-xplat-") as tmp_str:
        tmp = Path(tmp_str)
        dir_lin = tmp / "node-linux"
        dir_port = tmp / "node-portable"
        dir_rogue = tmp / "node-rogue"
        for d in (dir_lin, dir_port, dir_rogue):
            d.mkdir(mode=0o700)

        # 1. Verify portable crypto selftest (RFC 8032 + RFC 7748 + RFC 8439)
        st = run_cmd([args.portable_cli], dir_port, "peer-portable00002", ["selftest", "--format", "json"])
        assert st.get("cryptoOk") is True, f"Portable crypto selftest failed: {st}"

        id_lin = run_cmd([args.linux_cli], dir_lin, "peer-synapselinux1",
                         ["identity", "--format", "json"], sdk_lib=args.sdk_lib)
        id_port = run_cmd([args.portable_cli], dir_port, "peer-portable00002",
                          ["identity", "--format", "json"])
        _ = run_cmd([args.portable_cli], dir_rogue, "peer-rogue00000003",
                    ["identity", "--format", "json"])

        # Mutual Ed25519 pairing
        run_cmd([args.linux_cli], dir_lin, "peer-synapselinux1", [
            "trust", "add", "--peer", "peer-portable00002",
            "--pubkey", id_port["pubkeyHex"], "--label", "Portable Cross-OS Node",
            "--format", "json",
        ], sdk_lib=args.sdk_lib)
        run_cmd([args.portable_cli], dir_port, "peer-portable00002", [
            "trust", "add", "--peer", "peer-synapselinux1",
            "--pubkey", id_lin["pubkeyHex"], "--label", "Synapse Linux Z13",
            "--format", "json",
        ])

        # 2. Direction A -> B: Synapse Linux OpenSSL Client -> Portable Builtin-Crypto Daemon
        port_b = pick_port()
        env_b = os.environ.copy()
        env_b["LC_ALL"] = "C"
        env_b["SYNAPSE_CONTINUITY_STATE_DIR"] = str(dir_port)
        env_b["SYNAPSE_CONTINUITY_PEER_ID"] = "peer-portable00002"
        daemon_b = subprocess.Popen(
            [args.portable_daemon, "--bind", "127.0.0.1", "--tcp-port", str(port_b), "--crypto", "required"],
            env=env_b, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            assert daemon_b.stdout is not None
            ready_b = json.loads(daemon_b.stdout.readline())
            assert ready_b.get("tcpPort") == port_b

            # Rogue untrusted client must fail closed
            rogue_file = tmp / "rogue.txt"
            rogue_file.write_text("untrusted")
            rogue_failed = False
            try:
                run_cmd([args.portable_cli], dir_rogue, "peer-rogue00000003", [
                    "file", "send", "127.0.0.1", str(port_b),
                    "--file", str(rogue_file), "--crypto", "--format", "json",
                ])
            except subprocess.CalledProcessError:
                rogue_failed = True
            assert rogue_failed, "Portable daemon failed to reject untrusted rogue peer!"

            # Linux sends device status, SHA-256 file, and Handoff link to Portable daemon
            payload_ab = b"Cross-OS SYC4 Payload: Synapse Linux -> Portable C17!\n" * 64
            src_ab = tmp / "from-linux.bin"
            src_ab.write_bytes(payload_ab)

            run_cmd([args.linux_cli], dir_lin, "peer-synapselinux1", [
                "ntransport", "send", "--crypto", "127.0.0.1", str(port_b), "--device",
            ], sdk_lib=args.sdk_lib)
            daemon_b.stdout.readline()

            run_cmd([args.linux_cli], dir_lin, "peer-synapselinux1", [
                "file", "send", "127.0.0.1", str(port_b),
                "--file", str(src_ab), "--mime", "application/octet-stream",
                "--crypto", "--format", "json",
            ], sdk_lib=args.sdk_lib)
            daemon_b.stdout.readline()

            run_cmd([args.linux_cli], dir_lin, "peer-synapselinux1", [
                "handoff", "send", "127.0.0.1", str(port_b),
                "--app", "org.synapse.files", "--uri", "https://synapse-linux.github.io/xplat",
                "--title", "Cross-Platform Docs", "--ttl", "300", "--crypto",
            ], sdk_lib=args.sdk_lib)
            daemon_b.stdout.readline()
        finally:
            daemon_b.terminate()
            daemon_b.wait(timeout=5)

        pend_b = run_cmd([args.portable_cli], dir_port, "peer-portable00002",
                         ["transfer", "pending", "--format", "json"])
        assert pend_b["count"] == 1
        trx_b = pend_b["transfers"][0]
        assert trx_b["fileName"] == "from-linux.bin"
        assert trx_b["trust"] == "verified"
        saved_ab = tmp / "saved-on-portable.bin"
        save_res = run_cmd([args.portable_cli], dir_port, "peer-portable00002", [
            "transfer", "save", trx_b["id"], "--out", str(saved_ab), "--format", "json",
        ])
        assert save_res["saved"] is True
        assert saved_ab.read_bytes() == payload_ab

        ho_b = run_cmd([args.portable_cli], dir_port, "peer-portable00002",
                       ["handoff", "list", "--format", "json"])
        assert ho_b["count"] == 1
        assert ho_b["offers"][0]["uri"] == "https://synapse-linux.github.io/xplat"

        # 3. Direction B -> A (and optional Windows .exe under Wine -> Synapse Linux Daemon!)
        port_a = pick_port()
        env_a = os.environ.copy()
        env_a["LC_ALL"] = "C"
        env_a["LD_LIBRARY_PATH"] = args.sdk_lib
        env_a["SYNAPSE_CONTINUITY_STATE_DIR"] = str(dir_lin)
        env_a["SYNAPSE_CONTINUITY_PEER_ID"] = "peer-synapselinux1"
        env_a["SYNAPSE_CONTINUITY_SOCKET"] = str(dir_lin / "daemon.sock")
        daemon_a = subprocess.Popen(
            [
                args.linux_daemon,
                "--socket", str(dir_lin / "daemon.sock"),
                "--tcp-port", str(port_a),
                "--bind", "127.0.0.1",
                "--mdns", "off",
                "--crypto", "required",
            ],
            env=env_a, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            assert daemon_a.stdout is not None
            daemon_a.stdout.readline()

            payload_ba = b"Cross-OS SYC4 Payload: Portable/Windows -> Synapse Linux!\n" * 48
            src_ba = tmp / "from-portable.txt"
            src_ba.write_bytes(payload_ba)

            run_cmd([args.portable_cli], dir_port, "peer-portable00002", [
                "ntransport", "send", "--crypto", "127.0.0.1", str(port_a), "--device",
            ])
            daemon_a.stdout.readline()

            run_cmd([args.portable_cli], dir_port, "peer-portable00002", [
                "file", "send", "127.0.0.1", str(port_a),
                "--file", str(src_ba), "--mime", "text/plain",
                "--crypto", "--format", "json",
            ])
            daemon_a.stdout.readline()

            if args.win_cli and Path(args.win_cli).is_file():
                dir_win = tmp / "node-windows"
                dir_win.mkdir(mode=0o700)
                id_win = run_cmd(["wine", args.win_cli], dir_win, "peer-windows11pc01",
                                 ["identity", "--format", "json"], is_wine=True)
                win_dev = run_cmd(["wine", args.win_cli], dir_win, "peer-windows11pc01",
                                  ["device", "--format", "json"], is_wine=True)
                assert "Windows" in win_dev.get("os", ""), f"Unexpected Wine OS telemetry: {win_dev}"

                run_cmd([args.linux_cli], dir_lin, "peer-synapselinux1", [
                    "trust", "add", "--peer", "peer-windows11pc01",
                    "--pubkey", id_win["pubkeyHex"], "--label", "Windows 11 Workstation",
                    "--format", "json",
                ], sdk_lib=args.sdk_lib)
                run_cmd(["wine", args.win_cli], dir_win, "peer-windows11pc01", [
                    "trust", "add", "--peer", "peer-synapselinux1",
                    "--pubkey", id_lin["pubkeyHex"], "--label", "ROG Flow Z13",
                    "--format", "json",
                ], is_wine=True)

                win_src = tmp / "from-windows11.md"
                win_payload = b"# Inviato da synapse-continuity.exe (Win32) verso Synapse Linux!\n"
                win_src.write_bytes(win_payload)
                win_src_z = "Z:" + str(win_src).replace("/", "\\")

                run_cmd(["wine", args.win_cli], dir_win, "peer-windows11pc01", [
                    "ntransport", "send", "--crypto", "127.0.0.1", str(port_a), "--device",
                ], is_wine=True)
                daemon_a.stdout.readline()

                run_cmd(["wine", args.win_cli], dir_win, "peer-windows11pc01", [
                    "file", "send", "127.0.0.1", str(port_a),
                    "--file", win_src_z, "--mime", "text/markdown",
                    "--crypto", "--format", "json",
                ], is_wine=True)
                daemon_a.stdout.readline()
            time.sleep(0.1)
        finally:
            daemon_a.terminate()
            daemon_a.wait(timeout=5)

        pend_a = run_cmd([args.linux_cli], dir_lin, "peer-synapselinux1",
                         ["transfer", "pending", "--format", "json"], sdk_lib=args.sdk_lib)
        expected_trxs = 2 if (args.win_cli and Path(args.win_cli).is_file()) else 1
        assert pend_a["count"] == expected_trxs, f"Expected {expected_trxs} transfers, got: {pend_a}"
        for t in pend_a["transfers"]:
            assert t["trust"] == "verified"
            assert t["originProven"] is True
            expected_sha = hashlib.sha256(
                b"# Inviato da synapse-continuity.exe (Win32) verso Synapse Linux!\n"
                if t["fileName"] == "from-windows11.md"
                else payload_ba
            ).hexdigest()
            assert t["sha256"] == expected_sha

        peers_a = run_cmd([args.linux_cli], dir_lin, "peer-synapselinux1",
                          ["peers", "status", "--format", "json"], sdk_lib=args.sdk_lib)
        assert peers_a["count"] == expected_trxs

    mode_lbl = "Linux OpenSSL <-> Portable C17 <-> Windows .exe (Wine)" if args.win_cli else "Linux OpenSSL <-> Portable C17"
    print(f"cross-platform-syc4-wire: PASS ({mode_lbl})")


if __name__ == "__main__":
    main()
