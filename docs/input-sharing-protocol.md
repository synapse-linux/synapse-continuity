<!-- SPDX-License-Identifier: MIT -->
# Input-sharing event wire format (development contract)

This document describes the bounded development wire protocol and current
input-sharing integration. The receiver CLI, broker arming/status/stop commands,
native-listener session dispatch, source-side InputCapture/EIS-to-network CLI,
and heartbeat loop are wired locally. Cross-device session acceptance,
compositor integration, and physical input acceptance are not yet qualified. OPEN/READY records define the
control exchange for one already-connected TCP stream; they do not authenticate
peers or make a network request a source of local consent. The codec does not
grant authority. A receiver is armed only after a local command and visible
desktop-portal approval, verifies session fields, and injects only through the
portal-provided EIS descriptor.

## Native TCP capability handshake

Before the input records, the already-connected native TCP stream exchanges the
existing SC1 request/response envelope at sequence 1. The JSON document has
`peerId`, `version`, and `capability: "input/v1"`; the response echoes the
capability and declares the other peer ID. Each endpoint compares the
untrusted declared ID with its locally selected peer. A mismatch or missing
capability is refused; there is no fallback to file transfer or another
capability. This comparison is correlation only and does not authenticate the
peer. The implementation is in
`continuity_native_input_handshake_client()` and
`continuity_native_input_handshake_server()`. It parses exactly the bounded
three-field schema (rejecting duplicate/unknown fields) and gives each handshake
frame one absolute two-second deadline. The default native receive API still
refuses unarmed input requests. The daemon uses the bounded listener-dispatch
API only while a local receiver is armed and the portal EIS sink is ready. It
consumes the already-read first request, runs strict handshake validation,
accepts OPEN only against the local peer/lease selection, then retains the TCP
stream in its event loop. Successful dispatch is distinguished from
file-transfer completion; all other capability-bearing requests remain
fail-closed.

## Framing

Input records use the existing 16-byte `SC1\0` frame header and version 1.
The header `type` is `CONTINUITY_MSG_EVENT` (3), descriptor flags are zero, and
the 32-bit little-endian frame sequence is nonzero and strictly increasing for
the session. Sequence wrap is not allowed; the sender must stop before wrapping.
The frame payload is at most 34 bytes. The total encoded frame is at most 50
bytes. A record has no descriptor and does not contain a peer address, wall-clock
time, device name, or machine identity.

The payload starts with one byte of record kind, followed by the 16-byte,
nonzero, opaque session freshness tag:

| Kind | Value | Remaining payload |
|---|---:|---|
| heartbeat | 1 | none |
| input event | 2 | one event-kind byte and its fixed-size value |
| stop | 3 | none |
| open | 4 | requested lease duration as `u32` milliseconds |
| ready | 5 | accepted lease duration as `u32` milliseconds |

A source sends OPEN with sequence 1 only after its local capture portal is
ready. The receiver must not create a portal prompt because of an incoming
OPEN: it accepts only while explicitly armed by a local command, after local
RemoteDesktop portal consent and EIS-sink readiness. It accepts the OPEN only
when the requested duration exactly matches its locally chosen duration, starts
the lease, then replies READY with the same session tag and duration. The source
sends no input until READY is received and matched. OPEN and READY each use
sequence 1 in their direction; source heartbeat, input, and stop frames start at
sequence 2 and strictly increase without wrap. The sequence is used by the
lease layer for replay/order checks; liveness uses a local monotonic clock.

The session tag is generated from the system random source and the lease
duration is cleartext; neither is an authentication or consent credential.
Failure to arm, obtain consent, match the lease, or reach EIS readiness must
close the connection without accepting input.

`src/input_session.{h,c}` implements sender and receiver helpers for an
already-connected native TCP stream. The source helper requires caller-reported
capture readiness and local consent, generates a nonzero freshness tag, sends
OPEN, and refuses capture records until a matching READY arrives. The
`input share` CLI owns InputCapture portal and EIS state, sends normalized
capture events only after READY, and schedules heartbeats every 500 ms while
idle. The receiver helper requires a
ready EIS sink and caller-reported local consent before accepting OPEN. Its
caller supplies the locally selected peer ID and the untrusted ID declared by
the native transport handshake; equality is only correlation, not
authentication. The receiver accepts only an exact local lease-duration match,
sends READY only after lease start, applies input through the portal-authorized
sink, and neutralizes on stop, disconnect, malformed or stalled frames,
heartbeat timeout, or expiry. One absolute monotonic deadline covers an entire
frame, preventing a partial frame sender from resetting the read timeout byte
by byte. The helpers borrow network FDs and sinks; the daemon now owns the
receiver portal sink, native-listener dispatch, and session poll loop.

## Local receiver activation

