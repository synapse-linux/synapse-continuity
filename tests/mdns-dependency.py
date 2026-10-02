# SPDX-License-Identifier: MIT
"""Fail-closed SDK/runtime dependency checks; no network/seat operations."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("--cli", required=True)
parser.add_argument("--daemon", required=True)
parser.add_argument("--sdk", required=True)
parser.add_argument("--wrong-library", required=True)
parser.add_argument("--core-root", required=True)
args = parser.parse_args()
source = Path(__file__).resolve().parent.parent
sdk = Path(args.sdk).resolve()
core = Path(args.core_root).resolve()
wrong = Path(args.wrong_library).resolve()
env = dict(os.environ, LC_ALL="C")
env.pop("LD_PRELOAD", None)

with tempfile.TemporaryDirectory(prefix="continuity-mdns-contract-") as temporary:
    root = Path(temporary)
    for name in ("missing-sdk", "old-sdk", "wrong-header"):
        selected = root / name
        if name == "missing-sdk":
            selected.mkdir()
        else:
            shutil.copytree(sdk, selected, symlinks=True)
            if name == "old-sdk":
                pc = selected / "usr/lib/pkgconfig/synapse-mdns.pc"
                text = pc.read_text().replace("Version: 0.1.0-alpha.1", "Version: 0.0.0")
                pc.write_text(text)
            else:
                header = selected / "usr/include/synapse/mdns.h"
                text = header.read_text().replace("#define SYNAPSE_MDNS_API_MAJOR 1U",
                                                 "#define SYNAPSE_MDNS_API_MAJOR 2U")
                header.write_text(text)
        result = subprocess.run(["make", "-j2", "all", "CORE_ROOT=" + str(core),
                                 "MDNS_ROOT=" + str(selected), "BUILD_DIR=" + str(root / (name + "-build"))],
                                cwd=source, env=env, capture_output=True, text=True, timeout=90)
        assert result.returncode != 0, name
        message = result.stdout + result.stderr
        expected = "unsupported libsynapse-mdns API header" if name == "wrong-header" else "SDK is required; no source/provider fallback"
        assert expected in message, (name, message)
        print(name + ": refused before a usable artifact: OK")

    for mode in ("missing-runtime", "wrong-major"):
        runtime = dict(env, LD_LIBRARY_PATH=str(core / "usr/lib"))
        if mode == "wrong-major":
            runtime["LD_LIBRARY_PATH"] = str(wrong) + ":" + runtime["LD_LIBRARY_PATH"]
        for binary in (args.cli, args.daemon):
            state = root / (mode + Path(binary).name)
            socket = state / "broker.sock"
            runtime["SYNAPSE_CONTINUITY_STATE_DIR"] = str(state)
            runtime["SYNAPSE_CONTINUITY_SOCKET"] = str(socket)
            argv = [binary, "--version"] if binary == args.cli else [binary, "--socket", str(socket)]
            result = subprocess.run(argv, env=runtime, capture_output=True, text=True, timeout=8)
            assert result.returncode != 0 and not result.stdout, (mode, binary, result)
            expected = "unsupported libsynapse-mdns API major=2" if mode == "wrong-major" else "libsynapse-mdns.so.1"
            assert expected in result.stderr, (mode, binary, result.stderr)
            assert not state.exists() and not socket.exists(), "dependency failure must precede mutation/readiness"
        print(mode + ": CLI/broker refusal, no state/socket/readiness or direct fallback: OK")
print("libsynapse-mdns dependency boundary: PASS")
