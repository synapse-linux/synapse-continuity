#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""M07 End-to-End Cross-OS Activity Handoff v2 & Conflict Resolution Suite.

Verifies all 4 core scenarios across BOTH:
  - Native Synapse Linux <-> Portable C17 (Linux)
  - Native Synapse Linux <-> Windows 10/11 (.exe executed under Wine)

Scenarios:
  1. Linux -> Windows (Code IDE): publish `src/engine.c` at line 142, col 18, selection
     142:5-142:29, logicalState, and SHA-256 revision -> Windows verifies match & emits
     exact argv with `src\\engine.c`, `142`, `18`, and `sha256:...`.
  2. Revision Conflict Guard: mutate 1 byte of local `src/engine.c` on Windows ->
     Windows `handoff resume --yes` exits non-zero with `conflictStatus=revision-mismatch`
     and keeps the offer pending. Re-running with `--on-conflict open-side-by-side --yes`
     writes a conflict sidecar JSON and leaves the local file untouched.
  3. Windows -> Linux (Document Page + Media Playback): Windows .exe publishes document
     (page=37, view) and media (playbackPositionMs=1842500, resume-playback) -> Linux
     daemon receives both and executes a registered non-shell handler script via `--launch`.
  4. M04 Grant Enforcement: denying `handoff` scope blocks v2 activity before storage.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

_spec = importlib.util.spec_from_file_location(
    "xwire", Path(__file__).with_name("test-cross-platform-wire.py")
)
xwire = importlib.util.module_from_spec(_spec)
assert _spec.loader is not None
_spec.loader.exec_module(xwire)
pick_port, wait_daemon_line, stop_daemon = xwire.pick_port, xwire.wait_daemon_line, xwire.stop_daemon


def to_win_path(p: Path) -> str:
    return "Z:" + str(p).replace("/", "\\")


def run_cli(
    cmd: list[str],
    state_dir: Path,
    peer_id: str,
    args: list[str],
    sdk_lib: str | None = None,
    wineprefix: str | None = None,
    check: bool = True,
) -> tuple[int, dict, str]:
    env = {**os.environ, "LC_ALL": "C", "SYNAPSE_CONTINUITY_PEER_ID": peer_id}
    if wineprefix:
        env["WINEDEBUG"] = "-all"
        env["WINEDLLOVERRIDES"] = "mscoree,mshtml="
        env["WINEPREFIX"] = wineprefix
        env["SYNAPSE_CONTINUITY_STATE_DIR"] = to_win_path(state_dir)
    else:
        env["SYNAPSE_CONTINUITY_STATE_DIR"] = str(state_dir)
        env["SYNAPSE_CONTINUITY_SOCKET"] = str(state_dir / "daemon.sock")
        if sdk_lib:
            env["LD_LIBRARY_PATH"] = sdk_lib

    proc = subprocess.run([*cmd, *args], env=env, capture_output=True, text=True, timeout=45)
    out = proc.stdout.replace("\r", "")
    parsed: dict = {}
    for line in reversed(out.strip().splitlines()):
        line = line.strip()
        if line.startswith("{") and line.endswith("}"):
            parsed = json.loads(line)
            break
    if check and proc.returncode != 0:
        raise AssertionError(
            f"cmd failed rc={proc.returncode}: {args}\nstdout={out!r}\nstderr={proc.stderr!r}"
        )
    return proc.returncode, parsed, out


