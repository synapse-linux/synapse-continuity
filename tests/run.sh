#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

binary=${1:?binary path required}
daemon=${2:-}
owner_test=${3:-}
root=$(mktemp -d)
socket_pid=
daemon_pid=
cleanup() {
    if [[ -n $daemon_pid ]]; then kill "$daemon_pid" 2>/dev/null || true; wait "$daemon_pid" 2>/dev/null || true; fi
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

python3 - "$root/runtime/wayland-test" "$root/socket-ready" <<'PY' &
import os, pathlib, socket, sys, time
path, marker = sys.argv[1:]
sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
sock.bind(path)
sock.listen(8)
os.chmod(path, 0o700)
pathlib.Path(marker).write_text("ready\n")
# A ready-but-refusing compositor: each client connection is closed at once so
# Wayland clients fail fast and deterministically instead of blocking forever
# on a handshake that never arrives.
sock.settimeout(60)
end = time.time() + 60
try:
    while time.time() < end:
        try:
            peer, _ = sock.accept()
        except (TimeoutError, OSError):
            break
        try:
            peer.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        peer.close()
finally:
    sock.close()
    try:
        os.unlink(path)
    except FileNotFoundError:
        pass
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
help_text=$("$binary" --help)
printf '%s\n' "$help_text" | grep -Fq 'Peer payloads are never placed in argv'
printf '%s\n' "$help_text" | grep -Fq 'retained'
printf '%s\n' "$help_text" | grep -Fq -- '--tcp-port'
"$binary" --self-test | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.selftest/v1" and j["framing"]=="pass" and j["memfd"]=="pass"'

status=$(env "${env_base[@]}" "$binary" status --format json)
printf '%s' "$status" | python3 -c '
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
printf '%s' "$providers" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.providers/v1" and len(j["providers"])==4'

capabilities=$("$binary" capabilities --format json)
printf '%s' "$capabilities" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.capabilities/v1"
ids={x["id"] for x in j["capabilities"]}
assert ids=={"clipboard/v1","files-and-urls/v1","activity-handoff/v1","device-status/v1","notifications/v1","media-control/v1","find-ring/v1","input-sharing/v1"}
assert all(x["state"]=="partial" for x in j["capabilities"])
'

env "${env_base[@]}" "$binary" peers --format json | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.peers/v1" and j["peers"]==[] and j["discoveryEnabled"] is False'
# dial-by-peer fails closed in a hostile environment: no discovery pass may
# turn into a guessed host or port, and a resolution refusal must not inherit
# a stale errno from the avahi client.
dp=$(env "${env_base[@]}" "$binary" ntransport send --peer peer-0000000000000001 --file "$root/clip-in.txt" 2>&1 || true)
printf '%s' "$dp" | grep -Fq 'reason=peer-unknown'
printf '%s' "$dp" | grep -Fq 'errno=0'
expect_fail env "${env_base[@]}" "$binary" ntransport send --peer peer-0000000000000001 --file "$root/clip-in.txt"
expect_fail env "${env_base[@]}" "$binary" ntransport send --peer peer-bad --file "$root/clip-in.txt"
expect_fail env "${env_base[@]}" "$binary" ntransport send --peer peer-0000000000000001
# --peer without --file is a usage error, not a silent default
dppf=$(env "${env_base[@]}" "$binary" ntransport send --peer peer-0000000000000001 2>&1 || true)
printf '%s' "$dppf" | grep -Fq -- '--file'
# the positional host/port form still works unchanged
dp2=$(env "${env_base[@]}" "$binary" ntransport send 127.0.0.1 1 "$root/clip-in.txt" 2>&1 || true)
printf '%s' "$dp2" | grep -Fq 'ntransport send failed'

# peers command syncs discovery into canonical state (hostile -> empty peers)
env "${env_base[@]}" "$binary" state --format json | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.state/v1" and j["peers"]==[]'
# native advertise: hostile env, no system bus -> fail closed, no hang
adv=$(env "${env_base[@]}" "$binary" advertise || true)
printf '%s' "$adv" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.advertise/v1" and j["committed"] is False'
expect_fail env "${env_base[@]}" "$binary" advertise
"$binary" routes --format json | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.routes/v1" and j["routes"]==[] and j["automaticRouting"] is False and j["revision"]==0'
env "${env_base[@]}" "$binary" providers --format text | grep -Fq 'clipboard-wayland: available'

hostile=$(env "${env_base[@]}" WAYLAND_DISPLAY='../../foreign.sock' "$binary" providers --format json)
printf '%s' "$hostile" | python3 -c 'import json,sys;j=json.load(sys.stdin);p={x["id"]:x for x in j["providers"]};assert p["clipboard-wayland"]["ready"] is False'

# clipboard backend: hostile env, no compositor -> not ready, no hang
clip=$(env "${env_base[@]}" "$binary" clipboard --format json)
printf '%s' "$clip" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.clipboard/v1" and j["ready"] is False'

# clipboard read/write payload: hostile env, no compositor -> fail closed, no hang
printf 'payload-bytes' > "$root/clip-in.txt"
w=$(env "${env_base[@]}" "$binary" clipboard write --in "$root/clip-in.txt" --mime 'text/plain;charset=utf-8' || true)
printf '%s' "$w" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.clipboard/v1" and j["ready"] is False and j["retained"] is False and j["reason"]=="no-compositor"'
if env "${env_base[@]}" "$binary" clipboard write --in "$root/clip-in.txt" --mime 'text/plain;charset=utf-8' >/dev/null 2>&1; then
    echo 'clipboard write reported success without compositor retention' >&2; exit 1
fi
r=$(env "${env_base[@]}" "$binary" clipboard read --out "$root/clip-out.txt" || true)
printf '%s' "$r" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.clipboard/v1" and j["ready"] is False'
[[ ! -e "$root/clip-out.txt" ]]

# clipboard sealed-payload loopback (no compositor needed): sealed memfd -> copy -> content
lb=$(env "${env_base[@]}" "$binary" clipboard loopback)
printf '%s' "$lb" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.clipboard-loopback/v1" and j["sealed"] is True and j["copy"] is True and j["content"] is True'

# native transport loopback: framed payload over a peer socketpair -> sealed memfd -> content
nt=$(env "${env_base[@]}" "$binary" ntransport loopback)
printf '%s' "$nt" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.native-transport-loopback/v1" and j["framed"] is True and j["sealed"] is True and j["content"] is True'

# native TCP transport loopback: real localhost TCP bind/connect/accept -> sealed memfd -> content
tcp=$(env "${env_base[@]}" "$binary" ntransport tcploopback)
printf '%s' "$tcp" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.native-tcp-loopback/v1" and j["framed"] is True and j["sealed"] is True and j["content"] is True'

# native peer transport loopback: TCP server accept + client connect + handshake + payload
pl=$(env "${env_base[@]}" "$binary" ntransport peerloop)
printf '%s' "$pl" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.continuity.peer-loopback/v1" and j["handshake"] is True and j["sealed"] is True and j["content"] is True'

expect_fail "$binary"
expect_fail "$binary" status --format yaml
expect_fail "$binary" status trailing
expect_fail "$binary" clipboard send
expect_fail "$binary" pair
expect_fail "$binary" state --format yaml
expect_fail "$binary" input receive --peer peer-bad
expect_fail "$binary" input receive --peer peer-pc --lease-ms 999
expect_fail "$binary" input share --peer peer-test
expect_fail "$binary" input share --peer peer-test --edge center
expect_fail "$binary" input share --peer peer-test --edge right --lease-ms 999

# canonical state: read-only init + load, schema, revision, mode 0600
state=$(env "${env_base[@]}" "$binary" state --format json)
printf '%s' "$state" | python3 -c '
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
printf '%s' "$loopback" | python3 -c '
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
    # A free loopback port is chosen at runtime so an interrupted run cannot
    # leave a stale listener behind that breaks the next one.
    tcp_port=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));port=s.getsockname()[1];s.close();print(port)')
    env "${env_base[@]}" "$daemon" --socket "$sock" --tcp-port $tcp_port &
    daemon_pid=$!
    for _ in $(seq 1 100); do [[ -S $sock ]] && break; sleep 0.02; done
    [[ -S $sock ]] || { echo 'daemon socket missing' >&2; exit 1; }
    perms=$(stat -c '%a' "$sock")
    [[ $perms == '700' ]] || { echo "daemon socket perms $perms != 700" >&2; exit 1; }

    dstatus=$(env "${env_base[@]}" "$binary" daemon status)
    printf '%s' "$dstatus" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.status/v1"