`input receive --peer <id> [--lease-ms 1000..300000]` asks the local desktop
portal for a non-persistent keyboard/pointer session and waits for its visible
approval. Only after approval does the CLI pass the EIS descriptor to the local
broker with `input.receive.arm`. The broker requires an explicit TCP listener,
a valid selected peer ID, and a lease in the bounded range. The `portal-approved`
IPC field is a local control marker, not a credential; a remote peer cannot arm
the receiver or trigger a portal prompt. `input.receive.status` reports armed,
ready, active, selected peer, and lease state; `input.receive.stop` disarms and
neutralizes locally. A successful session consumes that one arming: STOP,
lease expiry, malformed input, transport loss, portal failure, or daemon
shutdown closes the stream and disarms the sink. The CLI retains the portal
session while armed and exits when the broker disarms or the user interrupts.
The broker binds the one-shot arming to the local IPC caller PID obtained via
`SO_PEERCRED`; status includes an `owned` view for the caller, and only that
process may stop the arming. A stale CLI therefore cannot adopt or revoke a
later process's receiver operation. This PID is a local lifecycle guard only,
not a credential, peer identity or trust signal; the same-UID IPC and consent
marker remain local control data, not proof of portal descriptor provenance.

The receiver polls portal/EIS lifecycle changes before processing network input
from the same poll cycle. These command and loopback fixtures establish local
control-flow behavior only; they do not establish real compositor consent,
remote end-to-end acceptance, or physical keyboard/pointer behavior.

## Local source activation

`input share --peer <id> --edge <left|right|top|bottom> [--lease-ms
1000..300000]` requires a currently discoverable, addressable peer and an
explicit local InputCapture session. The source opens the portal with
non-persistent scope, transfers its one-time EIS descriptor only to the local
capture reader, and waits until the portal is active and the selected
keyboard/pointer devices are ready. When the portal provides an `activation_id`,
every active EIS device's `START_EMULATING` sequence must match it before the
source proceeds; a mismatch fails closed. Only then does it connect to the peer's
advertised native service, perform the `input/v1` handshake, send OPEN, and wait
for READY. It never sends input before the selected peer accepts the exact local
lease. The peer ID remains untrusted correlation data, not authentication.

During the active session, the source poll loop services portal and EIS events,
checks the native socket for closure or unexpected traffic, stops the session
on local deactivation/failure, and schedules idle heartbeats every 500 ms. A
local signal, portal deactivation, EIS stop, lease expiry, transport loss, or
shutdown ends forwarding and attempts STOP before closing local capture. This
is development control flow only; no cross-device or physical input acceptance
has been demonstrated. The JSON output event schema is
`synapse.continuity.input-share/v1` (`ready` and `ended` events).

## Input event values

All multi-byte integer values are little-endian. Doubles are IEEE-754 binary64
little-endian. Booleans are canonical bytes `0` or `1`. The following event-kind
values match the internal normalized event enum:

| Event kind | Value | Encoded value | Bounds |
|---|---:|---|---|
| relative pointer motion | 0 | `dx`, `dy` as two doubles | finite, each magnitude at most 4096, not both zero |
| keyboard key | 1 | Linux key code `u32`, pressed `u8` | code 1 through `KEY_MAX`; pressed 0 or 1 |
| pointer button | 2 | Linux button code `u32`, pressed `u8` | `BTN_MISC` through `KEY_MAX`; pressed 0 or 1 |
| continuous scroll | 3 | `dx`, `dy` as two doubles | finite, each magnitude at most 4096, not both zero |
| discrete scroll | 4 | `dx`, `dy` as two signed `i32` | each in [-4096, 4096], not both zero |
| scroll stop | 5 | axis bitmask `u8` | bit 0 is x, bit 1 is y; at least one set; other bits zero |
| scroll cancel | 6 | axis bitmask `u8` | same as scroll stop |

Unknown kinds, trailing bytes, truncated values, noncanonical booleans, invalid
axis bits, zero session IDs, zero sequences, non-finite values, and out-of-range
events are rejected before a message is returned to the caller. Key/button
press-release pairing is validated by the EIS sink, not by this stateless codec.
The legacy blocking socket helpers handle interrupted and partial I/O but have
no deadline and are for bounded fixtures only. Production session paths use the
absolute-deadline helpers, which bound the entire frame operation.

## Capture mapping

A normalized InputCapture/libei `STARTED` event is local lifecycle state and
produces no wire record. After capture readiness, OPEN uses sequence 1. An
`INPUT` event maps to kind 2 and a strictly increasing source sequence beginning
at 2; `STOPPED` maps to kind 3 so the receiver can revoke the lease and
neutralize held controls. The per-device EIS emulation sequence and event
timestamp are not copied onto the wire. The source helper sends no input before
a matching READY; the `input share` CLI stops capture if readiness is refused
or the TCP stream ends, and sends heartbeats every 500 ms while idle to stay
below the 2-second receiver liveness limit.

## Security and operational boundary

The codec is a serialization boundary only. A valid record proves neither peer
identity nor trust, reachability, session ownership, portal approval, nor input
readiness. Cleartext LAN traffic remains untrusted. The authorized development
flow requires explicit local consent and a bounded lease; expiry, disconnect,
portal deactivation, local revoke, and shutdown must neutralize held controls.
No input event may be injected by bypassing the portal-issued EIS file
descriptor. The codec does not implement or imply a public/stable wire release.
