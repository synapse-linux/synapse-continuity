#!/usr/bin/env bash
set -euo pipefail

binary=${1:?binary path required}
daemon=${2:-}
root=$(mktemp -d)
socket_pid=
cleanup() {
    if [[ -n $socket_pid ]]; then kill "$socket_pid" 2>/dev/null || true; wait "$socket_pid" 2>/dev/null || true; fi
    rm -rf "$root"
}
trap cleanup EXIT
install -d -m 0700 "$root/runtime" "$root/bin" "$root/runtime/synapse-continuity"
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
    "DBUS_SYSTEM_BUS_ADDRESS=unix:path=$root/no-system-bus"
)
expect_fail() { if env "${env_base[@]}" "$@" >/dev/null 2>&1; then echo "expected failure: $*" >&2; exit 1; fi; }

"$binary" --version | grep -Fqx 'synapse-continuity 0.1.0-alpha.1'
"$binary" --help | grep -Fq 'Phase 1 is a broker skeleton'
"$binary" --self-test | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.selftest/v1" and j["framing"]=="pass" and j["memfd"]=="pass"'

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

env "${env_base[@]}" "$binary" peers --format json | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.peers/v1" and j["peers"]==[] and j["discoveryEnabled"] is False'
# peers command syncs discovery into canonical state (hostile -> empty peers)
env "${env_base[@]}" "$binary" state --format json | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.state/v1" and j["peers"]==[]'
# native advertise: hostile env, no system bus -> fail closed, no hang
adv=$(env "${env_base[@]}" "$binary" advertise)
printf '%s' "$adv" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.advertise/v1" and j["committed"] is False'
"$binary" routes --format json | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.routes/v1" and j["routes"]==[] and j["automaticRouting"] is False and j["revision"]==0'
env "${env_base[@]}" "$binary" providers --format text | grep -Fq 'clipboard-wayland: available'

hostile=$(env "${env_base[@]}" WAYLAND_DISPLAY='../../foreign.sock' "$binary" providers --format json)
printf '%s' "$hostile" | python -c 'import json,sys;j=json.load(sys.stdin);p={x["id"]:x for x in j["providers"]};assert p["clipboard-wayland"]["ready"] is False'

# clipboard backend: hostile env, no compositor -> not ready, no hang
clip=$(env "${env_base[@]}" "$binary" clipboard --format json)
printf '%s' "$clip" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.clipboard/v1" and j["ready"] is False'

# clipboard read/write payload: hostile env, no compositor -> fail closed, no hang
printf 'payload-bytes' > "$root/clip-in.txt"
w=$(env "${env_base[@]}" "$binary" clipboard write --in "$root/clip-in.txt" --mime 'text/plain;charset=utf-8')
printf '%s' "$w" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.clipboard/v1" and j["ready"] is False and j["reason"]=="no-compositor"'
r=$(env "${env_base[@]}" "$binary" clipboard read --out "$root/clip-out.txt")
printf '%s' "$r" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.clipboard/v1" and j["ready"] is False'
[[ ! -e "$root/clip-out.txt" ]]

# clipboard sealed-payload loopback (no compositor needed): sealed memfd -> copy -> content
lb=$(env "${env_base[@]}" "$binary" clipboard loopback)
printf '%s' "$lb" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.clipboard-loopback/v1" and j["sealed"] is True and j["copy"] is True and j["content"] is True'

# native transport loopback: framed payload over a peer socketpair -> sealed memfd -> content
nt=$(env "${env_base[@]}" "$binary" ntransport loopback)
printf '%s' "$nt" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.native-transport-loopback/v1" and j["framed"] is True and j["sealed"] is True and j["content"] is True'

# native TCP transport loopback: real localhost TCP bind/connect/accept -> sealed memfd -> content
tcp=$(env "${env_base[@]}" "$binary" ntransport tcploopback)
printf '%s' "$tcp" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.native-tcp-loopback/v1" and j["framed"] is True and j["sealed"] is True and j["content"] is True'