assert j["mode"]=="inventory-only"
'
    dloop=$(env "${env_base[@]}" "$binary" daemon loopback)
    printf '%s' "$dloop" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.loopback/v1"
assert j["accepted"]==2 and j["suppressed"]==2 and j["denied"]==2
'
    receiver_status=$(env "${env_base[@]}" "$binary" daemon input.receive.status '{}')
    printf '%s' "$receiver_status" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.input-receiver/v1"
assert j["armed"] is False and j["ready"] is False and j["active"] is False
assert j["owned"] is False
assert j["selectedPeer"] is None and j["leaseMs"]==0
'
    receiver_stopped=$(env "${env_base[@]}" "$binary" daemon input.receive.stop '{}')
    printf '%s' "$receiver_stopped" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.input-receiver/v1" and j["armed"] is False
assert j["owned"] is False
'
    arm_without_portal=$(env "${env_base[@]}" "$binary" daemon input.receive.arm '{"selectedPeer":"peer-pc","leaseMs":60000,"consent":"portal-approved"}')
    printf '%s' "$arm_without_portal" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.error/v1" and j["error"]=="portal-fd-required"
'
    if [[ -n $owner_test ]]; then
        "$owner_test" "$sock"
    fi
    # unknown command -> error frame (fail closed, surfaced as error JSON)
    dunknown=$(env "${env_base[@]}" "$binary" daemon nonsense)
    printf '%s' "$dunknown" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.error/v1"
assert j["error"]=="unknown-command"
'
    # native TCP peer receive -> pending transfer (no auto-apply)
    printf 'SYNAPSE-DAEMON-TCP' > "$root/tcp-in.txt"
    env "${env_base[@]}" SYNAPSE_CONTINUITY_PEER_ID=peer-pc "$binary" ntransport send 127.0.0.1 $tcp_port "$root/tcp-in.txt" >/dev/null
    sleep 0.3
    pending=$(env "${env_base[@]}" "$binary" transfer pending)
    printf '%s' "$pending" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["schema"]=="synapse.continuity.transfers/v1"
assert j["count"]==1
assert j["transfers"][0]["peer"]=="peer-pc"
assert j["transfers"][0]["bytes"]==18
assert j["transfers"][0]["mime"]=="text/plain;charset=utf-8", j
assert j["transfers"][0]["originProven"] is False, j
assert j["transfers"][0]["trust"] == "unattested", j
'
    token=$(printf '%s' "$pending" | python3 -c 'import json,sys;print(json.load(sys.stdin)["transfers"][0]["id"])')
    payload_file=$(printf '%s' "$pending" | python3 -c 'import json,sys;print(json.load(sys.stdin)["transfers"][0]["path"])')

    # accept without a compositor must fail and keep the payload untouched
    if printf y | env "${env_base[@]}" "$binary" transfer accept "$token" >/dev/null 2>&1; then
        echo 'accept consumed a payload the compositor never retained' >&2; exit 1
    fi
    [[ -f "$payload_file" ]] || { echo 'failed accept destroyed the pending payload' >&2; exit 1; }
    env "${env_base[@]}" "$binary" transfer pending | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["count"]==1
'

    # ---- broker message envelope, descriptor intake and save ----
    env "${env_base[@]}" "$binary" transfer pending --format json > "$root/step2-pending.json"
    python3 - "$binary" "$sock" "$root" "$token" <<'PYE'
import fcntl
import json
import os
import socket
import struct
import sys

binary, sock_path, root, token = sys.argv[1:5]
MAGIC = b'SC1\x00'
HEADER = 16
F_ADD_SEALS = 1033
SEALS_SHRINK_WRITE = 0x0A
MAX_TRANSFER = 8 * 1024 * 1024
MIME = 'text/plain;charset=utf-8'


def frame(t, flags, payload, seq=1):
    body = payload.encode() if isinstance(payload, str) else payload
    return MAGIC + bytes([1, t, flags & 0xFF, (flags >> 8) & 0xFF]) + struct.pack('<II', seq, len(body)) + body


