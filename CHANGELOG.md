# Changelog

## 0.1.0-alpha.1 — unreleased

- Establish independent MIT C17 project.
- Add read-only Phase 0 provider inventory for KDE Connect, Deskflow, the local
  Wayland session socket and the planned macOS built-in adapter.
- Add text and `synapse.continuity.*/v1` JSON output for status, providers,
  capabilities, peers and routes.
- Declare the full first-party capability suite while keeping every transfer,
  peer-discovery and mutation path disabled.
- Add deterministic hostile-environment CLI tests.
- Add native Synapse peer transport: TCP server/client with bounded handshake
  (opaque peer ids), sealed-memfd payload receive, bounded timeouts (5s IO,
  10s accept) and fail-closed semantics. `ntransport serve`/`send` exercise the
  real cross-host path on the LAN.
- Add daemon native TCP peer listener + mDNS port advertisement + pending
  transfer storage (mode 0600) with consent-gated `transfer accept` (never
  auto-applies).
- Make the daemon mDNS advertisement persistent (avahi handle kept alive) so the
  peer service stays discoverable beyond the startup window.
- Add Phase 1 broker skeleton: canonical state model (`synapse.continuity.state/v1`,
  revisioned, atomic, mode 0600), framed local IPC primitives (AF_UNIX
  `SC1\0` framing, sealed `memfd`), loopback adapter with loop suppression and
  secret/oversized denial, and a `--self-test` gate.
- Add the `synapse-continuityd` broker daemon: AF_UNIX listener (mode 0700),
  SO_PEERCRED uid authentication, framed request/response dispatch over the
  socket, and a `daemon <command>` client subcommand. Unknown commands fail
  closed with an error frame.
- Add the lease/route model: exclusive leases per peer/capability/direction,
  plan-apply-rollback with revision checking, conflict and stale-revision
  denial, and a deterministic `route scenario` fixture. Interactive route
  commands stay in-memory until peer discovery and canonical-state persistence.
- Add the Wayland clipboard backend scaffold: bindings generated at build time
  from vendored `protocols/ext-data-control-v1.xml` (primary) and
  `protocols/wlr-data-control-unstable-v1.xml` (compatibility adapter); the
  `clipboard` command reports backend readiness with a bounded, non-blocking
  dispatch (no compositor fails closed without hanging). Live payload read/write
  remains deferred pending physical acceptance.
- Add Phase 3 KDE Connect peer discovery: the `peers` command probes the session
  D-Bus `org.kde.kdeconnect` daemon (`devices` paired list + `deviceNames` map),
  derives stable opaque Synapse peer IDs from transport device IDs, and reports
  `synapse.continuity.peers/v1` with `discoveryEnabled` + `reason`. No session
  bus or KDE Connect unavailable fails closed to `disabled`. Discovery is
  read-only; pairing, mutation and live payload transfer remain deferred.
- Persist leases, routes and plans in the canonical state file
  (`synapse.continuity.state/v1`): `route plan/apply/rollback` now load-or-init
  the state, mutate, and save atomically (mode 0600), so leases and plans
  survive across separate CLI processes. Plans carry an expiry (`expiresAt`, TTL
  300s); apply rejects expired, stale-revision and conflicting plans. The
  deterministic `route scenario` fixture still uses the in-memory cores and
  never touches the state file. State schema now carries `peers`, `leases`,
  `plans` and `routes` arrays.
- Sync KDE Connect peer discovery into the canonical state: the `peers` command
  (CLI and daemon) discovers paired devices read-only, then merges the opaque
  peer records into the state file (`peers` array) and saves it (mode 0600).
  Peer records carry the opaque Synapse id and display name only; no verified
  fingerprint is claimed. A missing session bus leaves the state peers empty.
- Implement clipboard payload read/write over `ext-data-control-v1`: `clipboard
  write --in <file> --mime <mime>` loads the payload into a sealed memfd
  (`memfd`, F_SEAL_WRITE|F_SEAL_SHRINK), creates a data source, offers the MIME
  and sets the selection; `clipboard read --out <file>` receives the selection
  into a sealed memfd and writes it to the user file. Payloads never appear in
  argv, env, logs or JSON output (only the destination file and metadata). A
  missing compositor fails closed (`no-compositor`) without hanging.
  `clipboard loopback` deterministically exercises the sealed-memfd payload
  path (seal, copy round-trip, content check) without a compositor.
- Physical acceptance on a real compositor (KWin + ext-data-control-v1): the
  registry scan now flushes the registry bind (`wl_display_flush`) so globals
  arrive without a blocking roundtrip, and the write serves the source for a
  bounded 5s window (it must stay alive to answer `send` requests). The read
  dispatches continuously and receives on the current selection, so it survives
  the desktop clipboard manager re-grabbing the selection. Verified round-trip:
  write `SYNAPSE-CLIP-TEST-42` -> read returns the same 20 bytes (MATCH).
- Record the clipboard backend protocol split: `ext-data-control-v1` primary,
  `wlr-data-control-unstable-v1` as compatibility adapter.

No physical interoperability testing or deployment is included in this version.
