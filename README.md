<!-- SPDX-License-Identifier: MIT -->
# Synapse Continuity

First-party C17 Continuity capability broker for Synapse. Synapse owns the
feature contracts and safety policy; KDE Connect, Deskflow, built-in macOS
SSH/HTTPS and future native protocols are interoperable transport providers.

The current tree implements an operational peer loop with honest reporting:
bounded read-only inventory, versioned JSON contracts, the canonical state
model (`mode 0600`), a `synapse-continuityd` broker (AF_UNIX + `SO_PEERCRED` +
framed IPC), the lease/route plan-apply-rollback model, a Wayland clipboard
backend that binds `ext-data-control-v1` with `wlr-data-control-unstable-v1`
as a compatibility adapter, payload read/write over sealed `memfd`s, native
Synapse peer discovery and advertisement over mDNS/Avahi, and hostile/loopback
fixtures.

What is deliberately not claimed: pairing, authenticated crypto, peer trust and
revocation are not implemented, so no live interoperability claim is made. A
peer that declares this machine's own identity is suppressed (`reason=self-loop`),
and discovery drops a service advertised by this machine; that is loop
suppression by identifier, not authenticated origin. A remote peer surface exists only when it is explicitly
requested (`synapse-continuityd --tcp-port <n>`); that explicit listener binds
the LAN unless `--bind 127.0.0.1` is supplied. Every remote-origin payload is
reported as `trust: "unattested"` with
`originProven: false`. The only write is its own canonical state file; no
external state is touched.

## Build and portability gate

Build requires released `libsynapse-core` and the installed/staged
`libsynapse-mdns` SDK (`synapse-mdns >= 0.1.0-alpha.1`, API/ABI major 1),
`libwayland-client`, `wayland-scanner`, `libsystemd` and `pkg-config`. Running
the test suite additionally requires `dbus-run-session` from `dbus`; the MPRIS
fixture uses a private bus and never queries the user's real player session.
Avahi client/common are the mDNS library's runtime dependencies, not
Continuity source dependencies. Protocol bindings are generated from
`protocols/*.xml`.

`make isa-check` asserts that the final binaries declare
`x86-64-baseline` in their `.note.x86-64.iso.level` section. The requirement
comes from the linked C runtime and distribution libraries, not from compiler
flags alone, so it is verified per artifact: an artifact built on a rolling
distribution host can demand `v2/v3/v4` and be refused at load time on a
lower-ISA target with `CPU ISA level is lower than required`. Build the
artifacts for lower-ISA targets on the target image (or in a neutral
container); `isa-check` is the gate that says so.

```bash
make CORE_ROOT=/path/to/staged-libsynapse-core \
  MDNS_ROOT=/path/to/staged-libsynapse-mdns clean all test
make isa-check            # per-artifact ISA baseline gate
build/synapse-continuity --version
```

## Commands

`--format text|json` applies to every subcommand; an unknown format value is a
usage error.

```bash
build/synapse-continuity status --format json
build/synapse-continuity providers --format text
build/synapse-continuity media players --format json
build/synapse-continuity capabilities --format json
build/synapse-continuity peers --format json
build/synapse-continuity state --format json
build/synapse-continuity loopback --format json
build/synapse-continuity route <plan|apply|rollback|list|scenario>
build/synapse-continuity clipboard --format json
build/synapse-continuity clipboard write --in <file> --mime <mime> [--via-broker]
build/synapse-continuity clipboard read --out <file> [--mime <mime>]
build/synapse-continuity clipboard loopback
build/synapse-continuity advertise [--port <n>]      # refuses port 0
build/synapse-continuity ntransport <loopback|tcploopback|peerloop>
build/synapse-continuity ntransport serve --out <file> [--port <n>]
build/synapse-continuity ntransport send <host> <port> <file> [--mime <mime>]
build/synapse-continuity ntransport send --peer <id> --file <path> [--mime <mime>]
build/synapse-continuity transfer pending [--format text|json]
build/synapse-continuity transfer accept <token>
build/synapse-continuity transfer save <token> --out <file>
build/synapse-continuity daemon <command>
build/synapse-continuityd --socket <path> [--tcp-port <n>] [--bind 127.0.0.1] [--mdns on|off]
```