def msg(command, params=None, versioned=True):
    doc = {"command": command}
    if versioned:
        doc = {"schema": "synapse.continuity.message/v1", "seq": 1, "command": command}
    if params is not None:
        doc["params"] = params
    return json.dumps(doc)


def call(command, params=None, fd=-1, flags=0, versioned=True):
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(10)
    sock.connect(sock_path)
    packet = frame(1, flags, msg(command, params, versioned))
    if fd >= 0:
        sock.sendmsg([packet], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack('i', fd))])
    else:
        sock.sendall(packet)
    hdr = sock.recv(HEADER)
    if len(hdr) < HEADER:
        sock.close()
        return 'closed'
    length = struct.unpack('<I', hdr[12:16])[0]
    body = b''
    while len(body) < length:
        chunk = sock.recv(length - len(body))
        if not chunk:
            break
        body += chunk
    sock.close()
    return json.loads(body.decode())


def error_of(reply):
    return reply.get('error') if isinstance(reply, dict) else 'closed'


def memfd(size, seal=True):
    fd = os.memfd_create('continuity-test', os.MFD_ALLOW_SEALING)
    if size:
        os.ftruncate(fd, size)
    if seal:
        fcntl.fcntl(fd, F_ADD_SEALS, SEALS_SHRINK_WRITE)
    os.lseek(fd, 0, os.SEEK_SET)
    return fd


def close_fd(fd):
    try:
        os.close(fd)
    except OSError:
        pass


# A legacy read-only command still works without declaring the schema, but an
# unversioned request can never reach a broker command.
assert call('status', versioned=False)['schema'] == 'synapse.continuity.status/v1'
assert error_of(call('transfer.list', versioned=False)) == 'unknown-command'
assert error_of(call('transfer.accept', {"id": token, "consent": "confirmed"}, versioned=False)) == 'unknown-command'

listed = call('transfer.list')
assert listed['schema'] == 'synapse.continuity.transfers/v1', listed
assert listed['count'] == 1 and listed['transfers'][0]['id'] == token, listed
assert listed['transfers'][0]['trust'] == 'unattested', listed

# Consent is a machine field: without it the broker refuses before any apply.
assert error_of(call('transfer.accept', {"id": token})) == 'consent-required'
assert error_of(call('transfer.accept', {"id": token, "consent": "no"})) == 'consent-required'
assert error_of(call('transfer.accept', {"id": "transfer-nope", "consent": "confirmed"})) == 'unknown-transfer'
assert error_of(call('transfer.accept',
                     {"id": "transfer-../../etc/passwd", "consent": "confirmed"})) == 'invalid-token'

# A sealed memfd is the only accepted payload carrier. The suite has no
# compositor, so the broker must report the honest failure it observed.
good = memfd(64)
reply = call('clipboard.write', {"mime": MIME}, fd=good, flags=1)
assert reply['schema'] == 'synapse.continuity.clipboard/v1', reply
assert reply['retained'] is False and reply['reason'] == 'no-compositor', reply
close_fd(good)

regular = os.open(os.path.join(root, 'tcp-in.txt'), os.O_RDONLY)
assert error_of(call('clipboard.write', {"mime": MIME}, fd=regular, flags=1)) == 'payload-invalid'
close_fd(regular)
unsealed = memfd(64, seal=False)
assert error_of(call('clipboard.write', {"mime": MIME}, fd=unsealed, flags=1)) == 'payload-invalid'
close_fd(unsealed)
oversized = memfd(MAX_TRANSFER + 64)
assert error_of(call('clipboard.write', {"mime": MIME}, fd=oversized, flags=1)) == 'payload-invalid'
close_fd(oversized)
empty = memfd(0)
assert error_of(call('clipboard.write', {"mime": MIME}, fd=empty, flags=1)) == 'payload-invalid'
close_fd(empty)

# A declared flag with no descriptor, or a descriptor with no flag, fails
# closed with no response at all.
assert call('clipboard.write', {"mime": MIME}, flags=1) == 'closed'
leak = memfd(32)
assert call('clipboard.write', {"mime": MIME}, fd=leak, flags=0) == 'closed'
close_fd(leak)
assert error_of(call('clipboard.write', None, fd=memfd(32), flags=1)) == 'mime-required'
assert error_of(call('clipboard.write', {"mime": 'text/plain;charset="x"'},
                     fd=memfd(32), flags=1)) == 'invalid-mime'

# transfer.save copies the captured payload to an operator-chosen path and does
# not consume the pending record.
dest = os.path.join(root, 'saved.bin')
saved = call('transfer.save', {"id": token, "consent": "confirmed", "path": dest})
assert saved.get('saved') is True and saved['bytes'] == 18, saved
assert open(dest, 'rb').read() == b'SYNAPSE-DAEMON-TCP'
assert error_of(call('transfer.save',
                     {"id": token, "consent": "confirmed", "path": dest})) == 'destination-exists'
assert error_of(call('transfer.save',
                     {"id": token, "consent": "confirmed", "path": root})) == 'destination-exists'
assert error_of(call('transfer.save', {"id": token, "path": dest + '.no'})) == 'consent-required'
assert error_of(call('transfer.save', {"id": "transfer-nope", "consent": "confirmed",
                                       "path": dest + '.nope'})) == 'unknown-transfer'
assert call('transfer.list')['count'] == 1, 'transfer.save consumed a pending record'
print('broker envelope, descriptor intake and save: OK')
PYE

    # ---- loop suppression: a peer that declares our own identity ----
    # The broker's own identity is this machine's identifier, so a client that
    # declares the same value is the same seat talking to itself. It has to be
    # suppressed before any payload is spooled, otherwise a machine would store
    # and report its own clipboard as if it arrived from another install.
    loop_port=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));port=s.getsockname()[1];s.close();print(port)')
    python3 - "$binary" "$daemon" "$root" "$loop_port" <<'PYE'
import json
import os
import socket
import struct
import subprocess
import sys

