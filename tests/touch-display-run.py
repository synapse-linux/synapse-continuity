#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""TD0 test suite: cross-platform touch auxiliary display power and input-isolation policy."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import time
import unittest

BIN = Path("build/synapse-continuity")


class TouchAuxiliaryDisplayTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="synapse-cont-td0-")
        self.addCleanup(tmp.cleanup)
        self.state_dir = Path(tmp.name) / "state"

    def run_cli(self, *args: str, extra_env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ)
        env["LC_ALL"] = "C"
        env["SYNAPSE_CONTINUITY_STATE_DIR"] = str(self.state_dir)
        if extra_env:
            env.update(extra_env)
        return subprocess.run([str(BIN), *args], env=env, capture_output=True, text=True, timeout=15)

    def register_default(self) -> dict:
        res = self.run_cli(
            "display", "register",
            "--id", "HDMI-A-2",
            "--touch", "usb:04f3:2a1c",
            "--width", "1920",
            "--height", "1080",
            "--refresh", "60",
            "--label", "Desk Touch 14",
            "--format", "json",
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        return json.loads(res.stdout)

    def test_unconfigured_fails_closed(self) -> None:
        st = self.run_cli("display", "status", "--format", "json")
        self.assertEqual(st.returncode, 0, st.stderr)
        doc = json.loads(st.stdout)
        self.assertEqual(doc["schema"], "synapse.continuity.touch-display/v1")
        self.assertFalse(doc["configured"])
        self.assertTrue(doc["power"]["independentFromPrimary"])

        for kind in ("touch", "pointer", "keyboard"):
            chk = self.run_cli("display", "check-event", "--kind", kind, "--format", "json")
            self.assertEqual(chk.returncode, 3, chk.stdout + chk.stderr)
            dec = json.loads(chk.stdout)
            self.assertFalse(dec["admitted"])
            self.assertEqual(dec["reason"], "display-unconfigured")

    def test_register_defaults_to_touch_only_and_0600_storage(self) -> None:
        doc = self.register_default()
        self.assertTrue(doc["configured"])
        self.assertEqual(doc["display"]["id"], "HDMI-A-2")
        self.assertEqual(doc["display"]["touchDeviceId"], "usb:04f3:2a1c")
        self.assertEqual(doc["display"]["width"], 1920)
        self.assertEqual(doc["display"]["height"], 1080)
        self.assertEqual(doc["display"]["refreshHz"], 60)
        self.assertEqual(doc["display"]["label"], "Desk Touch 14")

        # Independent screen & power policy
        self.assertTrue(doc["power"]["independentFromPrimary"])
        self.assertEqual(doc["power"]["state"], "active")
        self.assertTrue(doc["power"]["wakeOnTouch"])

        # Mandatory touch-only default
        self.assertTrue(doc["inputPolicy"]["touchEnabled"])
        self.assertFalse(doc["inputPolicy"]["pointerEnabled"])
        self.assertFalse(doc["inputPolicy"]["keyboardEnabled"])
        self.assertEqual(doc["inputPolicy"]["leaseExpiresAt"], 0)

        # Atomic 0600 state file
        state_file = self.state_dir / "touch-display.json"
        self.assertEqual(stat.S_IMODE(state_file.stat().st_mode), 0o600)

        # Touch admitted; pointer & keyboard denied fail-closed
        t = self.run_cli("display", "check-event", "--kind", "touch", "--format", "json")
        self.assertEqual(t.returncode, 0, t.stderr)
        self.assertTrue(json.loads(t.stdout)["admitted"])

        p = self.run_cli("display", "check-event", "--kind", "pointer", "--format", "json")
        self.assertEqual(p.returncode, 3)
        self.assertEqual(json.loads(p.stdout)["reason"], "pointer-lease-required")

        k = self.run_cli("display", "check-event", "--kind", "keyboard", "--format", "json")
        self.assertEqual(k.returncode, 3)
        self.assertEqual(json.loads(k.stdout)["reason"], "keyboard-lease-required")

    def test_opt_in_pointer_keyboard_lease_expiry_and_revoke(self) -> None:
        self.register_default()
        now = int(time.time())

        # Grant pointer-only lease for 120s
        grant = self.run_cli(
            "display", "grant-input", "--pointer", "--ttl", "120", "--now", str(now), "--format", "json"
        )
        self.assertEqual(grant.returncode, 0, grant.stderr)
        gdoc = json.loads(grant.stdout)
        self.assertTrue(gdoc["inputPolicy"]["pointerEnabled"])
        self.assertFalse(gdoc["inputPolicy"]["keyboardEnabled"])
        self.assertEqual(gdoc["inputPolicy"]["leaseExpiresAt"], now + 120)

        # Within TTL: pointer admitted, keyboard still denied
        p_ok = self.run_cli("display", "check-event", "--kind", "pointer", "--now", str(now + 60), "--format", "json")
        self.assertEqual(p_ok.returncode, 0)
        self.assertTrue(json.loads(p_ok.stdout)["admitted"])

        k_no = self.run_cli("display", "check-event", "--kind", "keyboard", "--now", str(now + 60), "--format", "json")
        self.assertEqual(k_no.returncode, 3)
        self.assertEqual(json.loads(k_no.stdout)["reason"], "keyboard-lease-required")

        # Past TTL: pointer automatically denied
        p_exp = self.run_cli("display", "check-event", "--kind", "pointer", "--now", str(now + 121), "--format", "json")
        self.assertEqual(p_exp.returncode, 3)
        self.assertEqual(json.loads(p_exp.stdout)["reason"], "pointer-lease-required")

        # Grant both pointer & keyboard, then explicitly revoke
        both = self.run_cli(
            "display", "grant-input", "--pointer", "--keyboard", "--ttl", "60", "--now", str(now), "--format", "json"
        )
        self.assertEqual(both.returncode, 0, both.stderr)
        self.assertEqual(
            self.run_cli("display", "check-event", "--kind", "keyboard", "--now", str(now + 10)).returncode, 0
        )

        rev = self.run_cli("display", "revoke-input", "--format", "json")
        self.assertEqual(rev.returncode, 0, rev.stderr)
        rdoc = json.loads(rev.stdout)
        self.assertFalse(rdoc["inputPolicy"]["pointerEnabled"])
        self.assertFalse(rdoc["inputPolicy"]["keyboardEnabled"])
        self.assertEqual(rdoc["inputPolicy"]["leaseExpiresAt"], 0)
        self.assertEqual(
            self.run_cli("display", "check-event", "--kind", "pointer", "--now", str(now + 10)).returncode, 3
        )

    def test_independent_power_sleep_drops_leases_and_touch_wake_stays_touch_only(self) -> None:
        self.register_default()
        now = int(time.time())
        self.assertEqual(
            self.run_cli("display", "grant-input", "--pointer", "--keyboard", "--ttl", "300", "--now", str(now)).returncode,
            0,
        )

        # Put auxiliary screen to sleep independently -> must drop leases immediately
        slp = self.run_cli(
            "display", "power", "--state", "sleep", "--brightness", "0",
            "--idle-dim", "90", "--idle-sleep", "240", "--wake-on-touch", "true", "--format", "json"
        )
        self.assertEqual(slp.returncode, 0, slp.stderr)
        sdoc = json.loads(slp.stdout)
        self.assertEqual(sdoc["power"]["state"], "sleep")
        self.assertEqual(sdoc["power"]["brightness"], 0)
        self.assertEqual(sdoc["power"]["idleDimSec"], 90)
        self.assertEqual(sdoc["power"]["idleSleepSec"], 240)
        self.assertFalse(sdoc["inputPolicy"]["pointerEnabled"])
        self.assertFalse(sdoc["inputPolicy"]["keyboardEnabled"])
        self.assertEqual(sdoc["inputPolicy"]["leaseExpiresAt"], 0)

        # Cannot grant pointer/keyboard while sleeping
        bad_grant = self.run_cli("display", "grant-input", "--pointer", "--ttl", "60")
        self.assertNotEqual(bad_grant.returncode, 0)

        # Touch wake restores active state WITHOUT re-enabling pointer/keyboard
        wake = self.run_cli("display", "touch-wake", "--format", "json")
        self.assertEqual(wake.returncode, 0, wake.stderr)
        wdoc = json.loads(wake.stdout)
        self.assertEqual(wdoc["power"]["state"], "active")
        self.assertTrue(wdoc["inputPolicy"]["touchEnabled"])
        self.assertFalse(wdoc["inputPolicy"]["pointerEnabled"])
        self.assertFalse(wdoc["inputPolicy"]["keyboardEnabled"])

        # Pointer/keyboard remain denied after wake
        self.assertEqual(self.run_cli("display", "check-event", "--kind", "pointer").returncode, 3)
        self.assertEqual(self.run_cli("display", "check-event", "--kind", "keyboard").returncode, 3)

        # Sleep with wake-on-touch=false denies touch events fail-closed
        self.assertEqual(
            self.run_cli("display", "power", "--state", "sleep", "--wake-on-touch", "false").returncode, 0
        )
        t_asleep = self.run_cli("display", "check-event", "--kind", "touch", "--format", "json")
        self.assertEqual(t_asleep.returncode, 3)
        self.assertEqual(json.loads(t_asleep.stdout)["reason"], "display-asleep")

    def test_rejects_invalid_ttl_and_bad_display_ids(self) -> None:
        self.register_default()
        self.assertNotEqual(self.run_cli("display", "grant-input", "--pointer", "--ttl", "5").returncode, 0)
        self.assertNotEqual(self.run_cli("display", "grant-input", "--pointer", "--ttl", "99999").returncode, 0)
        self.assertNotEqual(self.run_cli("display", "grant-input", "--ttl", "60").returncode, 0)
        self.assertNotEqual(
            self.run_cli(
                "display", "register", "--id", "../bad", "--touch", "usb:1",
                "--width", "1920", "--height", "1080", "--refresh", "60"
            ).returncode,
            0,
        )

    def _make_stub_tool(self, bin_dir: Path, name: str, log_file: Path) -> None:
        bin_dir.mkdir(parents=True, exist_ok=True)
        tool = bin_dir / name
        tool.write_text(
            f"#!/bin/sh\nprintf '%s' '{name}' >> '{log_file}'\n"
            f"for a in \"$@\"; do printf ' %s' \"$a\" >> '{log_file}'; done\n"
            f"printf '\\n' >> '{log_file}'\nexit 0\n",
            encoding="utf-8",
        )
        tool.chmod(0o755)

    def test_td1_adapter_plans_across_linux_windows_macos(self) -> None:
        self.register_default()
        empty_bins = self.state_dir / "empty-bins"
        empty_bins.mkdir(parents=True, exist_ok=True)

        # Wayland without helpers -> explicit overlay fallback + non-activating surface
        wl = self.run_cli(
            "display", "adapter", "plan", "--target", "linux-wayland", "--format", "json",
            extra_env={"SYNAPSE_TOUCH_BIN_DIR": str(empty_bins)},
        )
        self.assertEqual(wl.returncode, 0, wl.stderr)
        wdoc = json.loads(wl.stdout)
        self.assertEqual(wdoc["schema"], "synapse.continuity.touch-adapter/v1")
        self.assertEqual(wdoc["platform"], "linux-wayland")
        self.assertTrue(wdoc["nativeHost"])
        self.assertTrue(wdoc["capabilities"]["nonActivatingSurface"])
        ops = {a["operation"]: a for a in wdoc["actions"]}
        self.assertEqual(ops["set_power"]["status"], "fallback-overlay")
        self.assertEqual(ops["set_brightness"]["status"], "fallback-overlay")
        self.assertEqual(ops["configure_non_activating_surface"]["backend"], "wayland-layer-shell")

        # Windows plan -> Dxva2 + ClipCursor + WS_EX_NOACTIVATE (non-native on Linux host)
        win = self.run_cli("display", "adapter", "plan", "--target", "windows", "--format", "json")
        self.assertEqual(win.returncode, 0, win.stderr)
        windoc = json.loads(win.stdout)
        self.assertEqual(windoc["platform"], "windows")
        self.assertFalse(windoc["nativeHost"])
        wops = {a["operation"]: a for a in windoc["actions"]}
        self.assertEqual(wops["set_power"]["backend"], "win32-dxva2")
        self.assertEqual(wops["enforce_pointer_barrier"]["backend"], "win32-clipcursor")
        self.assertEqual(wops["configure_non_activating_surface"]["backend"], "win32-noactivate")

        # macOS plan -> CGEventTap requires-permission + non-activating NSPanel
        mac = self.run_cli("display", "adapter", "plan", "--target", "macos", "--format", "json")
        self.assertEqual(mac.returncode, 0, mac.stderr)
        mdoc = json.loads(mac.stdout)
        self.assertEqual(mdoc["platform"], "macos")
        self.assertFalse(mdoc["nativeHost"])
        mops = {a["operation"]: a for a in mdoc["actions"]}
        self.assertEqual(mops["enforce_pointer_barrier"]["status"], "requires-permission")
        self.assertEqual(mops["configure_non_activating_surface"]["backend"], "macos-nspanel")

    def test_td1_adapter_apply_requires_ack_and_executes_allowlisted_linux_tools(self) -> None:
        self.register_default()
        self.assertEqual(
            self.run_cli("display", "power", "--state", "sleep", "--brightness", "0").returncode, 0
        )

        bin_dir = self.state_dir / "stub-bins"
        log_file = self.state_dir / "exec.log"
        self._make_stub_tool(bin_dir, "hyprctl", log_file)
        self._make_stub_tool(bin_dir, "ddcutil", log_file)
        env = {"SYNAPSE_TOUCH_BIN_DIR": str(bin_dir)}

        # Fail-closed without --ack or --dry-run
        no_ack = self.run_cli("display", "adapter", "apply", "--target", "linux-wayland", extra_env=env)
        self.assertNotEqual(no_ack.returncode, 0)
        self.assertFalse(log_file.exists())

        # Fail-closed when attempting real apply for non-native OS target
        wrong_os = self.run_cli(
            "display", "adapter", "apply", "--target", "windows",
            "--ack", "synapse-continuity/touch-adapter/v1", extra_env=env,
        )
        self.assertNotEqual(wrong_os.returncode, 0)

        # Dry-run succeeds without executing binaries
        dry = self.run_cli(
            "display", "adapter", "apply", "--target", "linux-wayland", "--dry-run", "--format", "json",
            extra_env=env,
        )
        self.assertEqual(dry.returncode, 0, dry.stderr)
        ddoc = json.loads(dry.stdout)
        self.assertTrue(ddoc["dryRun"])
        self.assertFalse(ddoc["applied"])
        self.assertFalse(log_file.exists())

        # Real apply with explicit ack executes allowlisted binaries directly (no shell)
        real = self.run_cli(
            "display", "adapter", "apply", "--target", "linux-wayland",
            "--ack", "synapse-continuity/touch-adapter/v1", "--format", "json",
            extra_env=env,
        )
        self.assertEqual(real.returncode, 0, real.stderr)
        rdoc = json.loads(real.stdout)
        self.assertTrue(rdoc["applied"])
        lines = log_file.read_text(encoding="utf-8").splitlines()
        self.assertIn("hyprctl dispatch dpms off HDMI-A-2", lines)
        self.assertIn("ddcutil --terse setvcp 10 0", lines)
        self.assertIn("hyprctl keyword input:touchdevice:output HDMI-A-2", lines)

        # X11 apply with xrandr + xinput stubs
        x11_log = self.state_dir / "x11.log"
        x11_bins = self.state_dir / "x11-bins"
        self._make_stub_tool(x11_bins, "xrandr", x11_log)
        self._make_stub_tool(x11_bins, "xinput", x11_log)
        x11_res = self.run_cli(
            "display", "adapter", "apply", "--target", "linux-x11",
            "--ack", "synapse-continuity/touch-adapter/v1", "--format", "json",
            extra_env={"SYNAPSE_TOUCH_BIN_DIR": str(x11_bins)},
        )
        self.assertEqual(x11_res.returncode, 0, x11_res.stderr)
        xlines = x11_log.read_text(encoding="utf-8").splitlines()
        self.assertIn("xrandr --output HDMI-A-2 --off", xlines)
        self.assertIn("xrandr --output HDMI-A-2 --brightness 0.00", xlines)
        self.assertIn("xinput map-to-output usb:04f3:2a1c HDMI-A-2", xlines)


if __name__ == "__main__":
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("--bin", type=Path)
    ns, rest = p.parse_known_args()
    if ns.bin:
        BIN = ns.bin
    sys.argv = [sys.argv[0], *rest]
    unittest.main()