# native peer transport loopback: TCP server accept + client connect + handshake + payload
pl=$(env "${env_base[@]}" "$binary" ntransport peerloop)
printf '%s' "$pl" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.peer-loopback/v1" and j["handshake"] is True and j["sealed"] is True and j["content"] is True'

expect_fail "$binary"
expect_fail "$binary" status --format yaml
expect_fail "$binary" status trailing
expect_fail "$binary" clipboard send
expect_fail "$binary" pair
expect_fail "$binary" state --format yaml

# canonical state: read-only init + load, schema, revision, mode 0600
state=$(env "${env_base[@]}" "$binary" state --format json)
printf '%s' "$state" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.state/v1"
assert j["revision"]==0
assert j["peers"]==[] and j["leases"]==[] and j["routes"]==[]
assert j["mutationEnabled"] is False
'
state_path="$root/runtime/synapse-continuity/state.json"
[[ -f $state_path ]] || { echo 'state file missing' >&2; exit 1; }
perms=$(stat -c '%a' "$state_path")
[[ $perms == '600' ]] || { echo "state perms $perms != 600" >&2; exit 1; }
# hostile: unknown schema major fails closed
printf '{"schema":"synapse.continuity.state/v9","revision":99}
' >"$state_path"
expect_fail env "${env_base[@]}" "$binary" state --format json
# restore canonical default
rm -f "$state_path"

# loopback fixture: peer model + loop suppression + secret/oversized denial
loopback=$(env "${env_base[@]}" "$binary" loopback --format json)
printf '%s' "$loopback" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.loopback/v1"
assert j["peer"]=={"id":"loopback","fingerprint":"test-fingerprint"}
assert j["capability"]=="clipboard.text.push/v1"
assert j["adapter"]=="clipboard-wayland"
assert j["accepted"]==2 and j["suppressed"]==2 and j["denied"]==2 and j["pulls"]==1
assert j["paused"] is True
'

if printf '%s' "$status" | grep -Fq "$root"; then
    echo 'status leaked a runtime path' >&2
    exit 1
fi

# daemon broker: SO_PEERCRED + framed IPC + client dispatch
if [[ -n $daemon ]]; then
    sock="$root/runtime/synapse-continuity/continuity.sock"
    tcp_port=44817
    env "${env_base[@]}" "$daemon" "$sock" --tcp-port $tcp_port &
    daemon_pid=$!
    for _ in $(seq 1 100); do [[ -S $sock ]] && break; sleep 0.02; done
    [[ -S $sock ]] || { echo 'daemon socket missing' >&2; exit 1; }
    perms=$(stat -c '%a' "$sock")
    [[ $perms == '700' ]] || { echo "daemon socket perms $perms != 700" >&2; exit 1; }

    dstatus=$(env "${env_base[@]}" "$binary" daemon status)
    printf '%s' "$dstatus" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.status/v1"
assert j["mode"]=="inventory-only"
'
    dloop=$(env "${env_base[@]}" "$binary" daemon loopback)
    printf '%s' "$dloop" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.loopback/v1"
assert j["accepted"]==2 and j["suppressed"]==2 and j["denied"]==2
'
    # unknown command -> error frame (fail closed, surfaced as error JSON)
    dunknown=$(env "${env_base[@]}" "$binary" daemon nonsense)
    printf '%s' "$dunknown" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.error/v1"
assert j["error"]=="unknown-command"
'
    # native TCP peer receive -> pending transfer (no auto-apply)
    printf 'SYNAPSE-DAEMON-TCP' > "$root/tcp-in.txt"
    env "${env_base[@]}" "$binary" ntransport send 127.0.0.1 $tcp_port "$root/tcp-in.txt" >/dev/null
    sleep 0.3
    pending=$(env "${env_base[@]}" "$binary" transfer pending)
    printf '%s' "$pending" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.transfers/v1"
assert j["count"]==1
assert j["transfers"][0]["peer"]=="peer-pc"
assert j["transfers"][0]["bytes"]==18
'
    kill "$daemon_pid" 2>/dev/null || true
    wait "$daemon_pid" 2>/dev/null || true