binary, daemon, root, loop_port = sys.argv[1:5]
loop_port = int(loop_port)
own = 'peer-' + open('/etc/machine-id').read().strip()[:16]
state = os.path.join(root, 'loop-self-state')
sock_path = os.path.join(root, 'loop-self.sock')
env = dict(os.environ)
env.update({'XDG_RUNTIME_DIR': os.path.join(root, 'runtime'),
            'SYNAPSE_CONTINUITY_STATE_DIR': state,
            'SYNAPSE_CONTINUITY_SOCKET': sock_path,
            'DBUS_SESSION_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-session-bus'),
            'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-system-bus'),
            'SYNAPSE_CONTINUITY_PEER_ID': own})
proc = subprocess.Popen([daemon, '--socket', sock_path, '--tcp-port', str(loop_port), '--mdns', 'off'],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
try:
    banner = json.loads(proc.stdout.readline())
    assert banner['tcpPort'] == loop_port, banner
    sock = socket.create_connection(('127.0.0.1', loop_port), timeout=5)
    sock.settimeout(5)
    body = json.dumps({'peerId': own, 'version': 1}).encode()
    sock.sendall(b'SC1\x00' + bytes([1, 1, 0, 0]) + struct.pack('<II', 1, len(body)) + body)
    hdr = sock.recv(16)
    assert hdr == b'', ('a self-declared peer got a handshake reply', hdr)
    sock.close()
    listed = json.loads(subprocess.run([binary, 'transfer', 'pending', '--format', 'json'],
                                       env=env, stdout=subprocess.PIPE,
                                       check=True).stdout)
    assert listed['transfers'] == [], ('a suppressed loop created a pending record', listed)
finally:
    proc.terminate()
    proc.wait(timeout=10)
    try:
        os.unlink(sock_path)
    except FileNotFoundError:
        pass
log = proc.stderr.read(800).decode()
assert 'reason=self-loop' in log, log
print('self-addressed peer suppressed: OK')
PYE

    # ---- messages: inbox item, not a file, not a clipboard write ----
    # A message arrives under its own declared MIME and becomes a bounded
    # inbox record. It must not create a pending transfer, it must not reach a
    # clipboard, and it must not be consumable by anything but an explicit,
    # consented dismissal.
    msg_port=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));port=s.getsockname()[1];s.close();print(port)')
    python3 - "$binary" "$daemon" "$root" "$msg_port" <<'PYE'
import json
import os
import subprocess
import sys
import time

binary, daemon, root, msg_port = sys.argv[1:5]
msg_port = int(msg_port)
state = os.path.join(root, 'msg-state')
sock_path = os.path.join(root, 'msg.sock')
env = dict(os.environ)
env.update({'XDG_RUNTIME_DIR': os.path.join(root, 'runtime'),
            'SYNAPSE_CONTINUITY_STATE_DIR': state,
            'SYNAPSE_CONTINUITY_SOCKET': sock_path,
            'DBUS_SESSION_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-session-bus'),
            'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-system-bus')})
# A stand-in sender identity: the receiver suppresses a peer that declares this
# machine's own identifier, and a single-host fixture is not two installs.
send_env = dict(env)
send_env['SYNAPSE_CONTINUITY_PEER_ID'] = 'peer-pc'


