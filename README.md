# Synapse Continuity

First-party C17 Continuity capability broker for Synapse. Synapse owns the
feature contracts and safety policy; KDE Connect, Deskflow, built-in macOS
SSH/HTTPS and future native protocols are interoperable transport providers.

This repository currently contains **Phase 1 (broker skeleton) + Phase 2 clipboard
backend + Phase 3 peer discovery**: bounded read-only inventory, versioned JSON
contracts, the canonical state model, a `synapse-continuityd` broker daemon
(AF_UNIX + SO_PEERCRED + framed IPC), the lease/route plan-apply-rollback model,
canonical-state persistence of leases/routes/plans, a Wayland clipboard backend that
binds `ext-data-control-v1` (primary) with `wlr-data-control-unstable-v1`
(compatibility adapter), clipboard payload read/write over sealed memfds (physical
acceptance passed on a real KWin compositor), native Synapse peer discovery and
advertisement over mDNS/Avahi (first-party cross-device path), read-only KDE Connect
peer discovery over session D-Bus, framed local IPC primitives and hostile/loopback
fixtures. It does not pair or contact devices, or mutate KDE Connect, Deskflow, Bluetooth,
networking or macOS. The only write is its own canonical state file (`mode 0600`)
in the runtime dir; no external state is touched. Local clipboard payload read/write
against the compositor is implemented and physically verified; cross-device
clipboard transfer to a paired peer is not yet implemented.

Build requires `libwayland-client` and `wayland-scanner` (protocol bindings are
generated at build time from the vendored `protocols/*.xml`).

```bash
make CORE_ROOT=/path/to/staged-libsynapse-core clean all test
build/synapse-continuity status --format json
build/synapse-continuity providers --format text
build/synapse-continuity capabilities --format json
build/synapse-continuity state --format json
build/synapse-continuity loopback --format json
build/synapse-continuity daemon status
build/synapse-continuityd [socket-path]
build/synapse-continuity route scenario
build/synapse-continuity peers --format json
build/synapse-continuity advertise
build/synapse-continuity ntransport loopback
build/synapse-continuity ntransport tcploopback
build/synapse-continuity ntransport peerloop
build/synapse-continuity ntransport serve --out <file> [--port <n>]
build/synapse-continuity ntransport send <host> <port> <file>
build/synapse-continuity transfer pending
build/synapse-continuity transfer accept <token>
build/synapse-continuity clipboard --format json
build/synapse-continuity clipboard write --in <file> --mime <mime>
build/synapse-continuity clipboard read --out <file> [--mime <mime>]
build/synapse-continuity clipboard loopback
build/synapse-continuity --self-test
build/synapse-continuity --version
```

Declared first-party scope is clipboard; safe file/URL transfer; Activity
Handoff; device status; notifications; media control; find/ring; and exclusive
keyboard/pointer sharing. Clipboard is first in the implementation order, not the
entire product.

No live interoperability claim has been made. Physical KDE Connect, Deskflow,
iPhone, Mac and cross-machine tests remain future acceptance gates.

See [`docs/architecture.md`](docs/architecture.md),
[`docs/design-phase1.md`](docs/design-phase1.md) and
[`docs/json-contracts.md`](docs/json-contracts.md).
