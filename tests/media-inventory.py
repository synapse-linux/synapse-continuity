#!/usr/bin/env python3
# SPDX-License-Identifier: MIT

import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

SCHEMA = "synapse.continuity.media-players/v1"
COMMAND_SCHEMA = "synapse.continuity.media-command/v1"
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


def run_command(binary: str, env: dict[str, str], player_id: str, action: str,
                argument: str | None = None, output_format: str = "json") -> subprocess.CompletedProcess[str]:
    command = [binary, "media", "command", player_id, action]
    if argument is not None:
        command.append(argument)
    command.extend(["--format", output_format])
    return subprocess.run(command, env=env, capture_output=True, text=True, timeout=7, check=False)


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


def read_call_counts(path: Path) -> dict[str, int]:
    values = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        key, value = line.split("=", 1)
        values[key] = int(value)
    return values


def check_no_bus(binary: str, env: dict[str, str], root: Path) -> None:
    no_bus_env = env.copy()
    no_bus_env["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path={root / 'missing-session-bus'}"
    result = run_json(binary, no_bus_env)
    assert result["schema"] == SCHEMA
    assert result["available"] is False
    assert result["reason"] == "session-bus-unavailable"
    assert result["count"] == 0 and result["players"] == []
    command = run_command(binary, no_bus_env, "player-0000000000000000", "pause")
    assert command.returncode == 1
    command_result = json.loads(command.stdout)
    assert command_result["schema"] == COMMAND_SCHEMA
    assert command_result["accepted"] is False
    assert command_result["reason"] == "session-bus-unavailable"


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
        assert re.fullmatch(r"player-[0-9a-f]{16}", player["id"])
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
        assert player["canSeek"] is True

        missing = players[MISSING_OPTIONAL_SERVICE]
        assert missing["desktopEntry"] is None
        assert missing["playbackStatus"] == "Playing"
        assert missing["title"] is None and missing["artists"] == []
        assert missing["metadataTruncated"] is False
        assert all(missing[key] is None for key in (
            "canControl", "canPlay", "canPause", "canGoNext", "canGoPrevious", "canSeek"
        ))

        text_result = run(binary, env, "text")
        assert text_result.returncode == 0, text_result.stderr
        assert SERVICE in text_result.stdout and title_prefix in text_result.stdout
        assert "CanControl=true" in text_result.stdout
        assert "CanGoNext=false" in text_result.stdout
        assert "CanSeek=true" in text_result.stdout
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


def check_media_control(binary: str, fixture: str, env: dict[str, str], root: Path) -> None:
    calls_path = root / "media-calls.txt"
    process, log = start_fixture([fixture, "--control", str(calls_path)], env, root, "control-mpris")
    try:
        inventory = run_json(binary, env)
        player = next(item for item in inventory["players"] if item["service"] == SERVICE)
        player_id = player["id"]

        paused = run_command(binary, env, player_id, "pause")
        assert paused.returncode == 0, paused.stderr
        pause_result = json.loads(paused.stdout)
        assert pause_result["schema"] == COMMAND_SCHEMA
        assert pause_result["playerId"] == player_id and pause_result["action"] == "pause"
        assert pause_result["accepted"] is True and pause_result["reason"] == "method-accepted"
        assert re.fullmatch(r"req-[0-9a-f]{32}", pause_result["requestId"])
        assert SERVICE not in paused.stdout
        counts = read_call_counts(calls_path)
        assert counts["Pause"] == 1 and sum(counts.values()) == 1

        for action, method in (("play", "Play"), ("stop", "Stop"), ("previous", "Previous")):
            controlled = run_command(binary, env, player_id, action)
            assert controlled.returncode == 0, controlled.stderr
            controlled_result = json.loads(controlled.stdout)
            assert controlled_result["accepted"] is True and controlled_result["action"] == action
            assert read_call_counts(calls_path)[method] == 1

        # Capability refusal is decided before invoking a method.
        skipped = run_command(binary, env, player_id, "next")
        assert skipped.returncode == 1
        assert json.loads(skipped.stdout)["reason"] == "command-unsupported"
        assert read_call_counts(calls_path)["Next"] == 0
        skipped_text = run_command(binary, env, player_id, "next", output_format="text")
        assert skipped_text.returncode == 1
        assert f"media command next for {player_id}: refused (command-unsupported" in skipped_text.stdout
        assert SERVICE not in skipped_text.stdout

        relative = run_command(binary, env, player_id, "seek-relative", "-15")
        assert relative.returncode == 0, relative.stderr
        assert json.loads(relative.stdout)["accepted"] is True
        assert read_call_counts(calls_path)["Seek"] == 1

        absolute = run_command(binary, env, player_id, "seek-to", "120")
        assert absolute.returncode == 0, absolute.stderr
        assert json.loads(absolute.stdout)["accepted"] is True
        assert read_call_counts(calls_path)["SetPosition"] == 1

        outside_track = run_command(binary, env, player_id, "seek-to", "3601")
        assert outside_track.returncode == 1
        assert json.loads(outside_track.stdout)["reason"] == "track-unavailable"
        assert read_call_counts(calls_path)["SetPosition"] == 1

        bad_range = run_command(binary, env, player_id, "seek-relative", "3601")
        assert bad_range.returncode == 1
        assert json.loads(bad_range.stdout)["reason"] == "seek-out-of-range"
        assert read_call_counts(calls_path)["Seek"] == 1
        assert not (root / "state").exists()
    finally:
        stop_fixture(process, log)

    # A process restart reacquiring the same well-known name must not inherit a
    # stale player handle or receive a command selected for the old owner.
    stale = run_command(binary, env, player_id, "pause")
    assert stale.returncode == 1
    assert json.loads(stale.stdout)["reason"] == "player-unknown"

    new_calls = root / "media-calls-restarted.txt"
    process, log = start_fixture([fixture, "--control", str(new_calls)], env, root, "control-restarted")
    try:
        restarted = run_json(binary, env)
        new_player = next(item for item in restarted["players"] if item["service"] == SERVICE)
        assert new_player["id"] != player_id
        stale = run_command(binary, env, player_id, "pause")
        assert stale.returncode == 1
        assert json.loads(stale.stdout)["reason"] == "player-unknown"
        assert read_call_counts(new_calls)["Pause"] == 0
        current = run_command(binary, env, new_player["id"], "pause")
        assert current.returncode == 0
        assert read_call_counts(new_calls)["Pause"] == 1
    finally:
        stop_fixture(process, log)


def check_media_control_next(binary: str, fixture: str, env: dict[str, str], root: Path) -> None:
    calls_path = root / "media-next-calls.txt"
    process, log = start_fixture([fixture, "--control-next", str(calls_path)],
                                 env, root, "control-next")
    try:
        inventory = run_json(binary, env)
        player = next(item for item in inventory["players"] if item["service"] == SERVICE)
        assert player["canGoNext"] is True
        result = run_command(binary, env, player["id"], "next")
        assert result.returncode == 0, result.stderr
        assert json.loads(result.stdout)["accepted"] is True
        assert read_call_counts(calls_path)["Next"] == 1
    finally:
        stop_fixture(process, log)


def check_media_control_control_denied(binary: str, fixture: str, env: dict[str, str], root: Path) -> None:
    calls_path = root / "media-no-control-calls.txt"
    process, log = start_fixture([fixture, "--no-control", str(calls_path)],
                                 env, root, "control-denied")
    try:
        inventory = run_json(binary, env)
        player = next(item for item in inventory["players"] if item["service"] == SERVICE)
        assert player["canControl"] is False
        result = run_command(binary, env, player["id"], "pause")
        assert result.returncode == 1
        assert json.loads(result.stdout)["reason"] == "command-unsupported"
        assert read_call_counts(calls_path)["Pause"] == 0
    finally:
        stop_fixture(process, log)


def check_media_owner_change(binary: str, fixture: str, env: dict[str, str], root: Path) -> None:
    calls_path = root / "media-owner-change-calls.txt"
    process, log = start_fixture([fixture, "--release-owner", str(calls_path)],
                                 env, root, "control-owner-change")
    try:
        inventory = run_json(binary, env)
        player = next(item for item in inventory["players"] if item["service"] == SERVICE)
        result = run_command(binary, env, player["id"], "pause")
        assert result.returncode == 1
        assert json.loads(result.stdout)["reason"] == "player-owner-changed"
        assert read_call_counts(calls_path)["Pause"] == 0
    finally:
        stop_fixture(process, log)


def check_media_control_timeout(binary: str, fixture: str, env: dict[str, str], root: Path) -> None:
    calls_path = root / "media-timeout-calls.txt"
    process, log = start_fixture([fixture, "--stall-pause", str(calls_path)],
                                 env, root, "control-timeout")
    try:
        inventory = run_json(binary, env)
        player = next(item for item in inventory["players"] if item["service"] == SERVICE)
        result = run_command(binary, env, player["id"], "pause")
        assert result.returncode == 1
        assert json.loads(result.stdout)["reason"] == "player-timeout"
        assert read_call_counts(calls_path)["Pause"] == 1
    finally:
        stop_fixture(process, log)


def check_media_control_rejection(binary: str, fixture: str, env: dict[str, str], root: Path) -> None:
    calls_path = root / "media-rejected-calls.txt"
    process, log = start_fixture([fixture, "--control", "--reject-pause", str(calls_path)],
                                 env, root, "control-rejected")
    try:
        inventory = run_json(binary, env)
        player = next(item for item in inventory["players"] if item["service"] == SERVICE)
        result = run_command(binary, env, player["id"], "pause")
        assert result.returncode == 1
        assert json.loads(result.stdout)["reason"] == "player-rejected"
        assert read_call_counts(calls_path)["Pause"] == 1
    finally:
        stop_fixture(process, log)


def check_player_and_discovery_caps(binary: str, fixture: str, env: dict[str, str], root: Path) -> None:
    calls_path = root / "many-calls.txt"
    process, log = start_fixture([fixture, "--many-control", "257", str(calls_path)],
                                 env, root, "many-mpris")
    try:
        result = run_json(binary, env)
        expected = [f"org.mpris.MediaPlayer2.synapse_many_{index:03d}" for index in range(16)]
        actual = [player["service"] for player in result["players"]]
        assert result["schema"] == SCHEMA
        assert result["available"] is True and result["reason"] == "players-found"
        assert result["count"] == 16 and actual == expected
        assert result["truncated"] is True and result["omitted"] == 241
        assert result["skipped"] == 0
        overflow_command = run_command(binary, env, result["players"][0]["id"], "pause")
        assert overflow_command.returncode == 1
        assert json.loads(overflow_command.stdout)["reason"] == "player-search-truncated"
        assert sum(read_call_counts(calls_path).values()) == 0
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
        check_media_control(binary, fixture, env, root)
        check_media_control_next(binary, fixture, env, root)
        check_media_control_control_denied(binary, fixture, env, root)
        check_media_owner_change(binary, fixture, env, root)
        check_media_control_timeout(binary, fixture, env, root)
        check_media_control_rejection(binary, fixture, env, root)
        check_player_and_discovery_caps(binary, fixture, env, root)
    finally:
        for path in root.iterdir():
            if path.is_file():
                path.unlink()
            elif path.is_dir():
                shutil.rmtree(path)
        root.rmdir()
    print("media inventory and command private D-Bus fixtures: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