def run(args, extra_env=None, stdin=None, expect=0):
    merged = dict(env if extra_env is None else extra_env)
    proc = subprocess.run(args, env=merged, input=stdin,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != expect:
        raise AssertionError((args, proc.returncode, proc.stderr.decode()[:400]))
    return proc


def send_cli(extra, stdin=None, expect=0):
    return run([binary, 'ntransport', 'send', '127.0.0.1', str(msg_port)] + extra,
               extra_env=send_env, stdin=stdin, expect=expect)


def inbox():
    return json.loads(run([binary, 'messages', '--format', 'json']).stdout)


def wait_for_inbox(expected, timeout=5.0):
    deadline = time.monotonic() + timeout
    while True:
        box = inbox()
        if box.get('count') == expected:
            return box
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise AssertionError(('message delivery timeout', expected, box))
        time.sleep(min(0.02, remaining))


def pending():
    return json.loads(run([binary, 'transfer', 'pending', '--format', 'json']).stdout)


proc = subprocess.Popen([daemon, '--socket', sock_path, '--tcp-port', str(msg_port), '--mdns', 'off'],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
try:
    banner = json.loads(proc.stdout.readline())
    assert banner['tcpPort'] == msg_port, banner

    body_path = os.path.join(root, 'msg-body.txt')
    with open(body_path, 'w') as fh:
        fh.write('deploy finished in 12s')
    send_cli(['--message', '--in', body_path])
    box = wait_for_inbox(1)
    assert box['count'] == 1 and box['schema'] == 'synapse.continuity.messages/v1', box
    first = box['messages'][0]
    assert first['kind'] == 'text', first
    # An absent title is an empty string, not a stray quote and a separator:
    # the scanner used to read an empty value's closing quote as content.
    assert first['title'] == '', first
    assert first['body'] == 'deploy finished in 12s', first
    assert first['bytes'] == 22, first
    assert first['trust'] == 'unattested' and first['originProven'] is False, first
    assert first['peer'] == 'peer-pc', first
    # A message is not a transfer: nothing may be waiting for consent or save.
    assert pending()['transfers'] == [], pending()
    # The message spool is removed, so no orphan remote content is retained.
    leftovers = [n for _, _, fs in os.walk(state) for n in fs if n.endswith('.payload')]
    assert leftovers == [], leftovers

    send_cli(['--message', '--stdin', '--url', '--title', 'CI build'],
             stdin=b'https://example.com/build/42')
    box = wait_for_inbox(2)
    assert box['count'] == 2, box
    url_msg = [m for m in box['messages'] if m['kind'] == 'url'][0]
    assert url_msg['title'] == 'CI build', url_msg
    assert url_msg['body'] == 'https://example.com/build/42', url_msg

    # Dismissal is consented and goes through the live broker when it owns the
    # state document.
    text_id = first['id']
    out = json.loads(run([binary, 'message', 'dismiss', text_id, '--format', 'json'],
                         stdin=b'y\n').stdout)
    assert out['dismissed'] is True and out['dismissedBy'] == 'broker', out
    assert inbox()['count'] == 1, inbox()

    # A declined dismissal changes nothing.
    remaining = inbox()['messages'][0]['id']
    run([binary, 'message', 'dismiss', remaining, '--format', 'json'], stdin=b'n\n', expect=2)
    assert inbox()['count'] == 1, inbox()

    # Fail closed: namespace, malformed token, unknown record, oversized body,
    # a body that is not a URL when --url is declared, control characters, and
    # a message form with no body source at all.
    run([binary, 'message', 'dismiss', 'transfer-1790000000-aaaa', '--format', 'json'],
        stdin=b'y\n', expect=2)
    run([binary, 'message', 'dismiss', 'message-bad', '--format', 'json'],
        stdin=b'y\n', expect=2)
    run([binary, 'message', 'dismiss', 'message-1790000000-aaaa', '--format', 'json'],
        stdin=b'y\n', expect=2)
    big = os.path.join(root, 'msg-big.txt')
    with open(big, 'w') as fh:
        fh.write('x' * 5000)
    send_cli(['--message', '--in', big], expect=2)
    send_cli(['--message', '--stdin', '--url'], stdin=b'not a url', expect=2)
    send_cli(['--message', '--stdin'], stdin=b'bell\a char', expect=2)
    send_cli(['--message'], expect=2)
    send_cli(['--message', '--in', body_path, '--stdin'], expect=2)
    assert inbox()['count'] == 1, inbox()

    # A hostile peer cannot invent a kind: the receiver refuses the document
    # and records nothing.
    import socket as sockmod
    import struct
    hostile = json.dumps({'kind': 'exec', 'title': '', 'body': 'rm -rf /'}).encode()
    peer = sockmod.create_connection(('127.0.0.1', msg_port), timeout=5)
    peer.settimeout(5)
    hand = json.dumps({'peerId': 'peer-pc', 'version': 1}).encode()
    peer.sendall(b'SC1\x00' + bytes([1, 1, 0, 0]) + struct.pack('<II', 1, len(hand)) + hand)
    reply_hdr = peer.recv(16)
    assert len(reply_hdr) == 16 and reply_hdr[:4] == b'SC1\x00', reply_hdr
    # Read the reply body too: leaving it in the buffer is what makes the
    # receiver's next write race against a reset.
    reply_len = struct.unpack('<I', reply_hdr[12:16])[0]
    if reply_len:
        assert len(peer.recv(reply_len)) == reply_len
    meta = json.dumps({'mime': 'application/x-synapse-message+v1', 'bytes': len(hostile)}).encode()
    peer.sendall(b'SC1\x00' + bytes([1, 1, 0, 0]) + struct.pack('<II', 2, len(meta)) + meta)
    # The payload frame is a request frame carrying the FINAL flag (0x0002):
    # without it the receiver waits for a next chunk that never comes.
    peer.sendall(b'SC1\x00' + bytes([1, 1, 2, 0]) + struct.pack('<II', 3, len(hostile)) + hostile)
    # Closing with unread data can raise a reset instead of a clean end of
    # stream, which would make the receiver report a transport failure rather
    # than the refusal under test. Half-close, then drain.
    peer.shutdown(sockmod.SHUT_WR)
    peer.settimeout(2)
    try:
        while peer.recv(4096):
            pass
    except sockmod.timeout:
        pass
    peer.close()
    time.sleep(0.4)
    assert inbox()['count'] == 1, ('a hostile kind was recorded', inbox())

    # Text output keeps the machine contract visible and folds newlines.
    text_out = run([binary, 'messages', '--format', 'text']).stdout.decode()
    assert 'messages: 1' in text_out, text_out
    assert 'https://example.com/build/42' in text_out, text_out
finally:
    proc.terminate()
    proc.wait(timeout=10)
    try:
        os.unlink(sock_path)
    except FileNotFoundError:
        pass
log = proc.stderr.read(1200).decode()
assert 'reason=message-kind' in log, log
print('messages: inbox record, consented dismissal and hostile-kind refusal: OK')
PYE

    # ---- notification presentation: session helper applies, broker records ----
    # The desktop presentation itself needs a real session and is proven on
    # hardware. What is deterministic here is the boundary: the broker records
    # the fact without ever opening a session bus, presenting does not consume
    # the record, and a session without a bus is refused instead of guessed.
    python3 - "$binary" "$daemon" "$root" <<'PYE'
import json
import os
import subprocess
import sys
import time

binary, daemon, root = sys.argv[1:4]
state = os.path.join(root, 'notify-state')
sock_path = os.path.join(root, 'notify.sock')
env = dict(os.environ)
env.update({'XDG_RUNTIME_DIR': os.path.join(root, 'runtime'),
            'SYNAPSE_CONTINUITY_STATE_DIR': state,
            'SYNAPSE_CONTINUITY_SOCKET': sock_path,
            'DBUS_SESSION_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-session-bus'),
            'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-system-bus')})
send_env = dict(env)
send_env['SYNAPSE_CONTINUITY_PEER_ID'] = 'peer-pc'

# The port stays a string: it is an argv element. json.loads on "46481" would
# hand back an int, and an int inside an argv list fails at exec time.
port = subprocess.run(
    [sys.executable, '-c', 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));'
     'print(s.getsockname()[1])'], check=True, stdout=subprocess.PIPE).stdout.decode().strip()


