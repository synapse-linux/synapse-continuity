#!/usr/bin/env python3
# SPDX-License-Identifier: MIT

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

SCHEMA = "synapse.continuity.media-players/v1"
SERVICE = "org.mpris.MediaPlayer2.synapse_test"
MISSING_OPTIONAL_SERVICE = "org.mpris.MediaPlayer2.synapse_missing"


def run(binary: str, env: dict[str, str], output_format: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [binary, "media", "players", "--format", output_format],
        env=env,
        capture_output=True,
        text=True,
        timeout=7,
        check=False,
    )


def run_json(binary: str, env: dict[str, str]) -> dict:
    result = run(binary, env, "json")
    if result.returncode != 0:
        raise AssertionError(
            f"media players failed with {result.returncode}: "
            f"stdout={result.stdout!r} stderr={result.stderr!r}"
        )
    try:
        return json.loads(result.stdout)
    except json.JSONDecodeError as error:
        raise AssertionError(f"media players returned invalid JSON: {result.stdout!r}") from error


def start_fixture(arguments: list[str], env: dict[str, str], root: Path, label: str):
    ready = root / f"{label}.ready"
    log_path = root / f"{label}.log"
    log = log_path.open("w", encoding="utf-8")
    process = subprocess.Popen(arguments + [str(ready)], env=env, stdout=log, stderr=subprocess.STDOUT)
    deadline = time.monotonic() + 8
    while not ready.exists():
        if process.poll() is not None:
            log.close()
            raise AssertionError(
                f"MPRIS fixture exited {process.returncode}: {log_path.read_text(encoding='utf-8')}"
            )
        if time.monotonic() >= deadline:
            process.terminate()
            process.wait(timeout=3)
            log.close()
            raise AssertionError(f"MPRIS fixture did not become ready: {log_path.read_text(encoding='utf-8')}")
        time.sleep(0.02)
    return process, log


def stop_fixture(process: subprocess.Popen, log) -> None:
    if process.poll() is None:
        try:
            process.terminate()
        except ProcessLookupError:
            pass
    try:
        process.wait(timeout=3)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=3)
    log.close()


def check_no_bus(binary: str, env: dict[str, str], root: Path) -> None:
    no_bus_env = env.copy()
    no_bus_env["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path={root / 'missing-session-bus'}"
    result = run_json(binary, no_bus_env)
    assert result["schema"] == SCHEMA
    assert result["available"] is False
    assert result["reason"] == "session-bus-unavailable"
    assert result["count"] == 0 and result["players"] == []


def check_fixture(binary: str, fixture: str, env: dict[str, str], root: Path) -> None:
    process, log = start_fixture([fixture], env, root, "mpris")
    try:
        result = run_json(binary, env)
        assert result["schema"] == SCHEMA
        assert result["available"] is True and result["reason"] == "players-found"
        assert result["count"] == 2 and len(result["players"]) == 2
        assert result["truncated"] is False and result["omitted"] == 0
        assert result["skipped"] == 2

        players = {player["service"]: player for player in result["players"]}
        assert set(players) == {SERVICE, MISSING_OPTIONAL_SERVICE}
        player = players[SERVICE]
        assert player["desktopEntry"] == "synapse-test-player"
        assert player["playbackStatus"] == "Playing"
        # A three-byte UTF-8 character straddles the 511-byte display cap;
        # output must remain valid UTF-8/JSON rather than exposing a partial code point.
        assert len(player["title"].encode("utf-8")) == 510
        title_prefix = 'Fixture "Track"'
        assert player["title"].startswith(title_prefix)
        assert player["artists"] == [
            "Fixture Artist",
            "Second\x1b[31m Artist",
            "Artist 03",
            "Artist 04",
            "Artist 05",
            "Artist 06",
            "Artist 07",
            "Artist 08",
        ]
        assert player["metadataTruncated"] is True
        assert player["canControl"] is True
        assert player["canPlay"] is True and player["canPause"] is True
        assert player["canGoNext"] is False and player["canGoPrevious"] is True

        missing = players[MISSING_OPTIONAL_SERVICE]
        assert missing["desktopEntry"] is None
        assert missing["playbackStatus"] == "Playing"
        assert missing["title"] is None and missing["artists"] == []
        assert missing["metadataTruncated"] is False
        assert all(missing[key] is None for key in (
            "canControl", "canPlay", "canPause", "canGoNext", "canGoPrevious"
        ))

        text_result = run(binary, env, "text")
        assert text_result.returncode == 0, text_result.stderr
        assert SERVICE in text_result.stdout and title_prefix in text_result.stdout
        assert "CanControl=true" in text_result.stdout
        assert "CanGoNext=false" in text_result.stdout
        assert "CanControl=unknown" in text_result.stdout
        assert "metadata truncated: true" in text_result.stdout
        assert "players skipped: 2" in text_result.stdout
        assert "\x1b" not in text_result.stdout
        assert "Second?[31m Artist" in text_result.stdout
        # The command remains a read-only projection; the configured state path
        # must not be created by either output mode.
        assert not (root / "state").exists()
    finally:
        stop_fixture(process, log)

    deadline = time.monotonic() + 3
    while True:
        result = run_json(binary, env)
        if result["reason"] == "no-players":
            break
        if time.monotonic() >= deadline:
            raise AssertionError(f"MPRIS services remained after fixture exit: {result!r}")
        time.sleep(0.02)
    assert result["schema"] == SCHEMA
    assert result["available"] is True and result["count"] == 0
    assert result["players"] == []
    assert not (root / "state").exists()


def check_player_and_discovery_caps(binary: str, fixture: str, env: dict[str, str], root: Path) -> None:
    process, log = start_fixture([fixture, "--many", "257"], env, root, "many-mpris")
    try:
        result = run_json(binary, env)
        expected = [f"org.mpris.MediaPlayer2.synapse_many_{index:03d}" for index in range(16)]
        actual = [player["service"] for player in result["players"]]
        assert result["schema"] == SCHEMA
        assert result["available"] is True and result["reason"] == "players-found"
        assert result["count"] == 16 and actual == expected
        assert result["truncated"] is True and result["omitted"] == 241
        assert result["skipped"] == 0
        assert not (root / "state").exists()

        text_result = run(binary, env, "text")
        assert text_result.returncode == 0, text_result.stderr
        assert "inventory truncated: 241 MPRIS names omitted" in text_result.stdout
        assert "players skipped:" not in text_result.stdout
    finally:
        stop_fixture(process, log)


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: media-inventory.py BINARY FIXTURE", file=sys.stderr)
        return 2
    binary = str(Path(sys.argv[1]).resolve())
    fixture = str(Path(sys.argv[2]).resolve())
    root = Path(tempfile.mkdtemp(prefix="synapse-media-inventory-"))
    env = os.environ.copy()
    env["SYNAPSE_CONTINUITY_STATE_DIR"] = str(root / "state")
    try:
        check_no_bus(binary, env, root)
        check_fixture(binary, fixture, env, root)
        check_player_and_discovery_caps(binary, fixture, env, root)
    finally:
        for path in root.iterdir():
            if path.is_file():
                path.unlink()
            elif path.is_dir():
                shutil.rmtree(path)
        root.rmdir()
    print("media inventory private D-Bus fixture: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