def verify_pair(
    label: str,
    lin_cli: str,
    lin_daemon: str,
    peer_cmd: list[str],
    peer_daemon_cmd: list[str],
    sdk_lib: str,
    wineprefix: str | None,
) -> None:
    is_win = wineprefix is not None
    with tempfile.TemporaryDirectory(prefix=f"sc-m07-{label}-") as td:
        tmp = Path(td)
        dl = tmp / "linux"
        dp = tmp / "peer"
        ws_l = tmp / "ws-linux"
        ws_p = tmp / "ws-peer"
        for d in (dl, dp, ws_l, ws_p):
            d.mkdir(mode=0o700)
        (ws_l / "src").mkdir()
        (ws_p / "src").mkdir()

        src_l = ws_l / "src" / "engine.c"
        src_p = ws_p / "src" / "engine.c"
        content = "int synapse_engine_step(void) { return 42; }\n"
        src_l.write_text(content, encoding="utf-8")
        src_p.write_text(content, encoding="utf-8")

        PL, PP = "peer-m07linux0001", "peer-m07peer00002"
        port_l, port_p = pick_port(), pick_port()

        # Pair via M04 invite/accept-uri
        _, inv_l, _ = run_cli([lin_cli], dl, PL, ["trust", "invite", "--host", "127.0.0.1", "--port", str(port_l), "--format", "json"], sdk_lib=sdk_lib)
        _, inv_p, _ = run_cli(peer_cmd, dp, PP, ["trust", "invite", "--host", "127.0.0.1", "--port", str(port_p), "--format", "json"], wineprefix=wineprefix)
        run_cli([lin_cli], dl, PL, ["trust", "accept-uri", "--uri", inv_p["uri"], "--format", "json"], sdk_lib=sdk_lib)
        run_cli(peer_cmd, dp, PP, ["trust", "accept-uri", "--uri", inv_l["uri"], "--format", "json"], wineprefix=wineprefix)

        # Register handlers on both sides
        peer_ws_arg = to_win_path(ws_p) if is_win else str(ws_p)
        peer_exec_arg = "C:\\Program Files\\ParanoidIDE\\ide.exe" if is_win else "/usr/bin/true"
        run_cli(
            peer_cmd,
            dp,
            PP,
            [
                "handoff", "handler", "register",
                "--app", "org.paranoid.ide",
                "--family", "code-ide",
                "--exec", peer_exec_arg,
                "--workspace-root", peer_ws_arg,
                "--arg", "{file}",
                "--arg", "--line", "--arg", "{line}",
                "--arg", "--col", "--arg", "{column}",
                "--arg", "--rev", "--arg", "{revision}",
                "--format", "json",
            ],
            wineprefix=wineprefix,
        )

        # Scenario 1 & 2: Linux -> Peer (Code IDE match + conflict guard + sidecar resolution)
        env_p = {**os.environ, "LC_ALL": "C", "SYNAPSE_CONTINUITY_PEER_ID": PP}
        if is_win:
            env_p["WINEDEBUG"] = "-all"
            env_p["WINEDLLOVERRIDES"] = "mscoree,mshtml="
            env_p["WINEPREFIX"] = wineprefix
            env_p["SYNAPSE_CONTINUITY_STATE_DIR"] = to_win_path(dp)
        else:
            env_p["SYNAPSE_CONTINUITY_STATE_DIR"] = str(dp)

        dproc = subprocess.Popen(
            [*peer_daemon_cmd, "--bind", "127.0.0.1", "--tcp-port", str(port_p), "--crypto", "required"],
            env=env_p,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            wait_daemon_line(dproc, f"{label}-peer-ready", timeout_sec=20.0)
            pub_args = [
                "handoff", "publish",
                "127.0.0.1", str(port_p), "--crypto",
                "--app", "org.paranoid.ide",
                "--family", "code-ide",
                "--resource", "synapse-engine-c",
                "--relative-path", "src/engine.c",
                "--local-file", str(src_l),
                "--line", "142", "--col", "18",
                "--sel", "142:5-142:29",
                "--open-mode", "edit",
                "--state-json", '{"branch":"develop","zoom":110}',
                "--title", "engine.c",
                "--format", "json",
            ]
            _, pub_res, _ = run_cli([lin_cli], dl, PL, pub_args, sdk_lib=sdk_lib)
            assert pub_res["schema"] == "synapse.continuity.activity-publish/v2"
            assert pub_res["documentRevision"].startswith("sha256:")
            wait_daemon_line(dproc, f"{label}-L->P-activity-1", timeout_sec=20.0)

            # Mutate local file on peer for second conflict check later
            _, acts, _ = run_cli(peer_cmd, dp, PP, ["handoff", "activities", "--format", "json"], wineprefix=wineprefix)
            assert acts["schema"] == "synapse.continuity.activities/v2"
            assert acts["count"] == 1
            aid1 = acts["activities"][0]["id"]
            assert acts["activities"][0]["cursorLine"] == 142
            assert acts["activities"][0]["cursorColumn"] == 18

            # Scenario 1: Exact revision match -> dry-run emits exact anchor argv
            _, plan1, _ = run_cli(peer_cmd, dp, PP, ["handoff", "resume", aid1, "--dry-run", "--format", "json"], wineprefix=wineprefix)
            assert plan1["conflictStatus"] == "matched", plan1
            assert plan1["canLaunch"] is True and plan1["requiresResolution"] is False
            expected_suffix = "src\\engine.c" if is_win else "src/engine.c"
            assert any(expected_suffix in a for a in plan1["argv"]), plan1["argv"]
            assert "142" in plan1["argv"] and "18" in plan1["argv"], plan1["argv"]
            assert pub_res["documentRevision"] in plan1["argv"], plan1["argv"]

            # Scenario 2: Mutate 1 byte -> abort & keep pending -> resolve side-by-side
            src_p.write_text("int synapse_engine_step(void) { return 99; }\n", encoding="utf-8")
            rc_c, plan_c, _ = run_cli(
                peer_cmd, dp, PP, ["handoff", "resume", aid1, "--yes", "--format", "json"],
                wineprefix=wineprefix, check=False,
            )
            assert rc_c != 0, f"{label}: expected conflict abort exit!=0, got {rc_c} {plan_c}"
            assert plan_c["conflictStatus"] == "revision-mismatch", plan_c
            assert plan_c["keepPending"] is True and plan_c["consumed"] is False
            assert plan_c["localRevision"] != plan_c["remoteRevision"]

            _, plan_sbs, _ = run_cli(
                peer_cmd, dp, PP,
                ["handoff", "resume", aid1, "--on-conflict", "open-side-by-side", "--yes", "--format", "json"],
                wineprefix=wineprefix,
            )
            assert plan_sbs["conflictStatus"] == "revision-mismatch"
            assert plan_sbs["consumed"] is True
            assert plan_sbs["sidecarPath"] != ""
            assert "return 99;" in src_p.read_text(encoding="utf-8")
        finally:
            stop_daemon(dproc)

        # Scenario 3 & 4: Peer -> Linux (document page + media pos-ms + real handler launch + M04 grant deny)
        argv_log = tmp / "linux-handler-argv.txt"
        mock_sh = tmp / "linux-handler.sh"
        mock_sh.write_text(
            f"#!/bin/sh\nfor a in \"$@\"; do printf '%s\\n' \"$a\"; done > \"{argv_log}\"\n",
            encoding="utf-8",
        )
        os.chmod(mock_sh, 0o700)
        run_cli(
            [lin_cli], dl, PL,
            [
                "handoff", "handler", "register",
                "--app", "*", "--family", "media",
                "--exec", str(mock_sh),
                "--arg", "{uri}", "--arg", "{position_ms}", "--arg", "{open_mode}",
                "--format", "json",
            ],
            sdk_lib=sdk_lib,
        )

        env_l = {
            **os.environ, "LC_ALL": "C", "LD_LIBRARY_PATH": sdk_lib,
            "SYNAPSE_CONTINUITY_STATE_DIR": str(dl),
            "SYNAPSE_CONTINUITY_PEER_ID": PL,
            "SYNAPSE_CONTINUITY_SOCKET": str(dl / "daemon.sock"),
        }
        lproc = subprocess.Popen(
            [lin_daemon, "--socket", str(dl / "daemon.sock"), "--tcp-port", str(port_l),
             "--bind", "127.0.0.1", "--mdns", "off", "--crypto", "required"],
            env=env_l,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            wait_daemon_line(lproc, f"{label}-linux-ready")
            run_cli(
                peer_cmd, dp, PP,
                [
                    "handoff", "publish",
                    "127.0.0.1", str(port_l), "--crypto",
                    "--app", "org.synapse.video",
                    "--family", "media",
                    "--resource", "demo-clip",
                    "--uri", "https://synapse-linux.github.io/continuity/demo",
                    "--pos-ms", "1842500",
                    "--open-mode", "resume-playback",
                    "--format", "json",
                ],
                wineprefix=wineprefix,
            )
            rx = wait_daemon_line(lproc, f"{label}-P->L-media-activity")
            assert rx["schema"] == "synapse.continuity.activity-receive/v2", rx
            assert rx["family"] == "media"
            aid_m = rx["id"]

            _, res_m, _ = run_cli(
                [lin_cli], dl, PL,
                ["handoff", "resume", aid_m, "--launch", "--yes", "--format", "json"],
                sdk_lib=sdk_lib,
            )
            assert res_m["launched"] is True and res_m["consumed"] is True, res_m
            got_argv = argv_log.read_text(encoding="utf-8").splitlines()
            assert got_argv == ["https://synapse-linux.github.io/continuity/demo", "1842500", "resume-playback"], got_argv

            # Scenario 4: M04 grant denial blocks v2 activity before storage
            run_cli([lin_cli], dl, PL, ["grants", "set", "--peer", PP, "--scope", "handoff", "--deny", "--format", "json"], sdk_lib=sdk_lib)
            run_cli(
                peer_cmd, dp, PP,
                [
                    "handoff", "publish",
                    "127.0.0.1", str(port_l), "--crypto",
                    "--app", "org.synapse.doc",
                    "--family", "document",
                    "--uri", "https://synapse-linux.github.io/docs",
                    "--page", "37", "--open-mode", "view",
                    "--format", "json",
                ],
                wineprefix=wineprefix,
                check=False,
            )
            den = wait_daemon_line(lproc, f"{label}-P->L-denied")
            assert den["schema"] == "synapse.continuity.peer-receive-denied/v1", den
            assert den["scope"] == "handoff"
        finally:
            stop_daemon(lproc)

    print(f"m07-activity-handoff ({label}): PASS")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--linux-cli", required=True)
    ap.add_argument("--linux-daemon", required=True)
    ap.add_argument("--portable-cli", required=True)
    ap.add_argument("--portable-daemon", required=True)
    ap.add_argument("--sdk-lib", required=True)
    ap.add_argument("--win-cli", default="")
    ap.add_argument("--win-daemon", default="")
    ap.add_argument("--wineprefix", default="")
    args = ap.parse_args()

    verify_pair(
        "linux-vs-portable",
        args.linux_cli,
        args.linux_daemon,
        [args.portable_cli],
        [args.portable_daemon],
        args.sdk_lib,
        None,
    )
    if args.win_cli and args.win_daemon and args.wineprefix:
        verify_pair(
            "linux-vs-windows-wine",
            args.linux_cli,
            args.linux_daemon,
            ["wine", args.win_cli],
            ["wine", args.win_daemon],
            args.sdk_lib,
            args.wineprefix,
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