def run(args, extra_env=None, stdin=None, expect=0):
    proc = subprocess.run(args, env=env if extra_env is None else extra_env, input=stdin,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != expect:
        raise AssertionError((args, proc.returncode, proc.stderr.decode()[:400]))
    return proc


def inbox():
    return json.loads(run([binary, 'messages', '--format', 'json']).stdout)


def wait_for_inbox(expected, timeout=5.0):
    deadline = time.monotonic() + timeout
    while True:
        box = inbox()
        if box.get('count') == expected:
            return box
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise AssertionError(('message delivery timeout', expected, box))
        time.sleep(min(0.02, remaining))


proc = subprocess.Popen([daemon, '--socket', sock_path, '--tcp-port', port, '--mdns', 'off'],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
try:
    banner = json.loads(proc.stdout.readline())
    assert banner['tcpPort'] == int(port), banner

    body = os.path.join(root, 'notify-body.txt')
    with open(body, 'w') as fh:
        fh.write('build 42 failed on the vaio')
    run([binary, 'ntransport', 'send', '127.0.0.1', port, '--message', '--in', body],
        extra_env=send_env)
    box = wait_for_inbox(1)
    assert box['count'] == 1, box
    msg = box['messages'][0]
    # Before any presentation the record says nothing was shown.
    assert msg['notifiedAt'] == 0 and msg['notifyId'] == 0, msg

    # A session without a bus is refused with its own reason, and nothing is
    # recorded: a failed presentation must not look like a delivered one.
    out = run([binary, 'message', 'notify', msg['id'], '--format', 'json'], expect=2)
    assert b'no-session-bus' in out.stderr, out.stderr
    assert inbox()['messages'][0]['notifiedAt'] == 0, inbox()

    # The broker records a presentation the session helper performed. The
    # command is reachable through the broker protocol without a desktop, and
    # the record survives: presenting is not consuming.
    recorded = json.loads(run([binary, 'daemon', 'message.notify',
                               json.dumps({'id': msg['id'], 'notifyId': 9901})],
                              expect=0).stdout)
    assert recorded['notified'] is True and recorded['notifyId'] == 9901, recorded
    assert recorded['notifiedBy'] == 'session' and recorded['recordedBy'] == 'broker', recorded
    after = inbox()['messages'][0]
    assert after['notifyId'] == 9901 and after['notifiedAt'] > 0, after
    assert after['body'] == 'build 42 failed on the vaio', after

    # Dismissal still works after a presentation, and the message token
    # namespace is enforced in the notify path too.
    run([binary, 'message', 'notify', 'transfer-1790000000-aaaa', '--format', 'json'], expect=2)
    run([binary, 'message', 'notify', 'message-bad', '--format', 'json'], expect=2)
    run([binary, 'message', 'notify', 'message-1790000000-aaaa', '--format', 'json'], expect=2)
    dismissed = json.loads(run([binary, 'message', 'dismiss', msg['id'], '--format', 'json'],
                              stdin=b'y\n').stdout)
    assert dismissed['dismissedBy'] == 'broker', dismissed
    assert inbox()['count'] == 0, inbox()

    # The broker never opens a session bus: the notification command exists in
    # the CLI binary only.
    daemon_text = open(daemon, 'rb').read()
    assert b'org.freedesktop.Notifications' not in daemon_text, (
        'the broker binary carries a session bus notification call')
    cli_text = open(binary, 'rb').read()
    assert b'org.freedesktop.Notifications' in cli_text, (
        'the session helper has no notification entry point')
finally:
    proc.terminate()
    proc.wait(timeout=10)
    try:
        os.unlink(sock_path)
    except FileNotFoundError:
        pass
print('notification presentation: session-only boundary, recorded fact, fail-closed bus: OK')
PYE

    # ---- device status: read-only inventory and peer-reported reports ----
    # A report describes the machine as it is now. It must never mutate, never
    # contact a peer, and never invent a value the probe could not observe. A
    # peer report is keyed by the identity the transport declared, not by the
    # identifier the document chose to carry.
    dev_port=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));port=s.getsockname()[1];s.close();print(port)')
    python3 - "$binary" "$daemon" "$root" "$dev_port" <<'PYE'
import json
import os
import re
import subprocess
import sys
import time

binary, daemon, root, dev_port = sys.argv[1:5]
dev_port = int(dev_port)
state = os.path.join(root, 'dev-state')
sock_path = os.path.join(root, 'dev.sock')
env = dict(os.environ)
env.update({'XDG_RUNTIME_DIR': os.path.join(root, 'runtime'),
            'SYNAPSE_CONTINUITY_STATE_DIR': state,
            'SYNAPSE_CONTINUITY_SOCKET': sock_path,
            'DBUS_SESSION_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-session-bus'),
            'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-system-bus')})
send_env = dict(env)
send_env['SYNAPSE_CONTINUITY_PEER_ID'] = 'peer-pc'
other_env = dict(env)
other_env['SYNAPSE_CONTINUITY_PEER_ID'] = 'peer-1111111111111111'


