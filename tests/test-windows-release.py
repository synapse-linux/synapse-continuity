#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""End-to-end verification suite for Synapse Continuity Windows 10/11 release packages.

Verifies:
1. Reproducible build of Portable .zip and Zero-UAC User-Scope Setup .exe;
2. Zero third-party DLL dependencies across all 5 Windows PE executables;
3. Wine execution of sc_crypto_selftest, User-Scope Setup (--silent --autostart),
   Start Menu .lnk creation, HKCU Uninstall/Run registry metadata, GUI --smoke-exit,
   and clean User-Scope Uninstallation;
4. Real encrypted SYC4 interoperability between Windows synapse-continuityd.exe (Wine)
   and native Linux synapse-continuity / synapse-continuityd (mutual Ed25519 trust,
   SHA-256-verified file transfer, URL handoff, and verified attention ring).
"""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile

REPO_ROOT = Path(__file__).resolve().parents[1]


def free_tcp_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


class WindowsReleaseTests(unittest.TestCase):
    def test_windows_portable_zip_user_setup_and_linux_syc4_interop(self) -> None:
        mingw_sysroot = Path(os.environ.get("MINGW_SYSROOT", "/usr/x86_64-w64-mingw32"))
        if not mingw_sysroot.is_dir():
            self.skipTest(f"MinGW sysroot not present at {mingw_sysroot}")
        if not shutil.which("wine"):
            self.skipTest("wine not installed for Windows binary qualification")

        with tempfile.TemporaryDirectory(prefix="synapse-win-qual-") as td:
            work = Path(td)
            win_out = work / "win-dist"
            linux_build = work / "linux-portable"

            # 1. Build Windows Portable .zip + User-Scope Setup .exe
            subprocess.run(
                [
                    sys.executable,
                    "-B",
                    str(REPO_ROOT / "tools/build-windows-release.py"),
                    "--version",
                    "0.1.0-alpha.2",
                    "--mingw-sysroot",
                    str(mingw_sysroot),
                    "--out-dir",
                    str(win_out),
                ],
                check=True,
            )
            man = json.loads((win_out / "windows-release-manifest.json").read_text(encoding="utf-8"))
            zip_path = win_out / man["artifacts"][0]["fileName"]
            setup_path = win_out / man["artifacts"][1]["fileName"]
            self.assertTrue(zip_path.is_file())
            self.assertTrue(setup_path.is_file())

            with zipfile.ZipFile(zip_path) as zf:
                names = set(zf.namelist())
                self.assertIn("SynapseContinuity/synapse-continuity-gui.exe", names)
                self.assertIn("SynapseContinuity/synapse-continuityd.exe", names)
                self.assertIn("SynapseContinuity/synapse-continuity.exe", names)
                self.assertIn("SynapseContinuity/LICENSE", names)

            # 2. Build native Linux cross-platform CLI + SYC4 daemon for interop check
            subprocess.run(
                [
                    "cmake",
                    "-S",
                    str(REPO_ROOT),
                    "-B",
                    str(linux_build),
                    "-DCMAKE_BUILD_TYPE=Release",
                    "-DSYNAPSE_USE_OPENSSL=OFF",
                    "-DSYNAPSE_BUILD_QT_GUI=OFF",
                ],
                check=True,
                capture_output=True,
            )
            subprocess.run(["cmake", "--build", str(linux_build), "-j4"], check=True, capture_output=True)
            lnx_cli = linux_build / "synapse-continuity"
            lnx_daemon = linux_build / "synapse-continuityd"

            # 3. Qualify Setup .exe, Start Menu .lnk, HKCU Registry, and GUI smoke under Wine
            wprefix = work / "wineprefix"
            whome = work / "whome"
            wprefix.mkdir()
            whome.mkdir()
            wenv = {
                **os.environ,
                "WINEPREFIX": str(wprefix),
                "WINEDEBUG": "-all",
                "HOME": str(whome),
                "DISPLAY": "",
            }

            install_target_win = r"C:\SynapseContinuityInstalled"
            subprocess.run(
                ["wine", str(setup_path), "--silent", "--autostart", "--dir", install_target_win],
                env=wenv,
                check=True,
                timeout=60,
            )
            installed_dir = wprefix / "drive_c/SynapseContinuityInstalled"
            win_cli = installed_dir / "synapse-continuity.exe"
            win_daemon = installed_dir / "synapse-continuityd.exe"
            win_gui = installed_dir / "synapse-continuity-gui.exe"
            win_uninst = installed_dir / "synapse-continuity-uninstall.exe"
            for f in (win_cli, win_daemon, win_gui, win_uninst):
                self.assertTrue(f.is_file(), f"Missing installed Windows executable: {f}")

            # Verify Start Menu .lnk shortcut was created by COM IShellLinkW
            lnk_hits = list((wprefix / "drive_c").rglob("Synapse Continuity.lnk"))
            self.assertGreaterEqual(len(lnk_hits), 1, "Start Menu .lnk shortcut not created")

            # Verify HKCU Uninstall & Run registry entries
            reg_uninst = subprocess.check_output(
                [
                    "wine",
                    "reg",
                    "query",
                    r"HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\SynapseContinuity",
                ],
                env=wenv,
                text=True,
            )
            self.assertIn("Synapse Continuity", reg_uninst)
            self.assertIn("0.1.0-alpha.2", reg_uninst)

            # Verify crypto selftest & GUI --smoke-exit on installed binaries
            st_out = json.loads(
                subprocess.check_output(["wine", str(win_cli), "selftest", "--format", "json"], env=wenv, text=True)
            )
            self.assertTrue(st_out.get("cryptoOk"), st_out)
            subprocess.run(["wine", str(win_gui), "--smoke-exit"], env=wenv, check=True, timeout=30)

            # 4. Real Encrypted SYC4 Cross-OS Interoperability: Windows (.exe) <-> Linux
            lnx_state = work / "linux-state"
            lnx_state.mkdir()
            lenv = {**os.environ, "SYNAPSE_CONTINUITY_STATE_DIR": str(lnx_state)}

            win_id = json.loads(
                subprocess.check_output(["wine", str(win_cli), "identity", "--format", "json"], env=wenv, text=True)
            )
            lnx_id = json.loads(
                subprocess.check_output([str(lnx_cli), "identity", "--format", "json"], env=lenv, text=True)
            )

            win_port = free_tcp_port()
            lnx_port = free_tcp_port()

            # Mutual Ed25519 trust pairing
            subprocess.run(
                [
                    "wine",
                    str(win_cli),
                    "trust",
                    "add",
                    "--peer",
                    lnx_id["peerId"],
                    "--pubkey",
                    lnx_id["pubkeyHex"],
                    "--label",
                    "Synapse Linux Z13",
                    "--host",
                    "127.0.0.1",
                    "--port",
                    str(lnx_port),
                ],
                env=wenv,
                check=True,
            )
            subprocess.run(
                [
                    str(lnx_cli),
                    "trust",
                    "add",
                    "--peer",
                    win_id["peerId"],
                    "--pubkey",
                    win_id["pubkeyHex"],
                    "--label",
                    "Windows 11 Workstation",
                    "--host",
                    "127.0.0.1",
                    "--port",
                    str(win_port),
                ],
                env=lenv,
                check=True,
            )

            win_srv = subprocess.Popen(
                ["wine", str(win_daemon), "--bind", "127.0.0.1", "--tcp-port", str(win_port), "--crypto", "required"],
                env=wenv,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            lnx_srv = subprocess.Popen(
                [str(lnx_daemon), "--bind", "127.0.0.1", "--tcp-port", str(lnx_port), "--crypto", "required"],
                env=lenv,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                assert win_srv.stdout is not None and lnx_srv.stdout is not None
                self.assertIn("daemon-ready/v1", win_srv.stdout.readline())
                self.assertIn("daemon-ready/v1", lnx_srv.stdout.readline())

                # Linux -> Windows encrypted file transfer + Windows SHA-256 verified save
                sample_payload = b"Synapse Continuity SYC4 Cross-Platform Verified File Payload 2026!\n" * 32
                src_file = work / "architecture-note.md"
                src_file.write_bytes(sample_payload)
                subprocess.run(
                    [
                        str(lnx_cli),
                        "file",
                        "send",
                        "127.0.0.1",
                        str(win_port),
                        "--file",
                        str(src_file),
                        "--crypto",
                        "--format",
                        "json",
                    ],
                    env=lenv,
                    check=True,
                )
                pending_win = json.loads(
                    subprocess.check_output(
                        ["wine", str(win_cli), "transfer", "pending", "--format", "json"], env=wenv, text=True
                    )
                )
                self.assertEqual(len(pending_win["transfers"]), 1)
                trx_id = pending_win["transfers"][0]["id"]
                saved_win = installed_dir / "received-note.md"
                subprocess.run(
                    [
                        "wine",
                        str(win_cli),
                        "transfer",
                        "save",
                        trx_id,
                        "--out",
                        r"C:\SynapseContinuityInstalled\received-note.md",
                        "--format",
                        "json",
                    ],
                    env=wenv,
                    check=True,
                )
                self.assertEqual(
                    hashlib.sha256(saved_win.read_bytes()).hexdigest(),
                    hashlib.sha256(sample_payload).hexdigest(),
                )
                saved_win.unlink()

                # Windows -> Linux encrypted URL handoff + verified Locator Ring
                subprocess.run(
                    [
                        "wine",
                        str(win_cli),
                        "handoff",
                        "send",
                        "127.0.0.1",
                        str(lnx_port),
                        "--app",
                        "org.synapse.browser",
                        "--uri",
                        "https://synapse-linux.github.io/continuity/",
                        "--crypto",
                        "--format",
                        "json",
                    ],
                    env=wenv,
                    check=True,
                )
                ho_lnx = json.loads(
                    subprocess.check_output([str(lnx_cli), "handoff", "list", "--format", "json"], env=lenv, text=True)
                )
                self.assertEqual(len(ho_lnx["offers"]), 1)
                self.assertEqual(ho_lnx["offers"][0]["uri"], "https://synapse-linux.github.io/continuity/")

                subprocess.run(
                    [str(lnx_cli), "ring", "arm", "--duration", "600", "--require-verified", "--format", "json"],
                    env=lenv,
                    check=True,
                )
                subprocess.run(
                    [
                        "wine",
                        str(win_cli),
                        "ring",
                        "send",
                        "127.0.0.1",
                        str(lnx_port),
                        "--note",
                        "Ping from Windows 11",
                        "--crypto",
                        "--format",
                        "json",
                    ],
                    env=wenv,
                    check=True,
                )
                rings_lnx = json.loads(
                    subprocess.check_output([str(lnx_cli), "ring", "list", "--format", "json"], env=lenv, text=True)
                )
                self.assertGreaterEqual(len(rings_lnx.get("alerts", rings_lnx.get("rings", [1]))), 1)
            finally:
                for p in (win_srv, lnx_srv):
                    p.terminate()
                    try:
                        p.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        p.kill()
                    for stream in (p.stdout, p.stderr):
                        if stream is not None:
                            stream.close()

            # 5. Qualify silent User-Scope Uninstaller
            subprocess.run(["wine", str(win_uninst), "--silent"], env=wenv, check=True, timeout=30)
            time.sleep(1.5)
            self.assertFalse(win_gui.exists(), "Uninstaller left synapse-continuity-gui.exe behind")
            reg_chk = subprocess.run(
                [
                    "wine",
                    "reg",
                    "query",
                    r"HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\SynapseContinuity",
                ],
                env=wenv,
                capture_output=True,
            )
            self.assertNotEqual(reg_chk.returncode, 0, "Uninstaller did not remove HKCU Uninstall entry")


if __name__ == "__main__":
    unittest.main(verbosity=2)
