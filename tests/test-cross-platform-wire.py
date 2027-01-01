#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Bidirectional SYC4 wire interoperability & P0 regression suite across Continuity engines.

Verifies bit-for-bit Ed25519 + X25519 + HKDF-SHA256 + ChaCha20-Poly1305 AEAD + SHA-256
compatibility, explicit non-blocking timeouts (P0-07), unified device report `peer` schema
(P0-02), unified Activity Handoff `handoffs` array (P0-03), and daemon option parity (P0-06)
between:
  1. Native Synapse Linux engine (OpenSSL libcrypto + libsynapse-core)
  2. Portable Cross-Platform C17 engine (built-in RFC 8032 / 7748 / 8439 crypto)
  3. Optional Windows x86_64 .exe engine executed under Wine (--win-cli)
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import selectors
import socket
import subprocess
import tempfile
import time


def pick_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def wait_daemon_line(proc: subprocess.Popen[str], phase: str, timeout_sec: float = 8.0) -> dict:
    """Bounded non-blocking stdout JSON reader with stderr diagnostics (P0-07)."""
    assert proc.stdout is not None
    sel = selectors.DefaultSelector()
    sel.register(proc.stdout, selectors.EVENT_READ)
    deadline = time.monotonic() + timeout_sec
    try:
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                err_tail = proc.stderr.read() if proc.stderr else ""
                raise AssertionError(
                    f"[{phase}] daemon exited prematurely rc={proc.returncode} stderr={err_tail!r}"
                )
            rem = max(0.05, deadline - time.monotonic())
            events = sel.select(timeout=min(0.25, rem))
            if events:
                line = proc.stdout.readline()
                if not line:
                    err_tail = proc.stderr.read() if proc.stderr else ""
                    raise AssertionError(f"[{phase}] daemon stdout EOF; stderr={err_tail!r}")
                line = line.strip()
                if line.startswith("{") and line.endswith("}"):
                    return json.loads(line)
        # Timed out: terminate daemon so we can dump its exact stderr reason without hanging
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
        err_tail = proc.stderr.read() if proc.stderr else ""
        raise AssertionError(f"[{phase}] timed out after {timeout_sec}s waiting for daemon stdout; stderr={err_tail!r}")
    finally:
        sel.close()


def stop_daemon(proc: subprocess.Popen[str]) -> None:
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=4)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=2)


