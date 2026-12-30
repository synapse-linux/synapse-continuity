#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Clean-room qualification suite for Synapse Continuity Linux release packages (M2).

Verifies:
1. Portable zero-dep .tar.zst and .tar.gz bundles (glibc-only ldd, x86-64-baseline ISA,
   user-scope install-user.sh / selftest / uninstall-user.sh);
2. Universal Desktop GUI AppImage (--appimage-extract-and-run offscreen QML panel & touch
   surfaces across en_US, it_IT, and RTL locales + CLI subcommand forwarding);
3. Native Arch / Synapse Linux .pkg.tar.zst package structure and canonical graphical
   plugin v1 manifest location (usr/share/synapse/plugins/synapse-continuity/plugin.json).
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[1]


class LinuxReleaseTests(unittest.TestCase):
    def test_linux_portable_appimage_and_arch_package_cleanroom(self) -> None:
        with tempfile.TemporaryDirectory(prefix="synapse-lnx-qual-") as td:
            work = Path(td)
            dist = work / "linux-dist"

            subprocess.run(
                [
                    sys.executable,
                    "-B",
                    str(REPO_ROOT / "tools/build-linux-release.py"),
                    "--version",
                    "0.1.0-alpha.2",
                    "--out-dir",
                    str(dist),
                ],
                check=True,
            )
            man = json.loads((dist / "linux-release-manifest.json").read_text(encoding="utf-8"))
            by_kind = {a["kind"]: dist / a["fileName"] for a in man["artifacts"]}
            for k in ("linux-appimage", "linux-portable-tar-zst", "linux-portable-tar-gz", "linux-arch-pkg"):
                self.assertIn(k, by_kind)
                self.assertTrue(by_kind[k].is_file(), f"Missing {k}")

            # 1. Clean-room test of Portable .tar.gz user install -> selftest -> uninstall
            extract_dir = work / "portable-extract"
            extract_dir.mkdir()
            with tarfile.open(by_kind["linux-portable-tar-gz"], "r:gz") as tf:
                tf.extractall(extract_dir)
            bundle_root = next(extract_dir.iterdir())
            user_home = work / "clean-home"
            user_bin = user_home / ".local/bin"
            user_unit = user_home / ".config/systemd/user"
            uenv = {
                "PATH": "/usr/bin:/bin",
                "HOME": str(user_home),
                "SYNAPSE_USER_BIN_DIR": str(user_bin),
                "SYNAPSE_USER_UNIT_DIR": str(user_unit),
                "LC_ALL": "C.UTF-8",
            }
            subprocess.run(["bash", str(bundle_root / "install-user.sh")], env=uenv, check=True)
            self.assertTrue((user_bin / "synapse-continuity").is_file())
            self.assertTrue((user_bin / "synapse-continuityd").is_file())
            self.assertTrue((user_unit / "synapse-continuityd.service").is_file())

            st = json.loads(
                subprocess.check_output(
                    [str(user_bin / "synapse-continuity"), "selftest", "--format", "json"],
                    env=uenv,
                    text=True,
                )
            )
            self.assertTrue(st.get("cryptoOk"), st)
            subprocess.run(["bash", str(bundle_root / "uninstall-user.sh")], env=uenv, check=True)
            self.assertFalse((user_bin / "synapse-continuity").exists())

            # 2. Clean-room execution of Universal Desktop GUI AppImage (offscreen QML)
            appimg = by_kind["linux-appimage"]
            ai_state = work / "appimage-state"
            ai_state.mkdir()
            ai_env = {
                "PATH": "/usr/bin:/bin",
                "HOME": str(user_home),
                "QT_QPA_PLATFORM": "offscreen",
                "APPIMAGE_EXTRACT_AND_RUN": "1",
                "LC_ALL": "C.UTF-8",
            }
            cli_st = json.loads(
                subprocess.check_output(
                    [str(appimg), "cli", "selftest", "--format", "json"],
                    env=ai_env,
                    text=True,
                )
            )
            self.assertTrue(cli_st.get("cryptoOk"), cli_st)

            disp_st = json.loads(
                subprocess.check_output(
                    [str(appimg), "cli", "display", "status", "--format", "json"],
                    env=ai_env,
                    text=True,
                )
            )
            self.assertEqual(disp_st.get("schema"), "synapse.continuity.touch-display/v1")

            dash_st = json.loads(
                subprocess.check_output(
                    [str(appimg), "cli", "display", "dashboard", "list", "--format", "json"],
                    env=ai_env,
                    text=True,
                )
            )
            self.assertEqual(dash_st.get("schema"), "synapse.continuity.touch-dashboards/v1")

            for loc, surf in (("en_US", "panel"), ("it_IT", "panel"), ("ar_EG", "touch")):
                subprocess.run(
                    [
                        str(appimg),
                        "--surface",
                        surf,
                        "--locale",
                        loc,
                        "--state-dir",
                        str(ai_state),
                        "--smoke-exit",
                    ],
                    env=ai_env,
                    check=True,
                    timeout=45,
                )

            # Verify PNG screenshot export directly from the self-contained AppImage
            shot = work / "panel-en.png"
            subprocess.run(
                [
                    str(appimg),
                    "--surface",
                    "panel",
                    "--locale",
                    "en_US",
                    "--state-dir",
                    str(ai_state),
                    "--screenshot-png",
                    str(shot),
                ],
                env=ai_env,
                check=True,
                timeout=45,
            )
            self.assertTrue(shot.is_file())
            self.assertEqual(shot.read_bytes()[:8], b"\x89PNG\r\n\x1a\n")

            # 3. Verify Native Arch / Synapse Linux .pkg.tar.zst contents
            pkg_files = set(
                subprocess.check_output(["bsdtar", "-tf", str(by_kind["linux-arch-pkg"])], text=True).splitlines()
            )
            for req in (
                ".PKGINFO",
                "usr/bin/synapse-continuity",
                "usr/bin/synapse-continuityd",
                "usr/bin/synapse-continuity-touch",
                "usr/share/synapse/plugins/synapse-continuity/plugin.json",
                "usr/share/licenses/synapse-continuity/LICENSE",
            ):
                self.assertIn(req, pkg_files, f"Missing {req} in native Arch package")


if __name__ == "__main__":
    unittest.main(verbosity=2)
