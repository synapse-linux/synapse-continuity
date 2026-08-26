#!/usr/bin/env bash
set -euo pipefail

binary=${1:?binary path required}
root=$(mktemp -d)
socket_pid=
cleanup() {
    if [[ -n $socket_pid ]]; then kill "$socket_pid" 2>/dev/null || true; wait "$socket_pid" 2>/dev/null || true; fi
    rm -rf "$root"
}
trap cleanup EXIT
install -d -m 0700 "$root/runtime" "$root/bin"
for executable in kdeconnect-cli deskflow-core; do
    cat >"$root/bin/$executable" <<'SH'
#!/usr/bin/env sh
exit 0
SH
    chmod 0755 "$root/bin/$executable"
done

python - "$root/runtime/wayland-test" "$root/socket-ready" <<'PY' &
import pathlib, socket, sys, time
path, marker = sys.argv[1:]
sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
sock.bind(path)
pathlib.Path(marker).write_text("ready\n")
try:
    time.sleep(60)
finally:
    sock.close()
PY
socket_pid=$!
for _ in $(seq 1 100); do [[ -e $root/socket-ready ]] && break; sleep 0.02; done
[[ -S $root/runtime/wayland-test ]]

env_base=(
    "PATH=$root/bin:/usr/bin"
    "XDG_RUNTIME_DIR=$root/runtime"
    "WAYLAND_DISPLAY=wayland-test"
    "DBUS_SESSION_BUS_ADDRESS=unix:path=$root/no-session-bus"
)
expect_fail() { if env "${env_base[@]}" "$@" >/dev/null 2>&1; then echo "expected failure: $*" >&2; exit 1; fi; }

"$binary" --version | grep -Fqx 'synapse-continuity 0.1.0-alpha.1'
"$binary" --help | grep -Fq 'Phase 0 is read-only'

status=$(env "${env_base[@]}" "$binary" status --format json)
printf '%s' "$status" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"] == "synapse.continuity.status/v1"
assert j["mode"] == "inventory-only"
assert j["mutationEnabled"] is False
assert j["summary"] == {"providers": 4, "ready": 1, "capabilities": 8}
p={x["id"]:x for x in j["providers"]}
assert set(p)=={"kdeconnect","deskflow","clipboard-wayland","macos-builtins"}
assert p["kdeconnect"]["installed"] is True and p["kdeconnect"]["ready"] is False
assert p["deskflow"]["installed"] is True and p["deskflow"]["ready"] is False
assert p["clipboard-wayland"]["ready"] is True
assert p["macos-builtins"]["ready"] is False
assert all(x["inventorySupported"] is True for x in p.values())
'

providers=$(env "${env_base[@]}" "$binary" providers --format json)
printf '%s' "$providers" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.providers/v1" and len(j["providers"])==4'

capabilities=$("$binary" capabilities --format json)
printf '%s' "$capabilities" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.capabilities/v1"
ids={x["id"] for x in j["capabilities"]}
assert ids=={"clipboard/v1","files-and-urls/v1","activity-handoff/v1","device-status/v1","notifications/v1","media-control/v1","find-ring/v1","input-sharing/v1"}
assert next(x for x in j["capabilities"] if x["id"]=="device-status/v1")["state"]=="inventory-only"
assert all(x["state"]=="planned" for x in j["capabilities"] if x["id"]!="device-status/v1")
'

"$binary" peers --format json | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.peers/v1" and j["peers"]==[] and j["discoveryEnabled"] is False'
"$binary" routes --format json | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.routes/v1" and j["routes"]==[] and j["automaticRouting"] is False and j["revision"]==0'
env "${env_base[@]}" "$binary" providers --format text | grep -Fq 'clipboard-wayland: available'

hostile=$(env "${env_base[@]}" WAYLAND_DISPLAY='../../foreign.sock' "$binary" providers --format json)
printf '%s' "$hostile" | python -c 'import json,sys;j=json.load(sys.stdin);p={x["id"]:x for x in j["providers"]};assert p["clipboard-wayland"]["ready"] is False'

expect_fail "$binary"
expect_fail "$binary" status --format yaml
expect_fail "$binary" status trailing
expect_fail "$binary" clipboard send
expect_fail "$binary" pair

if printf '%s' "$status" | grep -Fq "$root"; then
    echo 'status leaked a runtime path' >&2
    exit 1
fi

echo 'synapse-continuity tests: PASS'
