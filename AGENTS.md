# Synapse Continuity agent contract

- Synapse owns every product capability; KDE Connect, Deskflow, SSH, HTTPS and
  future native protocols are replaceable transport adapters.
- Clipboard-first is sequencing, not product scope. Minimum parity also covers
  files/URLs, Activity Handoff, device status, notifications, media, find/ring
  and exclusive keyboard/pointer sharing.
- Phase 0 is strictly read-only. It may inventory local adapter availability but
  must not pair, connect, start, stop, reload, reconfigure or contact peers.
- Build the authoritative core and CLI in C17 against released
  `libsynapse-core`; never copy the core source into this repository.
- Every command supports useful text and versioned JSON. Unknown schema majors
  fail closed and QML must never parse human text.
- Clipboard payloads must never enter argv, environment variables, logs,
  persistent history or JSON status. Future local IPC passes bounded payloads by
  sealed file descriptor.
- Device names, addresses, MACs, paths and labels are untrusted display data.
  Trust uses opaque IDs and verified transport fingerprints only.
- Only one adapter may automatically own a capability for a peer and direction.
  Missing origin metadata downgrades automatic routing to explicit transfer.
- Mutations require bounded plan/apply, expiry, revision checking, direct argv,
  visible consent and rollback. Phase 0 contains no mutation implementation.
- KDE Connect and Deskflow remain available until a native capability reaches
  equal or better functional and physical acceptance.
- No live interoperability claim is allowed without physical peer testing.
- Pass strict GCC, Clang, ASan/UBSan, analyzer, hostile environment and
  x86-64-baseline gates before packaging.