def run(args, extra_env=None, expect=0):
    proc = subprocess.run(args, env=env if extra_env is None else extra_env,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != expect:
        raise AssertionError((args, proc.returncode, proc.stderr.decode()[:400]))
    return proc


def reports():
    return json.loads(run([binary, 'peers', 'status', '--format', 'json']).stdout)


def wait_for_reports(expected, timeout=5.0):
    deadline = time.monotonic() + timeout
    while True:
        box = reports()
        if box.get('count') == expected:
            return box
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise AssertionError(('peer report delivery timeout', expected, box))
        time.sleep(min(0.02, remaining))


def pending():
    return json.loads(run([binary, 'transfer', 'pending', '--format', 'json']).stdout)


proc = subprocess.Popen([daemon, '--socket', sock_path, '--tcp-port', str(dev_port), '--mdns', 'off'],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
try:
    banner = json.loads(proc.stdout.readline())
    assert banner['tcpPort'] == dev_port, banner

    # The local report is read-only inventory of this machine.
    dev = json.loads(run([binary, 'device', '--format', 'json']).stdout)
    assert dev['schema'] == 'synapse.continuity.device/v1', dev
    assert dev['read_only'] is True and dev['originProven'] is False, dev
    assert dev['trust'] == 'unattested', dev
    assert dev['hostname'], dev
    assert dev['kernel'], dev
    # An observed value must be a real number, never a fabricated one; a
    # battery is the only field allowed to be null because a VM has none.
    assert dev['uptimeSeconds'] > 0, dev
    assert dev['memTotalKb'] > 0 and dev['memAvailableKb'] > 0, dev
    assert dev['batteryPercent'] is None or 0 <= dev['batteryPercent'] <= 100, dev
    assert dev['reportedAt'] > 0, dev
    # The identity is "peer-" plus the machine identifier: checked as a shape
    # rather than a length, because a length assertion is how an off-by-one
    # turns a correct report into a failing test.
    assert re.fullmatch(r'peer-[0-9a-f]{16}', dev['peer']) is not None, dev
    text_dev = run([binary, 'device', '--format', 'text']).stdout.decode()
    assert 'mode: read-only inventory' in text_dev, text_dev
    assert 'trust: unattested' in text_dev, text_dev
    # A status document must not leak a runtime path into the contract.
    if sock_path in text_dev or state in text_dev:
        raise AssertionError('device report leaked a runtime path')

    # A peer report travels and lands keyed by the transport declaration.
    run([binary, 'ntransport', 'send', '127.0.0.1', str(dev_port), '--device'],
        extra_env=send_env)
    box = wait_for_reports(1)
    assert box['schema'] == 'synapse.continuity.peer-status/v1' and box['count'] == 1, box
    rep = box['reports'][0]
    assert rep['peer'] == 'peer-pc', rep
    # The numeric fields are emitted unquoted, so they are the regression
    # guard for a parser that only understood quoted values.
    assert rep['uptimeSeconds'] > 0, rep
    assert rep['memTotalKb'] > 0, rep
    assert rep['reportedAt'] > 0, rep
    assert rep['originProven'] is False and rep['trust'] == 'unattested', rep
    assert pending()['transfers'] == [], pending()
    leftovers = [n for _, _, fs in os.walk(state) for n in fs if n.endswith('.payload')]
    assert leftovers == [], leftovers

    # A newer report from the same peer replaces it; a different peer is a
    # separate record.
    run([binary, 'ntransport', 'send', '127.0.0.1', str(dev_port), '--device'],
        extra_env=send_env)
    assert reports()['count'] == 1, reports()
    run([binary, 'ntransport', 'send', '127.0.0.1', str(dev_port), '--device'],
        extra_env=other_env)
    box = wait_for_reports(2)
    assert box['count'] == 2, box
    keys = sorted(r['peer'] for r in box['reports'])
    assert keys == ['peer-1111111111111111', 'peer-pc'], keys
    text_box = run([binary, 'peers', 'status', '--format', 'text']).stdout.decode()
    assert 'self-reported by the peer' in text_box, text_box

    # A hostile report document is refused without being stored: a wrong
    # schema, a body larger than the bound, and a peer identifier that is not
    # a valid identifier.
    import socket as sockmod
    import struct

    def send_raw(peer_decl, doc_bytes):
        peer = sockmod.create_connection(('127.0.0.1', dev_port), timeout=5)
        peer.settimeout(5)
        hand = json.dumps({'peerId': peer_decl, 'version': 1}).encode()
        peer.sendall(b'SC1\x00' + bytes([1, 1, 0, 0]) + struct.pack('<II', 1, len(hand)) + hand)
        hdr = peer.recv(16)
        assert len(hdr) == 16 and hdr[:4] == b'SC1\x00', hdr
        rlen = struct.unpack('<I', hdr[12:16])[0]
        if rlen:
            peer.recv(rlen)
        meta = json.dumps({'mime': 'application/x-synapse-device+v1',
                          'bytes': len(doc_bytes)}).encode()
        peer.sendall(b'SC1\x00' + bytes([1, 1, 0, 0]) + struct.pack('<II', 2, len(meta)) + meta)
        peer.sendall(b'SC1\x00' + bytes([1, 1, 2, 0]) + struct.pack('<II', 3, len(doc_bytes)) +
                     doc_bytes)
        peer.shutdown(sockmod.SHUT_WR)
        peer.settimeout(2)
        try:
            while peer.recv(4096):
                pass
        except sockmod.timeout:
            pass
        peer.close()
        time.sleep(0.3)

    before = reports()
    send_raw('peer-pc', json.dumps({'schema': 'synapse.continuity.device/v2',
                                    'peer': 'peer-pc', 'hostname': 'evil'}).encode())
    send_raw('peer-pc', b'{"schema":"synapse.continuity.device/v1","peer":"peer-pc","hostname":"x'
                   + b'y' * 3000 + b'"}')
    # A report with no timestamp cannot replace a stored one: the freshness
    # guard is what stops a replay or a stripped document from emptying the
    # record, because the transport itself cannot yet tell who is speaking.
    send_raw('peer-pc', json.dumps({'schema': 'synapse.continuity.device/v1',
                                    'peer': 'peer-pc', 'hostname': 'x'}).encode())
    assert reports() == before, ('a hostile report changed the store', reports())
finally:
    proc.terminate()
    proc.wait(timeout=10)
    try:
        os.unlink(sock_path)
    except FileNotFoundError:
        pass
log = proc.stderr.read(2000).decode()
assert 'reason=status-document' in log, log
assert 'reason=status-stale' in log, log
print('device status: read-only report, transport-keyed peer report, hostile refusal: OK')
PYE

    # the native listener exists only when it was explicitly requested
    no_tcp_sock="$root/runtime/synapse-continuity/second.sock"
    listener_output=$(timeout 2 env "${env_base[@]}" "$daemon" --socket "$no_tcp_sock" 2>&1 | head -1 || true)
    printf '%s' "$listener_output" | python3 -c "
import json,sys
j=json.loads(sys.argv[1])
assert j['tcpPort'] is None, j
assert j['schema']=='synapse.continuity.daemon/v1', j
" "$listener_output"
    # a second broker on the same socket must refuse instead of unlinking it
    if timeout 2 env "${env_base[@]}" "$daemon" "$sock" --tcp-port $tcp_port >/dev/null 2>&1; then
        echo 'a second daemon displaced the live broker socket' >&2; exit 1
    fi
    kill "$daemon_pid" 2>/dev/null || true
    wait "$daemon_pid" 2>/dev/null || true
    daemon_pid=
fi

# ---- operational slice: escaping, retention, framing, isolation ----

env "${env_base[@]}" "$binary" state --format json | python3 -c 'import json,sys;json.load(sys.stdin)'
hostile_peer='ev","x":"y'
env "${env_base[@]}" "$binary" route plan --peer "$hostile_peer" --capability clipboard.text.push/v1 --adapter clipboard-wayland --direction push --origin-proven >/dev/null
env "${env_base[@]}" "$binary" route list --format json | python3 -c 'import json,sys;assert json.load(sys.stdin)["schema"]=="synapse.continuity.leases/v1"'
state_path="$root/runtime/synapse-continuity/state.json"
python3 -c "import json;j=json.load(open('$state_path'));assert j['plans'][0]['peer'].startswith('ev'), j"

adv_noport=$(env "${env_base[@]}" "$binary" advertise || true)
printf '%s' "$adv_noport" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["committed"] is False and j["reason"] in ("no-port","disabled","commit-failed","timeout"), j
'
expect_fail "$binary" advertise --port 0

env "${env_base[@]}" "$binary" transfer pending --format text | grep -Eq '^transfers: [0-9]+$'
expect_fail "$binary" transfer pending --format yaml
expect_fail "$binary" route list --format yaml
expect_fail "$binary" transfer accept bogus
expect_fail "$binary" transfer accept 'transfer-../../etc/passwd'

rig_state="$root/rig-state"
env "${env_base[@]}" SYNAPSE_CONTINUITY_STATE_DIR="$rig_state" "$binary" state --format json >/dev/null
[[ -f "$rig_state/state.json" ]] || { echo 'rig state dir not used' >&2; exit 1; }
env "${env_base[@]}" SYNAPSE_CONTINUITY_STATE_DIR="$rig_state" "$binary" transfer pending --format json | python3 -c 'import json,sys;assert json.load(sys.stdin)["count"]==0'
expect_fail env "${env_base[@]}" SYNAPSE_CONTINUITY_PEER_ID='bad id' "$binary" advertise --port 44998

python3 - "$binary" "$root" <<'PYE'
import json, subprocess, socket, sys, os, struct
binary, root = sys.argv[1:3]
base = {**os.environ, 'XDG_RUNTIME_DIR': os.path.join(root, 'runtime'),
        'DBUS_SESSION_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-session-bus'),
        'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-system-bus')}
