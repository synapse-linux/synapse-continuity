#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""M04 end-to-end: graphical pairing invite/accept and per-peer capability grants.

Both directions between the native Linux engine and the portable C17 engine:
  1. `trust invite` on each node emits a `synapse://pair/v1` URI (+ SVG QR); the other node
     imports it with `trust accept-uri`. Both sides must derive the same SAS.
  2. Hostile/tampered URIs and self-pairing are rejected without touching the trust store.
  3. Default grants allow files; an explicit `grants set --scope files --deny` on the receiver
     makes the receiver refuse the next file (portable: explicit refusal code reaches the
     sender; native: daemon emits `peer-receive-denied/v1` and spools nothing).
  4. Device status (no grant scope) still flows; re-allowing restores delivery.
  5. `trust revoke` revokes every grant immediately.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile

_spec = importlib.util.spec_from_file_location(
    "xwire", Path(__file__).with_name("test-cross-platform-wire.py")
)
xwire = importlib.util.module_from_spec(_spec)
assert _spec.loader is not None
_spec.loader.exec_module(xwire)
pick_port, wait_daemon_line, stop_daemon, run_cmd = (
    xwire.pick_port, xwire.wait_daemon_line, xwire.stop_daemon, xwire.run_cmd
)


def run_raw(cli: str, state: Path, peer: str, args: list[str], sdk: str | None) -> subprocess.CompletedProcess:
    env = {**os.environ, "LC_ALL": "C", "SYNAPSE_CONTINUITY_PEER_ID": peer,
           "SYNAPSE_CONTINUITY_STATE_DIR": str(state),
           "SYNAPSE_CONTINUITY_SOCKET": str(state / "daemon.sock")}
    if sdk:
        env["LD_LIBRARY_PATH"] = sdk
    return subprocess.run([cli, *args], env=env, capture_output=True, text=True, timeout=15)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--linux-cli", required=True)
    ap.add_argument("--linux-daemon", required=True)
    ap.add_argument("--portable-cli", required=True)
    ap.add_argument("--portable-daemon", required=True)
    ap.add_argument("--sdk-lib", required=True)
    a = ap.parse_args()
    sdk = a.sdk_lib

    with tempfile.TemporaryDirectory(prefix="sc-m04-") as td:
        tmp = Path(td)
        dl, dp = tmp / "linux", tmp / "portable"
        dl.mkdir(mode=0o700)
        dp.mkdir(mode=0o700)
        PL, PP = "peer-synapselinux1", "peer-portable00002"
        L = lambda args: run_cmd([a.linux_cli], dl, PL, args, sdk_lib=sdk)  # noqa: E731
        P = lambda args: run_cmd([a.portable_cli], dp, PP, args)  # noqa: E731

        port_l, port_p = pick_port(), pick_port()
        inv_l = L(["trust", "invite", "--host", "127.0.0.1", "--port", str(port_l),
                   "--label", "Z13", "--qr", "svg", "--format", "json"])
        inv_p = P(["trust", "invite", "--host", "127.0.0.1", "--port", str(port_p),
                   "--label", "Win", "--qr", "svg", "--format", "json"])
        for inv, pid in ((inv_l, PL), (inv_p, PP)):
            assert inv["schema"] == "synapse.continuity.pair-invite/v1", inv
            assert inv["peerId"] == pid and inv["uri"].startswith("synapse://pair/v1?p=" + pid)
            assert inv["qrModules"] in (37, 45) and inv["qrSvg"].startswith("<svg"), inv["qrModules"]
            assert len(inv["uri"]) <= 154

        # Hostile / tampered / self URIs are rejected on both engines, trust store untouched.
        tampered = inv_p["uri"].replace("&k=", "&k=A", 1)
        tampered = tampered[: tampered.index("&k=") + 3] + tampered[tampered.index("&k=") + 4:]
        k = tampered.index("&k=") + 5
        tampered = tampered[:k] + ("B" if tampered[k] == "A" else "A") + tampered[k + 1:]
        for cli, st, pid, s in ((a.linux_cli, dl, PL, sdk), (a.portable_cli, dp, PP, None)):
            for bad in (tampered, "synapse://pair/v1?p=peer-x&exec=sh", "javascript:alert(1)"):
                r = run_raw(cli, st, pid, ["trust", "accept-uri", "--uri", bad, "--format", "json"], s)
                assert r.returncode != 0, (cli, bad, r.stdout)
            own = inv_l["uri"] if pid == PL else inv_p["uri"]
            r = run_raw(cli, st, pid, ["trust", "accept-uri", "--uri", own, "--format", "json"], s)
            assert r.returncode != 0 and "self-pair-rejected" in (r.stdout + r.stderr), r
        assert run_raw(a.linux_cli, dl, PL, ["trust", "list", "--format", "json"], sdk).stdout.count("peerId") == 0

        acc_l = L(["trust", "accept-uri", "--uri", inv_p["uri"], "--format", "json"])
        acc_p = P(["trust", "accept-uri", "--uri", inv_l["uri"], "--format", "json"])
        assert acc_l["status"] == "trusted" and acc_l["peerId"] == PP and acc_l["port"] == port_p
        assert acc_p["status"] == "trusted" and acc_p["peerId"] == PL and acc_p["port"] == port_l
        assert acc_l["sas"] == acc_p["sas"], (acc_l["sas"], acc_p["sas"])

        g = L(["grants", "list", "--peer", PP, "--format", "json"])
        grants = g["peers"][0]["grants"]
        assert grants["files"]["effective"] is True and grants["input"]["effective"] is False
        assert grants["clipboard-sync"]["allowed"] is False and grants["ai-agent"]["allowed"] is False

        payload = tmp / "doc.txt"
        payload.write_text("M04 grant enforcement payload\n" * 8, encoding="utf-8")

        # ---- Direction Linux -> Portable daemon ----
        env_p = {**os.environ, "LC_ALL": "C", "SYNAPSE_CONTINUITY_STATE_DIR": str(dp),
                 "SYNAPSE_CONTINUITY_PEER_ID": PP}
        dproc = subprocess.Popen([a.portable_daemon, "--bind", "127.0.0.1", "--tcp-port", str(port_p),
                                  "--crypto", "required"], env=env_p, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, text=True)
        try:
            wait_daemon_line(dproc, "portable-ready")
            send = ["file", "send", "127.0.0.1", str(port_p), "--file", str(payload), "--crypto",
                    "--format", "json"]
            L(send)
            wait_daemon_line(dproc, "L->P file allowed by default")
            P(["grants", "set", "--peer", PL, "--scope", "files", "--deny", "--format", "json"])
            r = run_raw(a.linux_cli, dl, PL, send, sdk)
            assert r.returncode != 0, f"denied file unexpectedly accepted: {r.stdout}"
            L(["ntransport", "send", "--crypto", "127.0.0.1", str(port_p), "--device"])
            wait_daemon_line(dproc, "L->P device still allowed")
            P(["grants", "set", "--peer", PL, "--scope", "files", "--allow", "--format", "json"])
            L(send)
            wait_daemon_line(dproc, "L->P file re-allowed")
        finally:
            stop_daemon(dproc)
        pend = P(["transfer", "pending", "--format", "json"])
        assert pend["count"] == 2, pend  # the denied transfer was never stored

        # Portable sender sees the explicit refusal code from a portable receiver.
        dq = tmp / "portable2"
        dq.mkdir(mode=0o700)
        PQ = "peer-portable00003"
        Q = lambda args: run_cmd([a.portable_cli], dq, PQ, args)  # noqa: E731
        inv_q = Q(["trust", "invite", "--format", "json"])
        P(["trust", "accept-uri", "--uri", inv_q["uri"], "--format", "json"])
        Q(["trust", "accept-uri", "--uri", inv_p["uri"], "--format", "json"])
        P(["grants", "set", "--peer", PQ, "--scope", "files", "--deny", "--format", "json"])
        dproc = subprocess.Popen([a.portable_daemon, "--bind", "127.0.0.1", "--tcp-port", str(port_p),
                                  "--crypto", "required"], env=env_p, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, text=True)
        try:
            wait_daemon_line(dproc, "portable-ready-2")
            r = run_raw(a.portable_cli, dq, PQ, ["file", "send", "127.0.0.1", str(port_p), "--file",
                                                 str(payload), "--crypto", "--format", "json"], None)
            assert r.returncode != 0 and "capability-denied-by-user" in r.stdout, r.stdout
        finally:
            stop_daemon(dproc)

        # ---- Direction Portable -> Linux daemon ----
        env_l = {**os.environ, "LC_ALL": "C", "LD_LIBRARY_PATH": sdk, "SYNAPSE_CONTINUITY_STATE_DIR": str(dl),
                 "SYNAPSE_CONTINUITY_PEER_ID": PL, "SYNAPSE_CONTINUITY_SOCKET": str(dl / "daemon.sock")}
        lproc = subprocess.Popen([a.linux_daemon, "--socket", str(dl / "daemon.sock"), "--tcp-port", str(port_l),
                                  "--bind", "127.0.0.1", "--mdns", "off", "--crypto", "required"],
                                 env=env_l, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            wait_daemon_line(lproc, "linux-ready")
            sendp = ["file", "send", "127.0.0.1", str(port_l), "--file", str(payload), "--crypto",
                     "--format", "json"]
            P(sendp)
            rx = wait_daemon_line(lproc, "P->L file allowed")
            assert rx["schema"] == "synapse.continuity.peer-receive/v1", rx
            L(["grants", "set", "--peer", PP, "--scope", "files", "--deny", "--format", "json"])
            run_raw(a.portable_cli, dp, PP, sendp, None)
            den = wait_daemon_line(lproc, "P->L file denied")
            assert den["schema"] == "synapse.continuity.peer-receive-denied/v1", den
            assert den["peer"] == PP and den["scope"] == "files"
            assert den["reason"] == "capability-denied-by-user"
            # Handoff (default-on scope) still delivered; revoke kills everything.
            P(["handoff", "send", "127.0.0.1", str(port_l), "--app", "org.synapse.files",
               "--uri", "https://synapse-linux.github.io/continuity/", "--ttl", "300", "--crypto"])
            wait_daemon_line(lproc, "P->L handoff allowed")
            L(["trust", "revoke", "--peer", PP, "--format", "json"])
            gl = L(["grants", "list", "--peer", PP, "--format", "json"])
            assert all(not v["effective"] for v in gl["peers"][0]["grants"].values()), gl
        finally:
            stop_daemon(lproc)
        pend_l = L(["transfer", "pending", "--format", "json"])
        n_pend = pend_l.get("count", len(pend_l.get("transfers", [])))
        assert n_pend == 1, pend_l

    print("m04-pairing-grants: PASS (invite/accept both engines, SAS parity, hostile URIs, "
          "grant deny/allow/revoke both directions)")


if __name__ == "__main__":
    main()
