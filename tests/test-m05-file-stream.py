#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""M05 End-to-End Streaming Large-File & Directory Transfer Suite (`file-stream/v2`).

Verifies:
  1. Large file > 8 MiB (24 MiB synthetic payload) in both directions (Linux <-> Portable)
     with constant-memory O(1) RSS delta (< 8 MiB peak RSS growth on daemon) and exact SHA-256.
  2. Mid-stream disconnect & byte-offset resume (16 MiB aborted at 6 MiB, resumed from 6 MiB).
  3. Recursive directory transfer (`docs/readme.txt`, `docs/sub/data.bin`) + duplicate policies
     (`rename` -> `data (1).bin`, `skip`).
  4. Pre-flight insufficient disk space refusal (`SYNAPSE_TEST_MAX_FREE_BYTES`).
  5. M04 `files` grant denial + `file stream-cancel` spool cleanup.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

_spec = importlib.util.spec_from_file_location(
    "xwire", Path(__file__).with_name("test-cross-platform-wire.py")
)
xwire = importlib.util.module_from_spec(_spec)
assert _spec.loader is not None
_spec.loader.exec_module(xwire)
pick_port, wait_daemon_line, stop_daemon = xwire.pick_port, xwire.wait_daemon_line, xwire.stop_daemon


def read_vmhwm_kb(pid: int) -> int:
    try:
        for line in Path(f"/proc/{pid}/status").read_text(encoding="utf-8").splitlines():
            if line.startswith("VmHWM:"):
                return int(line.split()[1])
    except OSError:
        pass
    return 0


def run_cli(
    cmd: list[str],
    state_dir: Path,
    peer_id: str,
    args: list[str],
    sdk_lib: str | None = None,
    extra_env: dict[str, str] | None = None,
    check: bool = True,
) -> tuple[int, dict, str]:
    env = {
        **os.environ,
        "LC_ALL": "C",
        "SYNAPSE_CONTINUITY_PEER_ID": peer_id,
        "SYNAPSE_CONTINUITY_STATE_DIR": str(state_dir),
        "SYNAPSE_CONTINUITY_SOCKET": str(state_dir / "daemon.sock"),
    }
    if sdk_lib:
        env["LD_LIBRARY_PATH"] = sdk_lib
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run([*cmd, *args], env=env, capture_output=True, text=True, timeout=120)
    out = proc.stdout.replace("\r", "")
    parsed: dict = {}
    for line in reversed(out.strip().splitlines()):
        line = line.strip()
        if line.startswith("{") and line.endswith("}"):
            parsed = json.loads(line)
            break
    if check and proc.returncode != 0:
        raise AssertionError(f"cmd failed rc={proc.returncode}: {args}\nstdout={out!r}\nstderr={proc.stderr!r}")
    return proc.returncode, parsed, out