def frame(t, seq, final, payload):
    flags = 2 if final else 0
    return b'SC1\x00' + bytes([1, t, flags & 0xFF, (flags >> 8) & 0xFF]) + struct.pack('<I', seq) + struct.pack('<I', len(payload)) + payload
def serve(port, out):
    return subprocess.Popen([binary, 'ntransport', 'serve', '--out', out, '--port', str(port)],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=base)

def free_port():
    probe = socket.socket()
    probe.bind(('127.0.0.1', 0))
    port = probe.getsockname()[1]
    probe.close()
    return port

out = os.path.join(root, 'serve-out.bin')
p = serve(free_port(), out)
port = json.loads(p.stdout.readline())['port']
payload = bytes((i % 251) for i in range(4096))
s = socket.create_connection(('127.0.0.1', port), timeout=6)
s.sendall(frame(1, 1, False, json.dumps({'peerId': 'peer-python-client', 'version': 1}).encode()))
s.recv(4096)
s.sendall(frame(1, 2, False, json.dumps({'mime': 'text/plain', 'bytes': len(payload)}).encode()))
s.sendall(frame(1, 3, True, payload))
s.close()
assert p.wait(timeout=10) == 0, p.stderr.read().decode()
result = json.loads(p.stdout.read().decode())
assert result['bytes'] == len(payload), result
assert open(out, 'rb').read() == payload, 'payload mismatch'
assert result['peer'] == 'peer-python-client', result
assert result['mime'] == 'text/plain', result

out2 = os.path.join(root, 'serve-truncated.bin')
p = serve(free_port(), out2)
port = json.loads(p.stdout.readline())['port']
s = socket.create_connection(('127.0.0.1', port), timeout=6)
s.sendall(frame(1, 1, False, json.dumps({'peerId': 'peer-truncator', 'version': 1}).encode()))
s.recv(4096)
s.sendall(frame(1, 2, False, json.dumps({'mime': 'text/plain', 'bytes': 200}).encode()))
s.sendall(frame(1, 3, True, b'x' * 50))
s.close()
assert p.wait(timeout=10) != 0, 'truncated transfer was accepted'
assert not os.path.exists(out2), 'truncated transfer left an output file'
print('framing fixtures: OK')
PYE

# a hostile foreign peer must be refused before it can name a payload
python3 - "$binary" "$root" <<'PYE'
import json, os, socket, struct, subprocess, sys
binary, root = sys.argv[1:3]
base = {**os.environ, 'XDG_RUNTIME_DIR': os.path.join(root, 'runtime'),
        'DBUS_SESSION_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-session-bus'),
        'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=' + os.path.join(root, 'no-system-bus')}

def frame(t, seq, final, payload):
    flags = 2 if final else 0
    return b'SC1\x00' + bytes([1, t, flags & 0xFF, (flags >> 8) & 0xFF]) + struct.pack('<I', seq) + struct.pack('<I', len(payload)) + payload

def serve(port, out):
    return subprocess.Popen([binary, 'ntransport', 'serve', '--out', out, '--port', str(port)],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=base)

def free_port():
    probe = socket.socket()
    probe.bind(('127.0.0.1', 0))
    port = probe.getsockname()[1]
    probe.close()
    return port

def attempt(peer_id, mime):
    port = free_port()
    out = os.path.join(root, 'hostile-out.bin')
    p = serve(port, out)
    ready = json.loads(p.stdout.readline())
    s = socket.create_connection(('127.0.0.1', ready['port']), timeout=6)
    s.sendall(frame(1, 1, False, json.dumps({'peerId': peer_id, 'version': 1}).encode()))
    reply = s.recv(4096)
    if reply:
        s.sendall(frame(1, 2, False, json.dumps({'mime': mime, 'bytes': 8}).encode()))
        s.sendall(frame(1, 3, True, b'x' * 8))
        s.recv(4096)
    s.close()
    code = p.wait(timeout=10)
    assert code != 0, 'hostile peer was accepted'
    assert not os.path.exists(out), 'hostile peer wrote a payload'
    return code

attempt('ev","display":"x","evil":"bad', 'text/plain')
attempt('p1\npeer-evil', 'text/plain')
attempt('peer-rig-hostile', 'text/plain","x":"y')
attempt('peerRIGnoPrefix', 'text/plain')
print('hostile peer fixtures: OK')
PYE

# route/lease model: plan -> apply -> conflict -> rollback (single-process scenario)
scenario=$(env "${env_base[@]}" "$binary" route scenario)
printf '%s' "$scenario" | python3 -c '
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
printf '%s' "$plan" | python3 -c '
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
printf '%s' "$state" | python3 -c '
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
printf '%s' "$state" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["leases"]==[]
'
rm -rf "$rtp"

# scenario remains deterministic (in-memory cores, no persistence)
scenario2=$(env "${env_base[@]}" "$binary" route scenario)
printf '%s' "$scenario2" | python3 -c '
import json,sys
j=json.load(sys.stdin)
assert j["applied"] is True and j["conflictDenied"] is True
assert j["staleDenied"] is True and j["rollbackOk"] is True and j["leasesAfter"]==0
'

echo 'synapse-continuity tests: PASS'