fi

# route/lease model: plan -> apply -> conflict -> rollback (single-process scenario)
scenario=$(env "${env_base[@]}" "$binary" route scenario)
printf '%s' "$scenario" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.route-scenario/v1"
assert j["applied"] is True
assert j["conflictDenied"] is True
assert j["staleDenied"] is True
assert j["rollbackOk"] is True
assert j["leasesAfter"]==0
'
# interactive surface: single-process plan/apply (model is in-memory until peer discovery)
plan=$(env "${env_base[@]}" "$binary" route plan --peer loopback --capability clipboard.text.push/v1 --adapter clipboard-wayland --direction push --origin-proven)
printf '%s' "$plan" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.plan/v1"
assert j["peer"]=="loopback" and j["capability"]=="clipboard.text.push/v1"
assert j["adapter"]=="clipboard-wayland" and j["direction"]=="push"
assert j["originProven"] is True and j["revision"]==0 and j["applied"] is False
'

# canonical-state persistence: plan/apply/rollback across separate processes
rtp="$root/routepersist"
mkdir -p "$rtp/synapse-continuity"
RP="env ${env_base[@]} XDG_RUNTIME_DIR=$rtp"
# plan-1 -> apply -> 1 lease persisted (revision 1)
$RP "$binary" route plan --peer peer-abc --capability clipboard.text.push/v1 --adapter clipboard-wayland --direction push --origin-proven >/dev/null
$RP "$binary" route apply --plan plan-1 --revision 0 >/dev/null
state=$(env "${env_base[@]}" XDG_RUNTIME_DIR="$rtp" "$binary" state --format json)
printf '%s' "$state" | python -c '
import json,sys
j=json.load(sys.stdin)
assert len(j["leases"])==1
assert j["leases"][0]["peer"]=="peer-abc" and j["leases"][0]["revision"]==1
assert j["leases"][0]["adapter"]=="clipboard-wayland"
'
# conflict: same peer/capability/direction, different adapter -> apply denied
$RP "$binary" route plan --peer peer-abc --capability clipboard.text.push/v1 --adapter kdeconnect --direction push --origin-proven >/dev/null
if env "${env_base[@]}" XDG_RUNTIME_DIR="$rtp" "$binary" route apply --plan plan-2 --revision 0 >/dev/null 2>&1; then
    echo 'expected conflict denial' >&2; exit 1
fi
# expiry: forge plan-2 expiresAt in the past -> apply denied (preserve compact JSON format)
python3 - "$rtp/synapse-continuity/state.json" <<'PY'
import re,sys
p=sys.argv[1]
t=open(p).read()
# find plan-2 object and set its expiresAt to 1
m=re.search(r'\{"id":"plan-2".*?\}', t)
assert m
obj=m.group(0)
obj=re.sub(r'"expiresAt":\d+', '"expiresAt":1', obj)
t=t[:m.start()]+obj+t[m.end():]
open(p,'w').write(t)
PY
if env "${env_base[@]}" XDG_RUNTIME_DIR="$rtp" "$binary" route apply --plan plan-2 --revision 0 >/dev/null 2>&1; then
    echo 'expected expiry denial' >&2; exit 1
fi
# rollback plan-1 -> leases empty
$RP "$binary" route rollback --plan plan-1 >/dev/null
state=$(env "${env_base[@]}" XDG_RUNTIME_DIR="$rtp" "$binary" state --format json)
printf '%s' "$state" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["leases"]==[]
'
rm -rf "$rtp"

# scenario remains deterministic (in-memory cores, no persistence)
scenario2=$(env "${env_base[@]}" "$binary" route scenario)
printf '%s' "$scenario2" | python -c '
import json,sys
j=json.load(sys.stdin)
assert j["applied"] is True and j["conflictDenied"] is True
assert j["staleDenied"] is True and j["rollbackOk"] is True and j["leasesAfter"]==0
'

echo 'synapse-continuity tests: PASS'
