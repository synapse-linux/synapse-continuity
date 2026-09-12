# Synapse Continuity agent contract

- Synapse owns every product capability; KDE Connect, Deskflow, SSH, HTTPS and
  future native protocols are replaceable transport adapters.
- Clipboard-first is sequencing, not product scope. Minimum parity also covers
  files/URLs, Activity Handoff, device status, notifications, media, find/ring
  and exclusive keyboard/pointer sharing.
- Phase 0 is strictly read-only. It may inventory local adapter availability but
  must not pair, connect, start, stop, reload, reconfigure or contact peers.
- Phase 1 adds the broker skeleton: canonical state, the `synapse-continuityd`
  daemon (AF_UNIX + SO_PEERCRED + framed IPC), IPC primitives and
  loopback/hostile fixtures. The only write is its own canonical state file
  (`mode 0600`, revisioned, atomic) in the runtime dir; it must never mutate
  external providers, read clipboard content or discover peers.
- Build the authoritative core and CLI in C17 against released
  `libsynapse-core`; never copy the core source into this repository.
- Every command supports useful text and versioned JSON. Unknown schema majors
  fail closed and QML must never parse human text.
- Clipboard payloads must never enter argv, environment variables, logs,
  persistent history or JSON status. Local IPC passes bounded payloads by sealed
  file descriptor (`memfd`, `F_SEAL_WRITE`).
- The local Wayland clipboard backend is `ext-data-control-v1` primary with
  `wlr-data-control-unstable-v1` as a compatibility adapter; only one adapter may
  auto-own the clipboard capability for a peer and direction.
- The clipboard backend scaffold binds the data-control manager and reports
  readiness only; it must not read or write clipboard payloads until live
  read/write passes physical acceptance. Dispatch is bounded and non-blocking so
  a missing or non-compositor socket fails closed without hanging.
- Peer discovery (Phase 3) probes the session D-Bus `org.kde.kdeconnect` daemon
  read-only (`devices` paired list + `deviceNames` map) and derives stable opaque
  Synapse peer IDs from transport device IDs; transport device IDs and names are
  untrusted display data. Discovery must not pair, mutate or contact devices;
  it fails closed to `disabled` when no session bus or KDE Connect is present.
- Leases, routes and plans persist in the canonical state file
  (`synapse.continuity.state/v1`, mode 0600). `route plan/apply/rollback` load the
  state, mutate, and save atomically; plans carry an expiry and apply rejects
  expired, stale-revision and conflicting plans. The `route scenario` fixture is
  deterministic and never touches the state file.
- The `peers` command syncs discovery into the canonical state `peers` array
  (opaque id + display name only, no verified fingerprint) and saves it; a
  missing session bus leaves the state peers empty.
- Clipboard payload read/write (`clipboard write/read`) transfers data over
  `ext-data-control-v1` using sealed memfds: the payload is never placed in
  argv, env, logs or JSON output, only in a sealed memfd and (for read) the
  user-chosen destination file. A missing compositor fails closed without
  hanging.
- Physical acceptance passed on a real compositor (KWin, `ext-data-control-v1`
  name 16): a local write->read round-trip returned the identical payload
  (MATCH). The registry scan flushes the bind so globals arrive without a
  blocking roundtrip; the write serves its source for a bounded window; the
  read dispatches continuously and receives on the current selection, so it
  survives the desktop clipboard manager re-grabbing the selection.
- Native Synapse peer discovery + advertisement over mDNS/Avahi (first-party
  cross-device path): `peers` now also browses `_synapse-continuity._tcp` via
  libavahi-client and resolves native Synapse peers (adapter `native-synapse`,
  opaque peer id from hostname FNV-1a), alongside KDE Connect peers; `advertise`
  publishes `_synapse-continuity._tcp` for a bounded window so this host is a
  discoverable native peer. Discovery is read-only; hostile env (no system bus)
  fails closed to `disabled`. Verified live: this host advertises and discovers
  itself as one deduplicated native peer, synced into canonical state. Native
  Synapse peer transport framing + sealed-FD payload loopback (`ntransport
  loopback`) deterministically exercises a framed payload exchange sealed into a
  memfd on the receiver, without a live peer. The TCP transport loopback
  (`ntransport tcploopback`) runs the same exchange over a real localhost TCP
  socket (bind/connect/accept), exercising the physical transport path. The peer
  transport loopback (`ntransport peerloop`) runs a TCP server accept + client
  connect + bounded handshake (exchange opaque peer ids) + payload receive into a
  sealed memfd, verifying content. `ntransport serve` binds a LAN-reachable TCP
  listener (0.0.0.0, optional `--port`) and writes a received payload to a file;
  `ntransport send` connects to a peer and sends a payload from a file. Both use
  bounded timeouts (connect/accept/recv/send, 5s IO + 10s accept) and fail closed.
  The daemon (`synapse-continuityd`) runs a persistent native TCP peer listener
  (optional `--tcp-port`), advertises the port via mDNS continuously (avahi
  handle kept alive), and stores a received peer payload as a pending transfer in
  canonical state (mode 0600) — it never auto-applies. `transfer pending` lists
  pending transfers; `transfer accept <token>` applies one to the clipboard after
  visible consent (y/N) and removes it from state.
  Cross-device transfer to a peer still requires pairing (no paired KDE Connect
  device yet).
- Device names, addresses, MACs, paths and labels are untrusted display data.
  Trust uses opaque IDs and verified transport fingerprints only.
- Only one adapter may automatically own a capability for a peer and direction.
  Missing origin metadata downgrades automatic routing to explicit transfer.
- The lease/route model is in-memory until peer discovery and canonical-state
  persistence land: `route plan/apply/rollback` and the deterministic
  `route scenario` fixture enforce exclusive leases, revision checks and
  conflict/stale denial without touching external providers.
- Mutations require bounded plan/apply, expiry, revision checking, direct argv,
  visible consent and rollback. Phase 0 contains no mutation implementation.
- KDE Connect and Deskflow remain available until a native capability reaches
  equal or better functional and physical acceptance.
- No live interoperability claim is allowed without physical peer testing.
- Pass strict GCC, Clang, ASan/UBSan, analyzer, hostile environment and
  x86-64-baseline gates before packaging.