def run_cmd(
    cmd_prefix: list[str],
    state_dir: Path,
    peer_id: str,
    args: list[str],
    sdk_lib: str | None = None,
    is_wine: bool = False,
) -> dict:
    env = os.environ.copy()
    env["LC_ALL"] = "C"
    env["SYNAPSE_CONTINUITY_PEER_ID"] = peer_id
    if is_wine:
        env["WINEDEBUG"] = "-all"
        env["WINEDLLOVERRIDES"] = "mscoree,mshtml="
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

    # P0-06: Verify both Linux and Portable daemons reject unknown flags and accept --crypto off/legacy/required
    lin_env = {**os.environ, "LC_ALL": "C", "LD_LIBRARY_PATH": args.sdk_lib}
    for dbin, denv in ((args.linux_daemon, lin_env), (args.portable_daemon, {**os.environ, "LC_ALL": "C"})):
        bad = subprocess.run([dbin, "--bogus-unknown-flag"], env=denv, capture_output=True, text=True, timeout=5)
        assert bad.returncode == 2, f"Expected exit 2 on unknown flag for {dbin}, got {bad.returncode}"
        bad_c = subprocess.run([dbin, "--crypto", "invalidmode"], env=denv, capture_output=True, text=True, timeout=5)
        assert bad_c.returncode == 2, f"Expected exit 2 on invalid --crypto for {dbin}, got {bad_c.returncode}"

    with tempfile.TemporaryDirectory(prefix="syc4-xplat-") as tmp_str:
        tmp = Path(tmp_str)
        dir_lin = tmp / "node-linux"
        dir_port = tmp / "node-portable"
        dir_rogue = tmp / "node-rogue"
        for d in (dir_lin, dir_port, dir_rogue):
            d.mkdir(mode=0o700)

        # 1. Verify portable crypto selftest & P0-02 local device schema parity (`peer` present)
        st = run_cmd([args.portable_cli], dir_port, "peer-portable00002", ["selftest", "--format", "json"])
        assert st.get("cryptoOk") is True, f"Portable crypto selftest failed: {st}"

        id_lin = run_cmd(
            [args.linux_cli], dir_lin, "peer-synapselinux1", ["identity", "--format", "json"], sdk_lib=args.sdk_lib
        )
        id_port = run_cmd([args.portable_cli], dir_port, "peer-portable00002", ["identity", "--format", "json"])
        _ = run_cmd([args.portable_cli], dir_rogue, "peer-rogue00000003", ["identity", "--format", "json"])

        dev_port_local = run_cmd([args.portable_cli], dir_port, "peer-portable00002", ["device", "--format", "json"])
        assert dev_port_local.get("schema") == "synapse.continuity.device/v1"
        assert dev_port_local.get("peer") == id_port["peerId"], f"P0-02 missing peer in portable device: {dev_port_local}"

        # P0-03: Empty handoff list uses canonical `handoffs` key on both Linux and Portable
        for lbl, cbin, cdir, pid, sdk in (
            ("linux", args.linux_cli, dir_lin, "peer-synapselinux1", args.sdk_lib),
            ("portable", args.portable_cli, dir_port, "peer-portable00002", None),
        ):
            empty_ho = run_cmd([cbin], cdir, pid, ["handoff", "list", "--format", "json"], sdk_lib=sdk)
            assert empty_ho.get("schema") == "synapse.continuity.handoffs/v1", (lbl, empty_ho)
            assert "handoffs" in empty_ho and empty_ho["handoffs"] == [], f"P0-03 key mismatch on {lbl}: {empty_ho}"
            assert "offers" not in empty_ho, f"Legacy offers key still present on {lbl}: {empty_ho}"

        # Mutual Ed25519 pairing
        run_cmd(
            [args.linux_cli],
            dir_lin,
            "peer-synapselinux1",
            [
                "trust",
                "add",
                "--peer",
                id_port["peerId"],
                "--pubkey",
                id_port["pubkeyHex"],
                "--label",
                "Portable Cross-OS Node",
                "--format",
                "json",
            ],
            sdk_lib=args.sdk_lib,
        )
        run_cmd(
            [args.portable_cli],
            dir_port,
            "peer-portable00002",
            [
                "trust",
                "add",
                "--peer",
                id_lin["peerId"],
                "--pubkey",
                id_lin["pubkeyHex"],
                "--label",
                "Synapse Linux Z13",
                "--format",
                "json",
            ],
        )

        # 2. Direction A -> B: Synapse Linux OpenSSL Client -> Portable Builtin-Crypto Daemon
        port_b = pick_port()
        env_b = os.environ.copy()
        env_b["LC_ALL"] = "C"
        env_b["SYNAPSE_CONTINUITY_STATE_DIR"] = str(dir_port)
        env_b["SYNAPSE_CONTINUITY_PEER_ID"] = "peer-portable00002"
        daemon_b = subprocess.Popen(
            [args.portable_daemon, "--bind", "127.0.0.1", "--tcp-port", str(port_b), "--crypto", "required"],
            env=env_b,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            ready_b = wait_daemon_line(daemon_b, "portable-daemon-ready")
            assert ready_b.get("tcpPort") == port_b

            # Rogue untrusted client must fail closed
            rogue_file = tmp / "rogue.txt"
            rogue_file.write_text("untrusted", encoding="utf-8")
            rogue_failed = False
            try:
                run_cmd(
                    [args.portable_cli],
                    dir_rogue,
                    "peer-rogue00000003",
                    ["file", "send", "127.0.0.1", str(port_b), "--file", str(rogue_file), "--crypto", "--format", "json"],
                )
            except subprocess.CalledProcessError:
                rogue_failed = True
            assert rogue_failed, "Portable daemon failed to reject untrusted rogue peer!"

            payload_ab = b"Cross-OS SYC4 Payload: Synapse Linux -> Portable C17!\n" * 64
            src_ab = tmp / "from-linux.bin"
            src_ab.write_bytes(payload_ab)

            run_cmd(
                [args.linux_cli],
                dir_lin,
                "peer-synapselinux1",
                ["ntransport", "send", "--crypto", "127.0.0.1", str(port_b), "--device"],
                sdk_lib=args.sdk_lib,
            )
            wait_daemon_line(daemon_b, "A->B device")

            run_cmd(
                [args.linux_cli],
                dir_lin,
                "peer-synapselinux1",
                [
                    "file",
                    "send",
                    "127.0.0.1",
                    str(port_b),
                    "--file",
                    str(src_ab),
                    "--mime",
                    "application/octet-stream",
                    "--crypto",
                    "--format",
                    "json",
                ],
                sdk_lib=args.sdk_lib,
            )
            wait_daemon_line(daemon_b, "A->B file")

            run_cmd(
                [args.linux_cli],
                dir_lin,
                "peer-synapselinux1",
                [
                    "handoff",
                    "send",
                    "127.0.0.1",
                    str(port_b),
                    "--app",
                    "org.synapse.files",
                    "--uri",
                    "https://synapse-linux.github.io/continuity/",
                    "--title",
                    "Cross-Platform Docs",
                    "--ttl",
                    "300",
                    "--crypto",
                ],
                sdk_lib=args.sdk_lib,
            )
            wait_daemon_line(daemon_b, "A->B handoff")
        finally:
            stop_daemon(daemon_b)

        pend_b = run_cmd([args.portable_cli], dir_port, "peer-portable00002", ["transfer", "pending", "--format", "json"])
        assert pend_b["count"] == 1
        trx_b = pend_b["transfers"][0]
        assert trx_b["fileName"] == "from-linux.bin"
        assert trx_b["trust"] == "verified"
        saved_ab = tmp / "saved-on-portable.bin"
        save_res = run_cmd(
            [args.portable_cli],
            dir_port,
            "peer-portable00002",
            ["transfer", "save", trx_b["id"], "--out", str(saved_ab), "--format", "json"],
        )
        assert save_res["saved"] is True
        assert saved_ab.read_bytes() == payload_ab

        ho_b = run_cmd([args.portable_cli], dir_port, "peer-portable00002", ["handoff", "list", "--format", "json"])
        assert ho_b["count"] == 1
        assert ho_b["handoffs"][0]["uri"] == "https://synapse-linux.github.io/continuity/"

        peers_b = run_cmd([args.portable_cli], dir_port, "peer-portable00002", ["peers", "status", "--format", "json"])
        assert peers_b["count"] == 1
        assert peers_b["reports"][0]["peer"] == id_lin["peerId"]
        assert peers_b["reports"][0]["originProven"] is True

        # 3. Direction B -> A: Portable (and optional Windows .exe under Wine) -> Synapse Linux Daemon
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
                "--socket",
                str(dir_lin / "daemon.sock"),
                "--tcp-port",
                str(port_a),
                "--bind",
                "127.0.0.1",
                "--mdns",
                "off",
                "--crypto",
                "required",
            ],
            env=env_a,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            wait_daemon_line(daemon_a, "linux-daemon-ready")

            payload_ba = b"Cross-OS SYC4 Payload: Portable/Windows -> Synapse Linux!\n" * 48
            src_ba = tmp / "from-portable.txt"
            src_ba.write_bytes(payload_ba)

            run_cmd(
                [args.portable_cli],
                dir_port,
                "peer-portable00002",
                ["ntransport", "send", "--crypto", "127.0.0.1", str(port_a), "--device"],
            )
            dev_rx_a = wait_daemon_line(daemon_a, "B->A device (P0-02)")
            assert dev_rx_a["schema"] == "synapse.continuity.device-receive/v1"
            assert dev_rx_a["peer"] == id_port["peerId"]
            assert dev_rx_a["originProven"] is True

            run_cmd(
                [args.portable_cli],
                dir_port,
                "peer-portable00002",
                [
                    "file",
                    "send",
                    "127.0.0.1",
                    str(port_a),
                    "--file",
                    str(src_ba),
                    "--mime",
                    "text/plain",
                    "--crypto",
                    "--format",
                    "json",
                ],
            )
            wait_daemon_line(daemon_a, "B->A file")

            run_cmd(
                [args.portable_cli],
                dir_port,
                "peer-portable00002",
                [
                    "handoff",
                    "send",
                    "127.0.0.1",
                    str(port_a),
                    "--app",
                    "org.synapse.editor",
                    "--uri",
                    "https://synapse-linux.github.io/continuity/manual.html",
                    "--title",
                    "Resume Manual Section",
                    "--ttl",
                    "300",
                    "--crypto",
                    "--format",
                    "json",
                ],
            )
            wait_daemon_line(daemon_a, "B->A handoff")

            if args.win_cli and Path(args.win_cli).is_file():
                dir_win = tmp / "node-windows"
                dir_win.mkdir(mode=0o700)
                id_win = run_cmd(
                    ["wine", args.win_cli], dir_win, "peer-windows11pc01", ["identity", "--format", "json"], is_wine=True
                )
                win_dev = run_cmd(
                    ["wine", args.win_cli], dir_win, "peer-windows11pc01", ["device", "--format", "json"], is_wine=True
                )
                assert "Windows" in win_dev.get("os", ""), f"Unexpected Wine OS telemetry: {win_dev}"
                assert win_dev.get("peer") == id_win["peerId"]

                run_cmd(
                    [args.linux_cli],
                    dir_lin,
                    "peer-synapselinux1",
                    [
                        "trust",
                        "add",
                        "--peer",
                        id_win["peerId"],
                        "--pubkey",
                        id_win["pubkeyHex"],
                        "--label",
                        "Windows 11 Workstation",
                        "--format",
                        "json",
                    ],
                    sdk_lib=args.sdk_lib,
                )
                run_cmd(
                    ["wine", args.win_cli],
                    dir_win,
                    "peer-windows11pc01",
                    [
                        "trust",
                        "add",
                        "--peer",
                        id_lin["peerId"],
                        "--pubkey",
                        id_lin["pubkeyHex"],
                        "--label",
                        "ROG Flow Z13",
                        "--format",
                        "json",
                    ],
                    is_wine=True,
                )

                win_src = tmp / "from-windows11.md"
                win_payload = b"# Inviato da synapse-continuity.exe (Win32) verso Synapse Linux!\n"
                win_src.write_bytes(win_payload)
                win_src_z = "Z:" + str(win_src).replace("/", "\\")

                run_cmd(
                    ["wine", args.win_cli],
                    dir_win,
                    "peer-windows11pc01",
                    ["ntransport", "send", "--crypto", "127.0.0.1", str(port_a), "--device"],
                    is_wine=True,
                )
                wait_daemon_line(daemon_a, "Win->Linux device")

                run_cmd(
                    ["wine", args.win_cli],
                    dir_win,
                    "peer-windows11pc01",
                    [
                        "file",
                        "send",
                        "127.0.0.1",
                        str(port_a),
                        "--file",
                        win_src_z,
                        "--mime",
                        "text/markdown",
                        "--crypto",
                        "--format",
                        "json",
                    ],
                    is_wine=True,
                )
                wait_daemon_line(daemon_a, "Win->Linux file")
        finally:
            stop_daemon(daemon_a)

        pend_a = run_cmd(
            [args.linux_cli], dir_lin, "peer-synapselinux1", ["transfer", "pending", "--format", "json"], sdk_lib=args.sdk_lib
        )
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

        ho_a = run_cmd(
            [args.linux_cli], dir_lin, "peer-synapselinux1", ["handoff", "list", "--format", "json"], sdk_lib=args.sdk_lib
        )
        assert ho_a["count"] == 1
        assert ho_a["handoffs"][0]["uri"] == "https://synapse-linux.github.io/continuity/manual.html"

        peers_a = run_cmd(
            [args.linux_cli], dir_lin, "peer-synapselinux1", ["peers", "status", "--format", "json"], sdk_lib=args.sdk_lib
        )
        assert peers_a["count"] == expected_trxs

    mode_lbl = (
        "Linux OpenSSL <-> Portable C17 <-> Windows .exe (Wine)"
        if args.win_cli
        else "Linux OpenSSL <-> Portable C17"
    )
    print(f"cross-platform-syc4-wire: PASS ({mode_lbl})")


if __name__ == "__main__":
    main()
