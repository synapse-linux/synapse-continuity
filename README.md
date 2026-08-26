# Synapse Continuity

First-party C17 Continuity capability broker for Synapse. Synapse owns the
feature contracts and safety policy; KDE Connect, Deskflow, built-in macOS
SSH/HTTPS and future native protocols are interoperable transport providers.

This repository currently contains **Phase 0 only**: bounded read-only inventory
and versioned JSON contracts. It does not read clipboard contents, discover
peers, contact devices, change routes or mutate KDE Connect, Deskflow, Bluetooth,
networking or macOS.

```bash
make CORE_ROOT=/path/to/staged-libsynapse-core clean all test
build/synapse-continuity status --format json
build/synapse-continuity providers --format text
build/synapse-continuity capabilities --format json
build/synapse-continuity --version
```

Declared first-party scope is clipboard; safe file/URL transfer; Activity
Handoff; device status; notifications; media control; find/ring; and exclusive
keyboard/pointer sharing. Clipboard is first in the implementation order, not the
entire product.

No live interoperability claim has been made. Physical KDE Connect, Deskflow,
iPhone, Mac and cross-machine tests remain future acceptance gates.

See [`docs/architecture.md`](docs/architecture.md) and
[`docs/json-contracts.md`](docs/json-contracts.md).
