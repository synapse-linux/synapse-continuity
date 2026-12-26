# Synapse Continuity — Phase 1 broker design

Status: **historical Phase 1 design draft; partially superseded by later implementation**

Parent: [`docs/architecture.md`](architecture.md)

> This document preserves the original Phase 1 design and acceptance boundary.
> Later work implemented native TCP transport, broker-owned descriptor intake
> (`SCM_RIGHTS`), persistent advertisement, consent-gated transfers, messages,
> device status and notifications. Some statements below (including that native
> transport or descriptor passing is not implemented) describe the earlier
> design state and are not current implementation evidence. Use `README.md`,
> `CHANGELOG.md`, `docs/architecture.md`, current source and tests for the
> maintained state. Pairing, authenticated trust/revocation, Activity Handoff,
> media, find/ring and input sharing remain incomplete; the capability roadmap
> audit is at `.work/capability-roadmap-audit-20261018.md`.

Implementation status (commit `HEAD`): `state`, `loopback`, `--self-test`, `daemon`,
`route`, `clipboard`, `peers` CLI commands are implemented in C17 against
`libsynapse-core`, `libsystemd` and `libwayland-client`; the canonical state model,
framed IPC primitives, sealed `memfd`, the `synapse-continuityd` broker daemon, the
lease/route plan-apply-rollback model, the Wayland clipboard backend scaffold and
read-only KDE Connect peer discovery are in `src/state.c`, `src/ipc.c`,
`src/loopback.c`, `src/daemon.c`, `src/route.c`, `src/clipboard.c`, `src/discovery.c`
and `src/client.c`; hostile fixtures are in `tests/run.sh`. Protocol bindings are
generated at build time from `protocols/*.xml` via `wayland-scanner`. The daemon
authenticates AF_UNIX clients via SO_PEERCRED uid and dispatches framed requests
over the socket. Discovery derives stable opaque peer IDs from KDE Connect transport
device IDs and reports `discoveryEnabled`/`reason`; it fails closed to `disabled`
without a session bus. Leases, routes and plans persist in the canonical state file
(`synapse.continuity.state/v1`, mode 0600); `route plan/apply/rollback` load, mutate
and save atomically across processes, plans carry an expiry, and apply rejects
expired, stale-revision and conflicting plans. The `peers` command syncs KDE Connect
discovery into the state `peers` array (opaque id + display name only, no verified
fingerprint). Clipboard payload read/write (`clipboard write/read`) transfers data
over `ext-data-control-v1` via sealed memfds — payloads never in argv/env/logs/JSON —
and fails closed without a compositor; `clipboard loopback` deterministically tests
the sealed-memfd payload path. - Physical acceptance passed on a real compositor (KWin + ext-data-control-v1):
  a local write->read round-trip returned the identical payload (MATCH), with
  the read surviving the desktop clipboard manager re-grabbing the selection.
- Native Synapse peer discovery + advertisement over mDNS/Avahi (first-party
  cross-device path): `peers` browses `_synapse-continuity._tcp` via libavahi-client
  and resolves native peers (opaque id from hostname) alongside KDE Connect;
  `advertise` publishes the service for a bounded window. Verified live: this host
  advertises and discovers itself as one deduplicated native peer, synced into
  canonical state. Hostile env (no system bus) fails closed to `disabled`.
- Native Synapse peer transport framing + sealed-FD payload loopback
  (`ntransport loopback`): deterministic in-process socketpair exchange of a
  framed payload sealed into a memfd on the receiver, content verified. This
  exercises the native peer transport payload path without a live peer.
  `ntransport tcploopback` runs the same exchange over a real localhost TCP
  socket (bind/connect/accept), exercising the physical transport path.
  `ntransport peerloop` runs a TCP server accept + client connect + bounded
  handshake (exchange opaque peer ids) + payload receive into a sealed memfd,
  verifying content.
`ntransport serve`/`send` exercise the real cross-host path: `serve` binds a
LAN-reachable TCP listener (0.0.0.0, optional `--port`) and writes a received
payload to a file; `send` connects to a peer and sends a payload from a file.
All network operations are bounded (5s IO, 10s accept) and fail closed.
The daemon runs a persistent native TCP peer listener (optional `--tcp-port`),
advertises the port via mDNS continuously (avahi handle kept alive), and stores a
received peer payload as a pending transfer in canonical state (mode 0600) — it
never auto-applies.
`transfer pending` lists pending transfers; `transfer accept <token>` applies one
to the clipboard after visible consent (y/N) and removes it from state.
Cross-device clipboard transfer to a paired peer and external-provider
mutation remain deferred pending pairing.

