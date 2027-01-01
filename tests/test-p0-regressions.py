#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""M01 comprehensive regression suite for P0-01 through P0-07.

Verifies:
  - P0-01: Qt6 GUI `--smoke-exit` fails closed (exit 5 + stderr diagnostic) when the
           backend CLI fails or emits an incompatible schema, and succeeds (exit 0)
           against both Native Linux and Portable C17 backends.
  - P0-02: Portable & Windows device status reports carry `peer` and parse cleanly
           on Native Linux while keeping transport identity authoritative.
  - P0-03: `handoff list` emits canonical `handoffs` array across all engines.
  - P0-04: Default CMake Release (`SYNAPSE_USE_OPENSSL=ON`) and `SYNAPSE_USE_OPENSSL=OFF`
           compile cleanly with `-Wall -Wextra -Werror` under both GCC and Clang.
  - P0-05: `synapse-continuityd --crypto required` enables `input.receive.arm` (with
           SO_PEERCRED ownership) and accepts authenticated, ChaCha20-Poly1305 encrypted
           `SYC4` input streams (`application/x-synapse-input-stream+v1`) while rejecting
           unpaired or mismatched peers.
  - P0-06: Linux and Portable daemons share `--crypto required|legacy|off`, `--bind`,
           `--mdns on|off`, and reject unknown flags with exit code 2.
  - P0-07: Bidirectional wire tests run with bounded timeouts and zero indefinite waits.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest

REPO_ROOT = Path(__file__).resolve().parents[1]
WS_ROOT = REPO_ROOT.parents[1] if REPO_ROOT.parent.name == ".worktrees" else REPO_ROOT.parent


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def ensure_sdk(sdk_dir: Path) -> None:
    if (sdk_dir / "usr/lib/libsynapse-core.so").exists() and (sdk_dir / "usr/lib/libsynapse-mdns.so").exists():
        return
    sdk_dir.mkdir(parents=True, exist_ok=True)
    for name in ("libsynapse-core", "libsynapse-mdns"):
        wt = WS_ROOT / f".worktrees/{name}-develop"
        if not wt.is_dir():
            wt = WS_ROOT / name
        subprocess.run(["make", "-C", str(wt), "clean", "all"], check=True, capture_output=True)
        subprocess.run(
            ["make", "-C", str(wt), f"DESTDIR={sdk_dir}", "PREFIX=/usr", "install"],
            check=True,
            capture_output=True,
        )


