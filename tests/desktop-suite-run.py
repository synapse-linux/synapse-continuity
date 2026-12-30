#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""End-to-end hermetic qualification for Synapse Continuity desktop & multi-node suite:
- Cross-node media snapshot (media send, peers media) over plaintext & Phase 4B crypto
- File transfer sanitized basename + SHA-256 verification + spool tamper rejection
- Direct sealed-memfd Wayland clipboard push (clipboard send) & consented message copy
- Registered TTL-bounded Activity Handoff (handoff send | list | accept | dismiss)
- Opt-in rate-limited Peer Attention Ring (ring arm | disarm | status | send | list | alert)
"""

from __future__ import annotations

import argparse
import array
import hashlib
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

BIN = Path("build/synapse-continuity")
DAEMON_BIN = Path("build/synapse-continuityd")


def _wl_msg(obj_id: int, opcode: int, payload: bytes = b"") -> bytes:
    size = 8 + len(payload)
    return struct.pack("<II", obj_id, (size << 16) | opcode) + payload


def _wl_str(value: str) -> bytes:
    enc = value.encode("utf-8") + b"\0"
    return struct.pack("<I", len(enc)) + enc + b"\0" * ((-len(enc)) & 3)


def _wl_parse_str(payload: bytes, off: int) -> tuple[str, int]:
    (sz,) = struct.unpack_from("<I", payload, off)
    off += 4
    raw = payload[off : off + sz]
    off += (sz + 3) & ~3
    return raw[:-1].decode("utf-8"), off


def _wl_recv_exact(conn: socket.socket, size: int) -> bytes:
    buf = bytearray()
    while len(buf) < size:
        chunk = conn.recv(size - len(buf))
        if not chunk:
            raise EOFError("wayland eof")
        buf.extend(chunk)
    return bytes(buf)


def _wl_recv_req(conn: socket.socket, with_fd: bool = False) -> tuple[int, int, bytes, list[int]]:
    fds = array.array("i")
    if with_fd:
        msg, ancdata, _, _ = conn.recvmsg(4096, socket.CMSG_SPACE(4))
        if not msg:
            raise EOFError("wayland eof")
        for cmsg_level, cmsg_type, cmsg_data in ancdata:
            if cmsg_level == socket.SOL_SOCKET and cmsg_type == socket.SCM_RIGHTS:
                fds.frombytes(cmsg_data[: len(cmsg_data) - (len(cmsg_data) % fds.itemsize)])
        if len(msg) < 8:
            msg += _wl_recv_exact(conn, 8 - len(msg))
        obj_id, word = struct.unpack_from("<II", msg, 0)
        size, opcode = word >> 16, word & 0xFFFF
        rem = size - len(msg)
        if rem > 0:
            msg += _wl_recv_exact(conn, rem)
        return obj_id, opcode, msg[8:size], list(fds)
    hdr = _wl_recv_exact(conn, 8)
    obj_id, word = struct.unpack("<II", hdr)
    size, opcode = word >> 16, word & 0xFFFF
    body = _wl_recv_exact(conn, size - 8) if size > 8 else b""
    return obj_id, opcode, body, []


class FakeWaylandDataControl:
    """Hermetic ext-data-control-v1 Wayland socket supporting both selection read and write."""

    def __init__(self, socket_path: Path, initial_payload: bytes = b"", initial_mime: str = "text/plain;charset=utf-8") -> None:
        self.socket_path = socket_path
        self.offered_payload = initial_payload
        self.offered_mime = initial_mime
        self.captured_writes: list[tuple[str, bytes]] = []
        self._srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._srv.bind(str(socket_path))
        os.chmod(socket_path, 0o600)
        self._srv.listen(4)
        self._srv.settimeout(0.2)
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def close(self) -> None:
        self._stop.set()
        self._thread.join(timeout=3)
        self._srv.close()
        try:
            self.socket_path.unlink()
        except FileNotFoundError:
            pass

    def _loop(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self._srv.accept()
            except (TimeoutError, OSError):
                continue
            with conn:
                self._serve_client(conn)

    @staticmethod
    def _next_req(conn: socket.socket, rx_buf: bytearray, rx_fds: list[int]) -> tuple[int, int, bytes]:
        while len(rx_buf) < 8:
            msg, ancdata, _, _ = conn.recvmsg(4096, socket.CMSG_SPACE(16))
            if not msg:
                raise EOFError("wayland eof")
            rx_buf.extend(msg)
            for cmsg_level, cmsg_type, cmsg_data in ancdata:
                if cmsg_level == socket.SOL_SOCKET and cmsg_type == socket.SCM_RIGHTS:
                    arr = array.array("i")
                    arr.frombytes(cmsg_data[: len(cmsg_data) - (len(cmsg_data) % arr.itemsize)])
                    rx_fds.extend(arr)
        obj_id, word = struct.unpack_from("<II", rx_buf, 0)
        size, opcode = word >> 16, word & 0xFFFF
        while len(rx_buf) < size:
            msg, ancdata, _, _ = conn.recvmsg(4096, socket.CMSG_SPACE(16))
            if not msg:
                raise EOFError("wayland eof")
            rx_buf.extend(msg)
            for cmsg_level, cmsg_type, cmsg_data in ancdata:
                if cmsg_level == socket.SOL_SOCKET and cmsg_type == socket.SCM_RIGHTS:
                    arr = array.array("i")
                    arr.frombytes(cmsg_data[: len(cmsg_data) - (len(cmsg_data) % arr.itemsize)])
                    rx_fds.extend(arr)
        payload = bytes(rx_buf[8:size])
        del rx_buf[:size]
        return obj_id, opcode, payload

    def _serve_client(self, conn: socket.socket) -> None:
        conn.settimeout(5)
        reg_id = mgr_id = seat_id = dev_id = src_id = 0
        offer_id = 0xFF000000
        src_mime = ""
        serial = 0
        rx_buf = bytearray()
        rx_fds: list[int] = []
        try:
            while not self._stop.is_set():
                try:
                    obj_id, opcode, payload = self._next_req(conn, rx_buf, rx_fds)
                except (EOFError, OSError):
                    return

                if obj_id == 1 and opcode == 1:  # wl_display.get_registry
                    (reg_id,) = struct.unpack_from("<I", payload)
                    conn.sendall(
                        _wl_msg(reg_id, 0, struct.pack("<I", 1) + _wl_str("ext_data_control_manager_v1") + struct.pack("<I", 1))
                        + _wl_msg(reg_id, 0, struct.pack("<I", 2) + _wl_str("wl_seat") + struct.pack("<I", 1))
                    )
                elif obj_id == 1 and opcode == 0:  # wl_display.sync
                    (cb_id,) = struct.unpack_from("<I", payload)
                    serial += 1
                    conn.sendall(_wl_msg(cb_id, 0, struct.pack("<I", serial)))
                elif obj_id == reg_id and opcode == 0:  # wl_registry.bind
                    (gname,) = struct.unpack_from("<I", payload)
                    iface, off = _wl_parse_str(payload, 4)
                    _, new_id = struct.unpack_from("<II", payload, off)
                    if gname == 1 and iface == "ext_data_control_manager_v1":
                        mgr_id = new_id
                    elif gname == 2 and iface == "wl_seat":
                        seat_id = new_id
                elif obj_id == mgr_id and opcode == 0:  # create_data_source
                    (src_id,) = struct.unpack_from("<I", payload)
                elif obj_id == mgr_id and opcode == 1:  # get_data_device
                    dev_id, req_seat = struct.unpack_from("<II", payload)
                    if req_seat == seat_id and self.offered_payload:
                        conn.sendall(
                            _wl_msg(dev_id, 0, struct.pack("<I", offer_id))
                            + _wl_msg(offer_id, 0, _wl_str(self.offered_mime))
                            + _wl_msg(dev_id, 1, struct.pack("<I", offer_id))
                        )
                elif obj_id == offer_id and opcode == 0:  # offer.receive(mime, fd)
                    _, _ = _wl_parse_str(payload, 0)
                    if rx_fds:
                        wfd = rx_fds.pop(0)
                        try:
                            os.write(wfd, self.offered_payload)
                        finally:
                            os.close(wfd)
                elif obj_id == src_id and opcode == 0:  # source.offer
                    src_mime, _ = _wl_parse_str(payload, 0)
                elif obj_id == dev_id and opcode == 0:  # device.set_selection
                    (sel_src,) = struct.unpack_from("<I", payload)
                    if sel_src == src_id:
                        rfd, wfd = os.pipe()
                        ev = _wl_msg(src_id, 0, _wl_str(src_mime))
                        try:
                            conn.sendmsg([ev], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [wfd]))])
                        finally:
                            os.close(wfd)
                        got = bytearray()
                        while True:
                            blk = os.read(rfd, 4096)
                            if not blk:
                                break
                            got.extend(blk)
                        os.close(rfd)
                        self.captured_writes.append((src_mime, bytes(got)))
                        self.offered_payload = bytes(got)
                        self.offered_mime = src_mime
                        conn.sendall(_wl_msg(src_id, 1))
                elif (obj_id == dev_id and opcode == 1) or (obj_id == mgr_id and opcode == 2):
                    return
        finally:
            for fd in rx_fds:
                try:
                    os.close(fd)
                except OSError:
                    pass


class ContinuityDesktopSuiteTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="synapse-cont-suite-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.runtime_a = self.root / "rt-a"
        self.runtime_b = self.root / "rt-b"
        self.runtime_a.mkdir(mode=0o700)
        self.runtime_b.mkdir(mode=0o700)
        self.dir_a = self.root / "state-a"
        self.dir_b = self.root / "state-b"
        self.dir_a.mkdir(mode=0o700)
        self.dir_b.mkdir(mode=0o700)
        self.sock_b = self.runtime_b / "continuity-b.sock"

    def _env(self, side: str, extra: dict[str, str] | None = None) -> dict[str, str]:
        env = dict(os.environ)
        env["LC_ALL"] = "C"
        if side == "a":
            env["XDG_RUNTIME_DIR"] = str(self.runtime_a)
            env["SYNAPSE_CONTINUITY_STATE_DIR"] = str(self.dir_a)
            env["SYNAPSE_CONTINUITY_PEER_ID"] = "peer-alpha0000001"
            env["SYNAPSE_CONTINUITY_SOCKET"] = str(self.runtime_a / "no.sock")
        else:
            env["XDG_RUNTIME_DIR"] = str(self.runtime_b)
            env["SYNAPSE_CONTINUITY_STATE_DIR"] = str(self.dir_b)
            env["SYNAPSE_CONTINUITY_PEER_ID"] = "peer-beta00000002"
            env["SYNAPSE_CONTINUITY_SOCKET"] = str(self.sock_b)
        env["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path={self.root / 'no-session-bus'}"
        env["DBUS_SYSTEM_BUS_ADDRESS"] = f"unix:path={self.root / 'no-system-bus'}"
        if extra:
            env.update(extra)
        return env

    def run_cli(
        self,
        side: str,
        *args: str,
        stdin_text: str | None = None,
        extra_env: dict[str, str] | None = None,
    ) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(BIN), *args],
            env=self._env(side, extra_env),
            input=stdin_text,
            capture_output=True,
            text=True,
            timeout=15,
        )

    def pair_mutual(self) -> None:
        id_a = json.loads(self.run_cli("a", "identity", "--format", "json").stdout)
        id_b = json.loads(self.run_cli("b", "identity", "--format", "json").stdout)
        self.assertEqual(
            self.run_cli(
                "a", "trust", "add", "--peer", "peer-beta00000002",
                "--pubkey", id_b["pubkeyHex"], "--label", "Node B",
            ).returncode,
            0,
        )
        self.assertEqual(
            self.run_cli(
                "b", "trust", "add", "--peer", "peer-alpha0000001",
                "--pubkey", id_a["pubkeyHex"], "--label", "Node A",
            ).returncode,
            0,
        )

    def start_daemon_b(self, crypto: str = "required", extra_env: dict[str, str] | None = None) -> tuple[subprocess.Popen[str], int]:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        proc = subprocess.Popen(
            [
                str(DAEMON_BIN),
                "--socket", str(self.sock_b),
                "--tcp-port", str(port),
                "--bind", "127.0.0.1",
                "--mdns", "off",
                "--crypto", crypto,
            ],
            env=self._env("b", extra_env),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        banner = json.loads(proc.stdout.readline())
        self.assertEqual(banner["schema"], "synapse.continuity.daemon/v1")
        return proc, port

    def stop_daemon(self, proc: subprocess.Popen[str]) -> None:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
        if proc.stdout:
            proc.stdout.close()
        if proc.stderr:
            proc.stderr.close()

    def test_file_send_metadata_sha256_and_tamper_rejection(self) -> None:
        self.pair_mutual()
        proc, port = self.start_daemon_b(crypto="required")
        try:
            nested_dir = self.root / "nested" / "sub"
            nested_dir.mkdir(parents=True)
            sample = nested_dir / "archive-build.bin"
            raw_bytes = b"\x89SYNAPSE\x00\x01\x02\xfeBINARY-ARTIFACT-PAYLOAD\n" * 17
            sample.write_bytes(raw_bytes)
            expected_sha = hashlib.sha256(raw_bytes).hexdigest()

            sent = self.run_cli(
                "a", "file", "send", "127.0.0.1", str(port),
                "--file", str(sample), "--mime", "application/octet-stream",
                "--crypto", "--format", "json",
            )
            self.assertEqual(sent.returncode, 0, sent.stderr)
            sdoc = json.loads(sent.stdout)
            self.assertEqual(sdoc["schema"], "synapse.continuity.file-send/v1")
            self.assertEqual(sdoc["fileName"], "archive-build.bin")
            self.assertEqual(sdoc["sha256"], expected_sha)
            self.assertTrue(sdoc["encrypted"])
            self.assertEqual(sdoc["trust"], "verified")

            rx = json.loads(proc.stdout.readline())
            self.assertEqual(rx["schema"], "synapse.continuity.peer-receive/v1")
            self.assertEqual(rx["fileName"], "archive-build.bin")
            self.assertEqual(rx["sha256"], expected_sha)
            self.assertTrue(rx["originProven"])

            pend = json.loads(self.run_cli("b", "transfer", "pending", "--format", "json").stdout)
            self.assertEqual(pend["count"], 1)
            trx = pend["transfers"][0]
            self.assertEqual(trx["fileName"], "archive-build.bin")
            self.assertEqual(trx["sha256"], expected_sha)
            self.assertEqual(trx["trust"], "verified")

            # Valid save preserves exact bytes
            saved_ok = self.root / "restored-ok.bin"
            save_res = self.run_cli(
                "b", "transfer", "save", trx["id"], "--out", str(saved_ok),
                "--format", "json", stdin_text="y\n",
            )
            self.assertEqual(save_res.returncode, 0, save_res.stderr)
            self.assertEqual(saved_ok.read_bytes(), raw_bytes)

            # Corrupting 1 byte in pending spool must fail closed with sha256 mismatch
            spool_path = Path(trx["path"])
            tampered = bytearray(spool_path.read_bytes())
            tampered[0] ^= 0xFF
            spool_path.write_bytes(bytes(tampered))

            saved_bad = self.root / "restored-bad.bin"
            bad_res = self.run_cli(
                "b", "transfer", "save", trx["id"], "--out", str(saved_bad),
                "--format", "json", stdin_text="y\n",
            )
            self.assertNotEqual(bad_res.returncode, 0)
            self.assertIn("payload-sha256-mismatch", bad_res.stderr)
            self.assertFalse(saved_bad.exists())
        finally:
            self.stop_daemon(proc)

    def test_clipboard_send_sealed_memfd_and_consented_message_copy(self) -> None:
        self.pair_mutual()
        wl_a = FakeWaylandDataControl(
            self.runtime_a / "wayland-suite-a",
            initial_payload=b"SEALED-WAYLAND-CLIPBOARD-42",
        )
        wl_b = FakeWaylandDataControl(self.runtime_b / "wayland-suite-b")
        self.addCleanup(wl_a.close)
        self.addCleanup(wl_b.close)

        proc, port = self.start_daemon_b(
            crypto="required",
            extra_env={"WAYLAND_DISPLAY": "wayland-suite-b"},
        )
        try:
            # 1. Direct clipboard send from A's Wayland selection to B over Phase 4B crypto
            csend = self.run_cli(
                "a", "clipboard", "send", "127.0.0.1", str(port),
                "--crypto", "--format", "json",
                extra_env={"WAYLAND_DISPLAY": "wayland-suite-a"},
            )
            self.assertEqual(csend.returncode, 0, csend.stderr)
            cdoc = json.loads(csend.stdout)
            self.assertEqual(cdoc["schema"], "synapse.continuity.clipboard-send/v1")
            self.assertEqual(cdoc["bytes"], len(b"SEALED-WAYLAND-CLIPBOARD-42"))
            self.assertEqual(
                cdoc["sha256"],
                hashlib.sha256(b"SEALED-WAYLAND-CLIPBOARD-42").hexdigest(),
            )
            self.assertTrue(cdoc["encrypted"])

            # Verify no spool files were left in A's runtime dir
            spools_a = list(self.runtime_a.glob("*spool*"))
            self.assertEqual(spools_a, [])

            rx = json.loads(proc.stdout.readline())
            self.assertEqual(rx["schema"], "synapse.continuity.peer-receive/v1")
            self.assertIsNone(rx["fileName"])
            self.assertEqual(rx["trust"], "verified")

            # Consented transfer accept on B writes into B's Wayland clipboard via broker
            acc = self.run_cli(
                "b", "transfer", "accept", rx["id"], "--format", "json",
                stdin_text="y\n", extra_env={"WAYLAND_DISPLAY": "wayland-suite-b"},
            )
            self.assertEqual(acc.returncode, 0, acc.stderr)
            self.assertEqual(wl_b.captured_writes[-1][1], b"SEALED-WAYLAND-CLIPBOARD-42")
        finally:
            self.stop_daemon(proc)

        # 2. Consented inbox message copy via live broker (without deleting message)
        proc_plain, port_plain = self.start_daemon_b(
            crypto="legacy",
            extra_env={"WAYLAND_DISPLAY": "wayland-suite-b"},
        )
        try:
            msend = self.run_cli(
                "a", "ntransport", "send", "127.0.0.1", str(port_plain),
                "--message", "--stdin", "--url", "--title", "Docs Link",
                stdin_text="https://synapse-linux.github.io/continuity",
            )
            self.assertEqual(msend.returncode, 0, msend.stderr)
            mrx = json.loads(proc_plain.stdout.readline())
            self.assertEqual(mrx["schema"], "synapse.continuity.message-receive/v1")
            msg_id = mrx["id"]

            # Declining consent must refuse copy
            declined = self.run_cli(
                "b", "message", "copy", msg_id, "--format", "json",
                stdin_text="n\n", extra_env={"WAYLAND_DISPLAY": "wayland-suite-b"},
            )
            self.assertNotEqual(declined.returncode, 0)

            # Confirming consent copies via broker and retains message in inbox
            copied = self.run_cli(
                "b", "message", "copy", msg_id, "--format", "json",
                stdin_text="y\n", extra_env={"WAYLAND_DISPLAY": "wayland-suite-b"},
            )
            self.assertEqual(copied.returncode, 0, copied.stderr)
            cp_doc = json.loads(copied.stdout)
            self.assertEqual(cp_doc["schema"], "synapse.continuity.message-copy/v1")
            self.assertEqual(cp_doc["copiedBy"], "broker")
            self.assertTrue(cp_doc["retained"])
            self.assertEqual(wl_b.captured_writes[-1][1], b"https://synapse-linux.github.io/continuity")

            inbox_after = json.loads(self.run_cli("b", "messages", "--format", "json").stdout)
            self.assertEqual(inbox_after["count"], 1)
        finally:
            self.stop_daemon(proc_plain)

    def test_peer_media_snapshot_handoff_and_rate_limited_ring(self) -> None:
        self.pair_mutual()
        proc, port = self.start_daemon_b(crypto="required")
        try:
            # 1. Cross-node media snapshot over Phase 4B crypto
            msend = self.run_cli(
                "a", "media", "send", "127.0.0.1", str(port),
                "--crypto", "--format", "json",
            )
            self.assertEqual(msend.returncode, 0, msend.stderr)
            mrx = json.loads(proc.stdout.readline())
            self.assertEqual(mrx["schema"], "synapse.continuity.media-receive/v1")
            self.assertEqual(mrx["trust"], "verified")
            self.assertTrue(mrx["originProven"])

            pmedia = json.loads(self.run_cli("b", "peers", "media", "--format", "json").stdout)
            self.assertEqual(pmedia["schema"], "synapse.continuity.peer-media/v1")
            self.assertEqual(pmedia["count"], 1)
            self.assertEqual(pmedia["reports"][0]["peer"], "peer-alpha0000001")
            self.assertEqual(pmedia["reports"][0]["trust"], "verified")

            # 2. Registered Activity Handoff end-to-end
            bad_handoff = self.run_cli(
                "a", "handoff", "send", "127.0.0.1", str(port),
                "--app", "org.synapse.files", "--uri", "javascript:alert(1)", "--crypto",
            )
            self.assertNotEqual(bad_handoff.returncode, 0)

            hsend = self.run_cli(
                "a", "handoff", "send", "127.0.0.1", str(port),
                "--app", "org.synapse.files",
                "--uri", "https://synapse-linux.github.io/docs",
                "--title", "Project Docs", "--ttl", "120",
                "--crypto", "--format", "json",
            )
            self.assertEqual(hsend.returncode, 0, hsend.stderr)
            hrx = json.loads(proc.stdout.readline())
            self.assertEqual(hrx["schema"], "synapse.continuity.handoff-receive/v1")
            self.assertEqual(hrx["appId"], "org.synapse.files")
            self.assertEqual(hrx["trust"], "verified")

            # Must not land in pending file transfers
            pend = json.loads(self.run_cli("b", "transfer", "pending", "--format", "json").stdout)
            self.assertEqual(pend["count"], 0)

            hlist = json.loads(self.run_cli("b", "handoff", "list", "--format", "json").stdout)
            self.assertEqual(hlist["schema"], "synapse.continuity.handoffs/v1")
            self.assertEqual(hlist["count"], 1)
            hid = hlist["handoffs"][0]["id"]
            self.assertFalse(hlist["handoffs"][0]["expired"])

            # Decline consent leaves handoff queued
            self.assertNotEqual(
                self.run_cli("b", "handoff", "accept", hid, stdin_text="n\n").returncode,
                0,
            )

            # Accept consent consumes handoff via broker
            hacc = self.run_cli(
                "b", "handoff", "accept", hid, "--format", "json", stdin_text="y\n",
            )
            self.assertEqual(hacc.returncode, 0, hacc.stderr)
            hadoc = json.loads(hacc.stdout)
            self.assertEqual(hadoc["schema"], "synapse.continuity.handoff-accept/v1")
            self.assertEqual(hadoc["acceptedBy"], "broker")
            self.assertEqual(hadoc["uri"], "https://synapse-linux.github.io/docs")
            self.assertEqual(
                json.loads(self.run_cli("b", "handoff", "list", "--format", "json").stdout)["count"],
                0,
            )

            # Send a second handoff and dismiss it
            self.assertEqual(
                self.run_cli(
                    "a", "handoff", "send", "127.0.0.1", str(port),
                    "--app", "org.synapse.notes", "--uri", "synapse://notes/daily",
                    "--crypto",
                ).returncode,
                0,
            )
            hrx2 = json.loads(proc.stdout.readline())
            hdis = self.run_cli("b", "handoff", "dismiss", hrx2["id"], "--format", "json")
            self.assertEqual(hdis.returncode, 0, hdis.stderr)
            self.assertTrue(json.loads(hdis.stdout)["dismissed"])

            # 3. Rate-limited Peer Attention Ring
            # Disarmed by default -> daemon refuses ring request
            rstat0 = json.loads(self.run_cli("b", "ring", "status", "--format", "json").stdout)
            self.assertFalse(rstat0["armed"])

            self.run_cli(
                "a", "ring", "send", "127.0.0.1", str(port),
                "--note", "Should drop", "--crypto",
            )
            self.assertEqual(
                json.loads(self.run_cli("b", "ring", "list", "--format", "json").stdout)["count"],
                0,
            )

            # Arm B requiring verified peer trust
            arm = self.run_cli(
                "b", "ring", "arm", "--duration", "600", "--require-verified", "--format", "json",
            )
            self.assertEqual(arm.returncode, 0, arm.stderr)
            self.assertTrue(json.loads(arm.stdout)["armed"])

            # First verified ring succeeds
            rsend1 = self.run_cli(
                "a", "ring", "send", "127.0.0.1", str(port),
                "--note", "Locate Z13", "--crypto", "--format", "json",
            )
            self.assertEqual(rsend1.returncode, 0, rsend1.stderr)
            rrx1 = json.loads(proc.stdout.readline())
            self.assertEqual(rrx1["schema"], "synapse.continuity.ring-receive/v1")
            self.assertEqual(rrx1["trust"], "verified")

            # Immediate second ring from same peer is rate-limited (cooldown 10s)
            self.run_cli(
                "a", "ring", "send", "127.0.0.1", str(port),
                "--note", "Spam ring", "--crypto",
            )
            rlist = json.loads(self.run_cli("b", "ring", "list", "--format", "json").stdout)
            self.assertEqual(rlist["count"], 1)
            self.assertEqual(rlist["events"][0]["note"], "Locate Z13")
            ring_id = rlist["events"][0]["id"]

            # Without a session bus, ring alert fails closed without recording presentation
            no_bus_alert = self.run_cli("b", "ring", "alert", ring_id, "--format", "json")
            self.assertEqual(no_bus_alert.returncode, 2)
            self.assertIn("no-session-bus", no_bus_alert.stderr)

            # Broker records presentation fact via ring.alert IPC
            rec_alert = self.run_cli(
                "b", "daemon", "ring.alert", json.dumps({"id": ring_id, "notifyId": 4242}),
            )
            self.assertEqual(rec_alert.returncode, 0, rec_alert.stderr)
            radoc = json.loads(rec_alert.stdout)
            self.assertEqual(radoc["schema"], "synapse.continuity.ring-alert/v1")
            self.assertTrue(radoc["alerted"])
            self.assertEqual(radoc["notifyId"], 4242)
            rlist_after = json.loads(self.run_cli("b", "ring", "list", "--format", "json").stdout)
            self.assertEqual(rlist_after["events"][0]["notifyId"], 4242)
            self.assertGreater(rlist_after["events"][0]["alertedAt"], 0)

            # Disarm B
            dis = self.run_cli("b", "ring", "disarm", "--format", "json")
            self.assertEqual(dis.returncode, 0, dis.stderr)
            self.assertFalse(json.loads(dis.stdout)["armed"])
        finally:
            self.stop_daemon(proc)


if __name__ == "__main__":
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("--bin", type=Path)
    p.add_argument("--daemon", type=Path)
    ns, rest = p.parse_known_args()
    if ns.bin:
        BIN = ns.bin
    if ns.daemon:
        DAEMON_BIN = ns.daemon
    sys.argv = [sys.argv[0], *rest]
    unittest.main()