## Native Synapse peer transport (first-party cross-device path)

The correct cross-device path for Synapse peers (e.g. this PC and the MacBook,
both running Synapse) is the **native Synapse-to-Synapse continuity transport**,
not KDE Connect. KDE Connect is an optional interop adapter for non-Synapse
peers only. The native transport is not yet implemented (the architecture lists
it as "future native Synapse"); it must be designed and built before a
PC<->MacBook physical test. KDE Connect pairing is the wrong path for a
Synapse-to-Synapse test.

## 1. Process boundary

`synapse-continuityd` is the policy broker. The CLI (`synapse-continuity`) is a
thin inbound adapter that speaks the same application boundary as the daemon.

```text
CLI (C17)  --versioned JSON over direct argv / read-only status-->  user
CLI (C17)  --AF_UNIX framed, SO_PEERCRED, FD passing-->  synapse-continuityd
synapse-continuityd --policy broker-->
   +-- adapter-kdeconnect   -> session D-Bus -> kdeconnectd
   +-- adapter-deskflow     -> systemd D-Bus / config health -> deskflow-core
   +-- adapter-macos-ssh    -> restricted built-in ssh/pbcopy/pbpaste
   +-- adapter-https        -> authenticated one-shot browser transfer
   +-- clipboard-wayland    -> ext-data-control-v1 primary, wlr-data-control-v1 adapter
```

## 2. IPC framing

Transport: `AF_UNIX` stream, `SOCK_STREAM`, listener socket in the runtime dir
(`mode 0700`, owner only). Authentication: `SO_PEERCRED` on every accept; the
daemon trusts only the CLI binary's uid/gid and the invoking session.

Message framing (length-prefixed, little-endian):

```text
magic   : 4 bytes   "SC1\0"
version : u8        frame version = 1
type    : u8        request | response | event
flags   : u16       bit0 = has_fd, bit1 = final
seq     : u32       request sequence id (echoed on response)
length  : u32       length of payload bytes (0..16 MiB)
payload : length bytes (one or more JSON objects)
```

Rules:

- Unknown magic or version fails closed (connection rejected).
- A frame carries JSON only. The daemon IPC does not pass descriptors:
  `SCM_RIGHTS` is not implemented, and adding it is a separate authorized
  change with its own tests. Payload bytes never appear in argv, env, logs,
  JSON status or history.
- A captured remote payload is a bounded sealed `memfd`
  (`MFD_ALLOW_SEALING`, `F_SEAL_WRITE`) while it is being offered to the
  compositor, and a `0600` file while it waits for consent. Any protocol
  violation revokes the exchange and fails closed.
- Requests are idempotent where possible; a duplicate `seq` with identical
  revision is a no-op.

## 3. State model

### Peer

Stable opaque Synapse identifier (random 128-bit, base64url) plus explicitly
linked transport identities. Names, IPs, MACs and paths are display-only and
never establish identity. Two transport records merge into one physical peer
only after human confirmation of both fingerprints.

### Capability

Versioned values (from architecture):

```text
clipboard.text.push/v1   clipboard.text.pull/v1   files.send/v1
input.pointer/v1         input.keyboard/v1        notifications.receive/v1
battery.observe/v1       audio.airpods-handoff/v1
```

Each capability declares `requires`, `provides` and `conflicts`.

### Lease

One adapter may automatically own a capability for one peer and direction.
Leases are exclusive and versioned. A lease record:

```text
peerId, capabilityId, direction (push|pull), adapterId, originProof, revision
```

### Route

A resolved ownership decision: peer + capability + direction + adapter.
Automatic routing requires an origin-proven lease. Missing origin metadata
downgrades to manual/one-shot instead of guessing.

## 4. Canonical state

State is a single canonical document, versioned and atomically rewritten:

- stored as JSON in the runtime dir, `mode 0600`, owner only;
- every write is canonical (stable key order), atomic (temp + rename),
  revision checked (`revision` counter increments per accepted change);
- readers reject any document whose `schema` major differs from the running
  schema; unknown majors fail closed.

Document shape (draft `synapse.continuity.state/v1`):

```json
{
  "schema": "synapse.continuity.state/v1",
  "revision": 0,
  "peers": [],
  "leases": [],
  "routes": [],
  "adapters": [],
  "mutationEnabled": false
}
```