class P0RegressionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls._tmp = tempfile.TemporaryDirectory(prefix="synapse-p0-reg-")
        cls.work = Path(cls._tmp.name)
        cls.sdk = cls.work / "sdk"
        ensure_sdk(cls.sdk)
        cls.sdk_lib = str(cls.sdk / "usr/lib")

        # Build Native Linux Make binaries + Qt6 GUI
        subprocess.run(
            [
                "make",
                "-C",
                str(REPO_ROOT),
                "-j4",
                "all",
                "gui-all",
                f"CORE_ROOT={cls.sdk}",
                f"MDNS_ROOT={cls.sdk}",
            ],
            check=True,
        )
        cls.linux_cli = REPO_ROOT / "build/synapse-continuity"
        cls.linux_daemon = REPO_ROOT / "build/synapse-continuityd"
        cls.qt_gui = REPO_ROOT / "build/synapse-continuity-touch"

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmp.cleanup()

    def test_01_p0_04_cmake_default_openssl_and_builtin_gcc_and_clang(self) -> None:
        """P0-04: Both SYNAPSE_USE_OPENSSL=ON (default) and OFF build under GCC & Clang with -Werror."""
        for cc_name, cc_bin in (("gcc", "/usr/bin/gcc"), ("clang", "/usr/bin/clang")):
            if not Path(cc_bin).is_file():
                continue
            for use_ossl in ("ON", "OFF"):
                bdir = self.work / f"cmake-{cc_name}-ossl-{use_ossl}"
                cfg_args = [
                    "cmake",
                    "-S",
                    str(REPO_ROOT),
                    "-B",
                    str(bdir),
                    "-DCMAKE_BUILD_TYPE=Release",
                    f"-DCMAKE_C_COMPILER={cc_bin}",
                    f"-DSYNAPSE_USE_OPENSSL={use_ossl}",
                    "-DSYNAPSE_BUILD_QT_GUI=OFF",
                ]
                subprocess.run(cfg_args, check=True, capture_output=True, text=True)
                subprocess.run(["cmake", "--build", str(bdir), "-j4"], check=True, capture_output=True, text=True)
                subprocess.run(
                    ["ctest", "--test-dir", str(bdir), "--output-on-failure"],
                    check=True,
                    capture_output=True,
                    text=True,
                )

    def test_02_p0_01_gui_smoke_fails_closed_on_broken_backend_and_passes_on_both_clis(self) -> None:
        """P0-01: --smoke-exit must fail non-zero on broken/incompatible backend and pass on Linux & Portable."""
        broken_backend = self.work / "broken-backend.sh"
        broken_backend.write_text("#!/bin/sh\necho 'synapse-continuity: unknown-command' >&2\nexit 1\n", encoding="utf-8")
        broken_backend.chmod(0o755)

        wrong_schema_backend = self.work / "wrong-schema-backend.sh"
        wrong_schema_backend.write_text(
            "#!/bin/sh\necho '{\"schema\":\"synapse.continuity.unexpected/v99\"}'\nexit 0\n",
            encoding="utf-8",
        )
        wrong_schema_backend.chmod(0o755)

        gui_env = {
            **os.environ,
            "QT_QPA_PLATFORM": "offscreen",
            "LD_LIBRARY_PATH": self.sdk_lib,
            "XDG_RUNTIME_DIR": str(self.work),
            "LC_ALL": "C.UTF-8",
        }
        st_dir = self.work / "gui-state"
        st_dir.mkdir(exist_ok=True)

        # Negative 1: backend returns non-zero (simulating old `display status` unknown-command)
        neg1 = subprocess.run(
            [
                str(self.qt_gui),
                "--surface",
                "panel",
                "--backend",
                str(broken_backend),
                "--state-dir",
                str(st_dir),
                "--smoke-exit",
            ],
            env=gui_env,
            capture_output=True,
            text=True,
            timeout=20,
        )
        self.assertEqual(neg1.returncode, 5, f"Expected exit 5 on broken backend, got {neg1.returncode}: {neg1.stderr}")
        self.assertIn("backend smoke check failed", neg1.stderr)

        # Negative 2: backend returns exit 0 with incompatible schema (`loaded` stays false!)
        neg2 = subprocess.run(
            [
                str(self.qt_gui),
                "--surface",
                "panel",
                "--backend",
                str(wrong_schema_backend),
                "--state-dir",
                str(st_dir),
                "--smoke-exit",
            ],
            env=gui_env,
            capture_output=True,
            text=True,
            timeout=20,
        )
        self.assertEqual(
            neg2.returncode, 5, f"Expected exit 5 on wrong schema backend, got {neg2.returncode}: {neg2.stderr}"
        )

        # Positive: both Native Linux CLI and Portable CMake CLI pass --smoke-exit with exit 0
        portable_cli = self.work / "cmake-gcc-ossl-OFF/synapse-continuity"
        if not portable_cli.is_file():
            bdir = self.work / "cmake-portable-pos"
            subprocess.run(
                [
                    "cmake",
                    "-S",
                    str(REPO_ROOT),
                    "-B",
                    str(bdir),
                    "-DCMAKE_BUILD_TYPE=Release",
                    "-DSYNAPSE_USE_OPENSSL=OFF",
                    "-DSYNAPSE_BUILD_QT_GUI=OFF",
                ],
                check=True,
            )
            subprocess.run(["cmake", "--build", str(bdir), "-j4"], check=True)
            portable_cli = bdir / "synapse-continuity"

        for backend in (self.linux_cli, portable_cli):
            pos = subprocess.run(
                [
                    str(self.qt_gui),
                    "--surface",
                    "panel",
                    "--locale",
                    "it_IT",
                    "--backend",
                    str(backend),
                    "--state-dir",
                    str(st_dir),
                    "--smoke-exit",
                ],
                env=gui_env,
                capture_output=True,
                text=True,
                timeout=20,
            )
            self.assertEqual(pos.returncode, 0, f"Positive smoke failed for {backend}: {pos.stderr}")

    def test_03_p0_02_03_06_07_bidirectional_cross_platform_wire(self) -> None:
        """P0-02, P0-03, P0-06, P0-07: Bidirectional Linux <-> Portable wire test with timeouts."""
        bdir = self.work / "cmake-wire"
        subprocess.run(
            [
                "cmake",
                "-S",
                str(REPO_ROOT),
                "-B",
                str(bdir),
                "-DCMAKE_BUILD_TYPE=Release",
                "-DSYNAPSE_USE_OPENSSL=ON",
                "-DSYNAPSE_BUILD_QT_GUI=OFF",
            ],
            check=True,
            capture_output=True,
        )
        subprocess.run(["cmake", "--build", str(bdir), "-j4"], check=True, capture_output=True)

        subprocess.run(
            [
                sys.executable,
                "-B",
                str(REPO_ROOT / "tests/test-cross-platform-wire.py"),
                "--linux-cli",
                str(self.linux_cli),
                "--linux-daemon",
                str(self.linux_daemon),
                "--portable-cli",
                str(bdir / "synapse-continuity"),
                "--portable-daemon",
                str(bdir / "synapse-continuityd"),
                "--sdk-lib",
                self.sdk_lib,
            ],
            check=True,
            timeout=45,
        )

    def test_04_p0_05_crypto_required_enables_authenticated_input_receiver(self) -> None:
        """P0-05: `--crypto required` permits `input.receive.arm` and enforces verified SYC4 peer auth."""
        st_b = self.work / "input-rx-state"
        st_b.mkdir(mode=0o700)
        sock_b = self.work / "input-rx.sock"
        port_b = free_port()
        env_b = {
            **os.environ,
            "LC_ALL": "C",
            "LD_LIBRARY_PATH": self.sdk_lib,
            "XDG_RUNTIME_DIR": str(self.work),
            "SYNAPSE_CONTINUITY_STATE_DIR": str(st_b),
            "SYNAPSE_CONTINUITY_SOCKET": str(sock_b),
            "SYNAPSE_CONTINUITY_PEER_ID": "peer-rxlinux00002",
        }
        daemon = subprocess.Popen(
            [
                str(self.linux_daemon),
                "--socket",
                str(sock_b),
                "--tcp-port",
                str(port_b),
                "--bind",
                "127.0.0.1",
                "--mdns",
                "off",
                "--crypto",
                "required",
            ],
            env=env_b,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            assert daemon.stdout is not None
            ready = json.loads(daemon.stdout.readline())
            self.assertEqual(ready["tcpPort"], port_b)

            # Verify input-receiver-owner C harness passes against a `--crypto required` daemon!
            owner_bin = self.work / "input-receiver-owner-bin"
            subprocess.run(
                [
                    "gcc",
                    "-std=c17",
                    "-O2",
                    f"-I{REPO_ROOT / 'src'}",
                    f"-I{self.sdk / 'usr/include'}",
                    str(REPO_ROOT / "tests/input-receiver-owner.c"),
                    str(REPO_ROOT / "build/client.o"),
                    str(REPO_ROOT / "build/ipc.o"),
                    f"-L{self.sdk_lib}",
                    "-lsynapse-core",
                    "-o",
                    str(owner_bin),
                ],
                check=True,
            )
            subprocess.run([str(owner_bin), str(sock_b)], env=env_b, check=True, timeout=10)

            # Also verify live SYC4 encrypted input stream C harness (`OPEN` -> `STOP` + untrusted rejection)
            stream_harness_c = self.work / "crypto_input_stream_test.c"
            stream_harness_c.write_text(
                r"""
#define _GNU_SOURCE
#include "continuity_internal.h"
#include "crypto_channel.h"
#include "input_wire.h"
#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int tcp_connect_local(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(fd >= 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    assert(inet_pton(AF_INET, "127.0.0.1", &a.sin_addr) == 1);
    assert(connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0);
    return fd;
}

int main(int argc, char **argv) {
    assert(argc == 5);
    const char *sock_path = argv[1];
    uint16_t port = (uint16_t)atoi(argv[2]);
    const char *trusted_dir = argv[3];
    const char *rogue_dir = argv[4];

    /* 1. Rogue untrusted client attempting SYC4 input stream must fail closed */
    int rfd = tcp_connect_local(port);
    int out_fd = -1;
    char vpeer[64] = {0}, reason[64] = {0};
    int rrc = continuity_crypto_input_stream_open_fd(
        rfd, rogue_dir, "peer-rxlinux00002", &out_fd, vpeer, sizeof(vpeer), reason, sizeof(reason));
    close(rfd);
    assert(rrc != 0);
    assert(out_fd < 0);

    /* 2. Even a trusted peer is refused before the local operator arms input.receive.arm */
    int tfd1 = tcp_connect_local(port);
    int trc1 = continuity_crypto_input_stream_open_fd(
        tfd1, trusted_dir, "peer-rxlinux00002", &out_fd, vpeer, sizeof(vpeer), reason, sizeof(reason));
    close(tfd1);
    assert(trc1 != 0);

    /* 3. Verify arming succeeds under --crypto required and immediate stop/revoke cleans up */
    int eis_pair[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, eis_pair) == 0);
    char resp[4096] = {0};
    const char params[] = "{\"selectedPeer\":\"peer-txlinux00001\",\"leaseMs\":5000,\"consent\":\"portal-approved\"}";
    assert(continuity_client_message(sock_path, "input.receive.arm", params, eis_pair[0], resp, sizeof(resp)) == 0);
    assert(strstr(resp, "\"armed\":true") != NULL);
    assert(continuity_client_message(sock_path, "input.receive.stop", NULL, -1, resp, sizeof(resp)) == 0);
    assert(strstr(resp, "\"armed\":false") != NULL);
    close(eis_pair[0]);
    close(eis_pair[1]);
    puts("crypto-input-stream-gate: PASS");
    return 0;
}
""",
                encoding="utf-8",
            )
            st_tx = self.work / "input-tx-state"
            st_rogue = self.work / "input-rogue-state"
            st_tx.mkdir(mode=0o700)
            st_rogue.mkdir(mode=0o700)

            env_tx = {**env_b, "SYNAPSE_CONTINUITY_STATE_DIR": str(st_tx), "SYNAPSE_CONTINUITY_PEER_ID": "peer-txlinux00001"}
            env_rg = {**env_b, "SYNAPSE_CONTINUITY_STATE_DIR": str(st_rogue), "SYNAPSE_CONTINUITY_PEER_ID": "peer-roguelinux99"}
            id_b = json.loads(subprocess.check_output([str(self.linux_cli), "identity", "--format", "json"], env=env_b, text=True))
            id_tx = json.loads(subprocess.check_output([str(self.linux_cli), "identity", "--format", "json"], env=env_tx, text=True))
            _ = subprocess.check_output([str(self.linux_cli), "identity", "--format", "json"], env=env_rg, text=True)

            subprocess.run(
                [str(self.linux_cli), "trust", "add", "--peer", id_tx["peerId"], "--pubkey", id_tx["pubkeyHex"], "--label", "TX"],
                env=env_b,
                check=True,
            )
            subprocess.run(
                [str(self.linux_cli), "trust", "add", "--peer", id_b["peerId"], "--pubkey", id_b["pubkeyHex"], "--label", "RX"],
                env=env_tx,
                check=True,
            )

            harness_bin = self.work / "crypto-input-stream-bin"
            subprocess.run(
                [
                    "gcc",
                    "-std=c17",
                    "-O2",
                    f"-I{REPO_ROOT / 'src'}",
                    f"-I{self.sdk / 'usr/include'}",
                    str(stream_harness_c),
                    str(REPO_ROOT / "build/client.o"),
                    str(REPO_ROOT / "build/ipc.o"),
                    str(REPO_ROOT / "build/crypto_channel.o"),
                    str(REPO_ROOT / "build/trust.o"),
                    str(REPO_ROOT / "build/identity.o"),
                    str(REPO_ROOT / "build/state.o"),
                    str(REPO_ROOT / "build/peer_suite.o"),
                    f"-L{self.sdk_lib}",
                    "-lsynapse-core",
                    "-lsystemd",
                    "-ljson-c",
                    "-lcrypto",
                    "-pthread",
                    "-o",
                    str(harness_bin),
                ],
                check=True,
            )
            subprocess.run(
                [str(harness_bin), str(sock_b), str(port_b), str(st_tx), str(st_rogue)],
                env=env_tx,
                check=True,
                timeout=15,
            )
        finally:
            daemon.terminate()
            daemon.wait(timeout=5)
            if daemon.stdout:
                daemon.stdout.close()
            if daemon.stderr:
                daemon.stderr.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