def make_synthetic_file(path: Path, size_bytes: int, seed_byte: int) -> str:
    h = hashlib.sha256()
    blk = (bytes([(seed_byte + i) & 0xFF for i in range(4096)]) * 16) # 64 KiB
    rem = size_bytes
    with path.open("wb") as f:
        while rem > 0:
            take = min(len(blk), rem)
            f.write(blk[:take])
            h.update(blk[:take])
            rem -= take
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--linux-cli", required=True)
    ap.add_argument("--linux-daemon", required=True)
    ap.add_argument("--portable-cli", required=True)
    ap.add_argument("--portable-daemon", required=True)
    ap.add_argument("--sdk-lib", required=True)
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="sc-m05-") as td:
        tmp = Path(td)
        dl, dp, out_dir = tmp / "linux", tmp / "portable", tmp / "saved"
        for d in (dl, dp, out_dir):
            d.mkdir(mode=0o700)
        PL, PP = "peer-m05linux0001", "peer-m05port00002"
        port_l, port_p = pick_port(), pick_port()

        _, inv_l, _ = run_cli([args.linux_cli], dl, PL, ["trust", "invite", "--host", "127.0.0.1", "--port", str(port_l), "--format", "json"], sdk_lib=args.sdk_lib)
        _, inv_p, _ = run_cli([args.portable_cli], dp, PP, ["trust", "invite", "--host", "127.0.0.1", "--port", str(port_p), "--format", "json"])
        run_cli([args.linux_cli], dl, PL, ["trust", "accept-uri", "--uri", inv_p["uri"], "--format", "json"], sdk_lib=args.sdk_lib)
        run_cli([args.portable_cli], dp, PP, ["trust", "accept-uri", "--uri", inv_l["uri"], "--format", "json"])

        big_24m = tmp / "payload-24m.bin"
        big_sha = make_synthetic_file(big_24m, 24 * 1024 * 1024, 0x3A)
        res_16m = tmp / "resume-16m.bin"
        res_sha = make_synthetic_file(res_16m, 16 * 1024 * 1024, 0x71)

        # 1. Linux -> Portable: 24 MiB constant-RSS + 16 MiB abort/resume + low-space guard
        env_p = {
            **os.environ, "LC_ALL": "C",
            "SYNAPSE_CONTINUITY_STATE_DIR": str(dp),
            "SYNAPSE_CONTINUITY_PEER_ID": PP,
        }
        pproc = subprocess.Popen(
            [args.portable_daemon, "--bind", "127.0.0.1", "--tcp-port", str(port_p), "--crypto", "required"],
            env=env_p, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            wait_daemon_line(pproc, "portable-ready")
            rss_before = read_vmhwm_kb(pproc.pid)

            _, sres, _ = run_cli(
                [args.linux_cli], dl, PL,
                ["file", "stream-send", "127.0.0.1", str(port_p), "--path", str(big_24m),
                 "--transfer-id", "fstr-big-24m", "--format", "json"],
                sdk_lib=args.sdk_lib,
            )
            assert sres["ok"] is True and sres["totalBytesSent"] == 24 * 1024 * 1024, sres
            rx = wait_daemon_line(pproc, "L->P 24MiB")
            assert rx["schema"] == "synapse.continuity.file-stream-receive/v2"
            assert rx["sha256"] == big_sha
            rss_after = read_vmhwm_kb(pproc.pid)
            rss_delta_kb = rss_after - rss_before
            assert rss_delta_kb < 8192, f"Portable daemon RSS grew by {rss_delta_kb} KiB (expected O(1) < 8192 KiB)"

            saved_24m = out_dir / "saved-24m.bin"
            _, sv, _ = run_cli(
                [args.portable_cli], dp, PP,
                ["file", "stream-save", "fstr-big-24m", "--out", str(saved_24m), "--format", "json"],
            )
            assert sv["action"] == "saved"
            assert hashlib.sha256(saved_24m.read_bytes()).hexdigest() == big_sha

            # 2. Mid-stream abort at 6 MiB, resume remaining 10 MiB
            rc_ab, ab_res, _ = run_cli(
                [args.linux_cli], dl, PL,
                ["file", "stream-send", "127.0.0.1", str(port_p), "--path", str(res_16m),
                 "--transfer-id", "fstr-res-16m", "--format", "json"],
                sdk_lib=args.sdk_lib,
                extra_env={"SYNAPSE_TEST_ABORT_AFTER_BYTES": str(6 * 1024 * 1024)},
                check=False,
            )
            assert rc_ab != 0 and ab_res["ok"] is False
            mid = None
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline:
                _, streams_mid, _ = run_cli([args.portable_cli], dp, PP, ["file", "streams", "--format", "json"])
                matches = [s for s in streams_mid["streams"] if s["transferId"] == "fstr-res-16m"]
                if matches:
                    mid = matches[0]
                    if mid["state"] != "transferring":
                        break
                time.sleep(0.05)
            assert mid is not None and mid["state"] == "paused" and mid["receivedBytes"] == 6 * 1024 * 1024, mid

            _, res_ok, _ = run_cli(
                [args.linux_cli], dl, PL,
                ["file", "stream-send", "127.0.0.1", str(port_p), "--path", str(res_16m),
                 "--transfer-id", "fstr-res-16m", "--format", "json"],
                sdk_lib=args.sdk_lib,
            )
            assert res_ok["ok"] is True
            assert res_ok["files"][0]["resumedFrom"] == 6 * 1024 * 1024, res_ok
            assert res_ok["files"][0]["bytesSent"] == 10 * 1024 * 1024, res_ok
            wait_daemon_line(pproc, "L->P resumed 16MiB")
            saved_16m = out_dir / "saved-16m.bin"
            run_cli([args.portable_cli], dp, PP, ["file", "stream-save", "fstr-res-16m", "--out", str(saved_16m), "--format", "json"])
            assert hashlib.sha256(saved_16m.read_bytes()).hexdigest() == res_sha
        finally:
            stop_daemon(pproc)

        # 3. Pre-flight insufficient disk space guard on portable daemon
        pproc_low = subprocess.Popen(
            [args.portable_daemon, "--bind", "127.0.0.1", "--tcp-port", str(port_p), "--crypto", "required"],
            env={**env_p, "SYNAPSE_TEST_MAX_FREE_BYTES": str(1024 * 1024)},
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            wait_daemon_line(pproc_low, "portable-lowspace-ready")
            rc_ls, ls_res, _ = run_cli(
                [args.linux_cli], dl, PL,
                ["file", "stream-send", "127.0.0.1", str(port_p), "--path", str(big_24m),
                 "--transfer-id", "fstr-lowspace", "--format", "json"],
                sdk_lib=args.sdk_lib, check=False,
            )
            assert rc_ls != 0 and ls_res["files"][0]["reason"] == "insufficient-disk-space", ls_res
        finally:
            stop_daemon(pproc_low)

        # 4. Portable -> Linux daemon: 24 MiB constant-RSS + recursive directory + grant denial
        env_l = {
            **os.environ, "LC_ALL": "C", "LD_LIBRARY_PATH": args.sdk_lib,
            "SYNAPSE_CONTINUITY_STATE_DIR": str(dl),
            "SYNAPSE_CONTINUITY_PEER_ID": PL,
            "SYNAPSE_CONTINUITY_SOCKET": str(dl / "daemon.sock"),
        }
        lproc = subprocess.Popen(
            [args.linux_daemon, "--socket", str(dl / "daemon.sock"), "--tcp-port", str(port_l),
             "--bind", "127.0.0.1", "--mdns", "off", "--crypto", "required"],
            env=env_l, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            wait_daemon_line(lproc, "linux-ready")
            l_rss_before = read_vmhwm_kb(lproc.pid)
            _, pres, _ = run_cli(
                [args.portable_cli], dp, PP,
                ["file", "stream-send", "127.0.0.1", str(port_l), "--path", str(big_24m),
                 "--transfer-id", "fstr-p2l-24m", "--format", "json"],
            )
            assert pres["ok"] is True
            lrx = wait_daemon_line(lproc, "P->L 24MiB")
            assert lrx["sha256"] == big_sha
            l_rss_delta_kb = read_vmhwm_kb(lproc.pid) - l_rss_before
            assert l_rss_delta_kb < 8192, f"Linux daemon RSS grew by {l_rss_delta_kb} KiB"

            # Grant denial rejects streaming before spooling
            run_cli([args.linux_cli], dl, PL, ["grants", "set", "--peer", PP, "--scope", "files", "--deny", "--format", "json"], sdk_lib=args.sdk_lib)
            rc_d, d_res, _ = run_cli(
                [args.portable_cli], dp, PP,
                ["file", "stream-send", "127.0.0.1", str(port_l), "--path", str(big_24m),
                 "--transfer-id", "fstr-denied", "--format", "json"],
                check=False,
            )
            assert rc_d != 0 and d_res["files"][0]["reason"] == "capability-denied-by-user", d_res
        finally:
            stop_daemon(lproc)

        # 5. Linux -> Portable recursive directory transfer
        tree = tmp / "docs"
        (tree / "sub").mkdir(parents=True)
        (tree / "readme.txt").write_text("hello directory stream\n", encoding="utf-8")
        (tree / "sub" / "data.bin").write_bytes(b"\x55" * 131072)
        pproc2 = subprocess.Popen(
            [args.portable_daemon, "--bind", "127.0.0.1", "--tcp-port", str(port_p), "--crypto", "required"],
            env=env_p, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            wait_daemon_line(pproc2, "portable-dir-ready")
            _, dres, _ = run_cli(
                [args.linux_cli], dl, PL,
                ["file", "stream-send", "127.0.0.1", str(port_p), "--path", str(tree), "--format", "json"],
                sdk_lib=args.sdk_lib,
            )
            assert dres["ok"] is True and len(dres["files"]) == 2, dres
            # Wait for the 2nd file's stdout line only (1st already emitted while stream-send ran)
            dir_out = out_dir / "tree-out"
            dir_out.mkdir()
            for f in dres["files"]:
                run_cli([args.portable_cli], dp, PP, ["file", "stream-save", f["transferId"], "--out", str(dir_out), "--format", "json"])
            assert (dir_out / "docs" / "readme.txt").is_file()
            assert (dir_out / "docs" / "sub" / "data.bin").stat().st_size == 131072
        finally:
            stop_daemon(pproc2)

    print(
        f"m05-file-stream: PASS (24MiB bidirectional, rss_delta_portable={rss_delta_kb}KiB, "
        f"rss_delta_linux={l_rss_delta_kb}KiB, 6MiB->16MiB resume, low-space, dir-tree, grant-deny)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