## 5. JSON schemas (drafts)

All begin with `synapse.continuity.*/v1`; unknown major versions fail closed.
QML consumes JSON only and never parses human text.

### `synapse.continuity.status/v1`

```json
{
  "schema": "synapse.continuity.status/v1",
  "version": "0.1.0-alpha.1",
  "mode": "inventory-only",
  "mutationEnabled": false,
  "summary": { "providers": 4, "ready": 1, "capabilities": 8 },
  "providers": [ ... ]
}
```

### `synapse.continuity.providers/v1`

Each provider: `id`, `inventorySupported`, `installed`, `ready`, `state`
(`available`|`installed`|`unavailable`|`not-configured`), `reason` (fixed
metadata-only code).

### `synapse.continuity.capabilities/v1`

Declares the bounded first-party capability IDs and maturity. Phase 1 marks only
`device-status/v1` as `inventory-only`; transfer/control capabilities remain
`planned`.

### `synapse.continuity.peers/v1`

Phase 1: `discoveryEnabled: false`, reason `phase-1-no-discovery`, empty `peers`.

### `synapse.continuity.routes/v1`

Phase 1: `automaticRouting: false`, revision zero, empty `routes`. A route
schema is published only together with a reviewed plan/apply contract.

## 6. Plan/apply + rollback (draft, Phase 2+)

Mutations require a bounded plan then an explicit apply. A plan:

```text
schema synapse.continuity.plan/v1
  id          : random plan id
  source      : opaque peer id
  target      : opaque peer id
  capability  : capability id
  adapter     : adapter id
  mimeClass   : fixed class (text|image|file|url|none)
  byteCount   : bounded count
  expiry      : monotonic deadline
  ownership   : lease change (acquire|release|transfer)
  rollback    : revert steps
```

Clipboard contents never appear in a plan. Apply requires `--apply <plan-id>
--revision <n>`; a stale revision fails closed. Rollback restores the prior
canonical state.

## 7. Loop and conflict prevention

- One automatic route lease per peer, capability and direction.
- Never route an event back through its recorded origin adapter.
- Random event IDs and bounded hop count for Synapse-aware transports.
- In-memory, process-keyed HMAC of MIME plus bytes for short-term duplicate
  suppression; raw SHA-256 digests are not persisted (short text is
  dictionary-guessable).
- Do not rewrite the local clipboard when MIME and bytes are already identical.
- Bounded echo window; an explicit user send always creates a new event.
- If origin cannot be proven, downgrade to manual outbound instead of guessing.
- A route conflict fails closed and is visible in `status`.

## 8. Clipboard backend (Phase 2)

- `ext-data-control-v1` is the primary Synapse-owned backend.
- `wlr-data-control-unstable-v1` is a compatibility adapter (GTK/GDK toolkits,
  e.g. LocalSend's pasteboard plugin).
- Both exposed by the Synapse Hyprland fork (`ProtocolManager.cpp`:
  `PROTO::dataWlr` v2, `PROTO::extDataDevice` v1).
- Only one adapter may auto-own the clipboard capability for a peer and
  direction; ext and wlr never auto-write the same clipboard in parallel.
- Compare content, not MIME lists (the Deskflow MIME-polling bug).

## 9. Hostile fixtures and loopback

Phase 1 must pass without KDE Connect, Deskflow or a network peer:

- loopback adapter: a simulated peer that exercises send/pull/pause and loop
  suppression end-to-end;
- hostile fixtures: bounded PATH, foreign Wayland socket (`../../foreign.sock`),
  oversized frames, unknown schema majors, invalid UTF-8, secret MIME, NUL data,
  duplicate `seq`, stale revisions, restart and disconnect.

## 10. Acceptance gates (Phase 1)

- No echo storm with KDE Connect and Deskflow present simultaneously.
- Same text copied repeatedly remains a valid explicit action.
- Secrets, invalid UTF-8, NUL data, oversized payloads and unknown MIME fail
  closed.
- Restart, disconnect, stale revision and duplicate-peer tests pass.
- No SSID, address, MAC, path, label or clipboard content enters logs.
- Deskflow input remains usable when Synapse clipboard routing is disabled.
- KDE Connect native behavior remains usable when Synapse is stopped.

## Deferred (explicitly out of Phase 1)

- live clipboard payload access;
- peer discovery, trust and pairing;
- clipboard/file payload handling;
- daemon lifecycle, packaging, signing and OS composition.