`media players` is a read-only snapshot of local MPRIS sessions through the
user session bus. It does not call player-control methods, persist media state,
contact peers or change the readiness claim for the broader `media-control/v1`
capability.

Retention is the acceptance criterion for a payload write. `clipboard write`
succeeds only when the compositor actually pulled the payload
(`retained: true`, `reason: "written"`); an offer nobody pulled is a failed
command (`reason: "not-retained"`), not a success. `transfer accept` keeps the
pending payload, its record and its `0600` file when the compositor does not
retain it, so a rejected transfer is never silently consumed.

When the broker is running, `transfer accept` and `transfer save` are applied
by the broker (`appliedBy: "broker"`, `savedBy: "broker"`), because the broker
owns the state document and the payload spool; a refusal by a live broker is
final and the client does not apply the payload itself. `--via-broker` hands a
clipboard payload to the broker as a sealed descriptor instead of opening the
compositor from the client. A text seat does not retain `application/octet-stream`,
so `transfer save` is the honest destination for a binary payload: it copies
with `O_EXCL` and mode `0600`, refuses an existing destination, and does not
consume the pending record.

`message notify <token>` shows an inbox item through the desktop session bus.
It is done by the session helper and never by the broker, it is never automatic,
and it does not consume the record.

`device` reports this machine as read-only inventory (platform, kernel,
uptime, memory, battery where one exists) and `peers status` shows the status
documents peers chose to share. A value that could not be observed is reported
as absent, never as a placeholder, and a peer report is keyed by the identity
the transport declared rather than the identifier the document carries.

`messages` lists the local inbox and `message dismiss <token>` removes one
record after showing its body and asking for consent. A message arrives under
`application/x-synapse-message+v1` with a body bounded at 4096 bytes; it is
never applied to the clipboard, never executed and never opened, and its body
is never taken from argv.

`peers/v1` reports the resolved dial target (`address`, `port`) alongside the
identity, so `--peer` can dial a machine by identifier instead of by host and
port. The address is reachability data: it is never identity and it is never
persisted, because an address follows DHCP while the identifier does not.

Avahi mechanics live in the independent **libsynapse-mdns** source repository
and its [versioned library boundary](docs/mdns-internal.md), not a copied
Continuity module. Continuity owns its service type, TXT identity, peer filtering
and CLI contracts. The SDK is required explicitly and runtime API-major mismatch
is refused before state/socket creation. No source/provider fallback, new daemon,
package deployment or implemented AI consumer is implied. Normal tests never
publish on the LAN.

Peer identity is the machine identifier, carried in the mDNS TXT record as
`id=peer-<machineid>` and answered in the handshake. A hostname is display
data only. For reproducible rigs, `SYNAPSE_CONTINUITY_PEER_ID` overrides the
derived identity; state and socket paths can be isolated with
`SYNAPSE_CONTINUITY_STATE_DIR` and `SYNAPSE_CONTINUITY_SOCKET`.

## Retained constraints

- Payload bytes never appear in argv, environment variables, logs or JSON.
- Local payload handoff uses a sealed `memfd` (`F_SEAL_WRITE`).
- Peer payloads arrive over an explicit transport with a declared MIME and
  exact byte count; a truncated or oversized stream fails closed.
- Untrusted peer strings are JSON-escaped on output and bounded on input.
- The broker owns exactly one socket at its path and refuses to displace a
  live one.
- No KDE Connect, Deskflow, Bluetooth, networking or macOS state is mutated.

Declared first-party scope is clipboard; safe file/URL transfer; Activity
Handoff; device status; notifications; media control; find/ring; and exclusive
keyboard/pointer sharing. Clipboard is first in the implementation order, not
the entire product.

Physical acceptance evidence (multi-host rig, seat-level retention, hostile
peers, ISA gate) is recorded under `.work/` per run and is not part of the
source claim until a release gate reviews it.

See [`docs/architecture.md`](docs/architecture.md),
[`docs/design-phase1.md`](docs/design-phase1.md) and
[`docs/json-contracts.md`](docs/json-contracts.md).
