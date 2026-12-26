<!-- SPDX-License-Identifier: MIT -->
# Synapse Continuity

[![License: MIT](https://img.shields.io/badge/license-MIT-blue)](LICENSE)
[![Standard: C17](https://img.shields.io/badge/standard-C17-informational)](Makefile)
[![Status: Alpha](https://img.shields.io/badge/status-0.1.0--alpha.1-orange)](CHANGELOG.md)

First-party C17 Continuity capability broker (`synapse-continuityd`) and CLI
session helper (`synapse-continuity`) for Synapse. Synapse owns the capability
contracts, policy boundaries, and safety invariants; KDE Connect, Deskflow,
restricted built-in macOS SSH/HTTPS, and the native peer transport are
interoperable transport adapters.

> **Security posture (`0.1.0-alpha.1`):** Phase 4A/4B authenticated peer
> cryptography (`Ed25519` identity + `0600` trust/revocation store + ephemeral
> `X25519` + `HKDF-SHA256` + `ChaCha20-Poly1305` AEAD) is available via
> `synapse-continuityd --crypto required`, propagating `trust: "verified"` and
> `originProven: true` only for non-revoked trusted peers. Remote peer
> listening remains **opt-in** (`--tcp-port <n>`). Legacy `--crypto off` mode
> retains the explicit ADR-0005 `trust: "unattested"` / `originProven: false`
> boundary. mDNS discovery (`libsynapse-mdns`) is reachability data and never
> trust, and no external provider state is mutated.

## Key Features

- **Broker-owned policy & IPC** — `synapse-continuityd` authenticates local
  clients over `AF_UNIX` + `SO_PEERCRED`, speaks versioned
  `synapse.continuity.message/v1` frames, and accepts local payloads only as
  write/shrink-sealed `memfd` descriptors (`SCM_RIGHTS`).
- **Retention-verified Wayland clipboard** — binds `ext-data-control-v1`
  (primary) with `wlr-data-control-unstable-v1` as a compatibility adapter;
  `clipboard write` and `transfer accept` succeed only when the compositor
  actually pulls the complete offered payload (`retained: true`,
  `reason: "written"`). Failed descriptor copies report `reason: "send-failed"`
  and unpulled offers report `reason: "not-retained"` without consuming pending
  transfers.
- **Consented spool & save transfers** — inbound TCP transfers spool to
  `0600` files in the user runtime directory and require explicit operator
  consent for `transfer accept` or `transfer save` (`O_CREAT | O_EXCL`, `0600`).
- **Bounded inbox messages & session notifications** — `application/x-synapse-message+v1`
  items (max 4096 B, never read from `argv`) never auto-apply; desktop
  notifications (`message notify`) are presented only by the CLI session helper.
- **Read-only inventory & device status** — probes local providers (`kdeconnect`,
  `deskflow`, `clipboard-wayland`, `macos-builtins`), machine telemetry
  (`device`), and peer status reports (`peers status`) without mutating external
  daemons.
- **Versioned mDNS boundary** — consumes released `libsynapse-mdns` API major 1
  (`_synapse-continuity._tcp`, machine-ID `id=peer-...` TXT records) with no
  private Avahi fallback.
- **Authenticated peer trust & encrypted transport (Phase 4A/4B)** —
  per-node `Ed25519` identity (`0600`), symmetric SAS verification, atomic
  trust/revocation store, ephemeral `X25519` + `HKDF-SHA256` + `ChaCha20-Poly1305`
  AEAD peer channel (`--crypto required`), and Activity Handoff (`handoff`).
- **Cross-platform touch auxiliary display & companion dashboards (TD0–TD2)** —
  portable C17 policy core (`touch-display`), touch-only default with opt-in
  time-bounded input leases, independent power/screen states, thin Linux /
  Windows / macOS adapters (`touch-adapter`), anti-cheat-safe local companion
  dashboards (`touch-dashboard`), and a non-activating Qt6 Touch Surface host
  (`synapse-continuity-touch` via `make gui-all` / `gui/CMakeLists.txt`).
- **Strict baseline portability** — `make isa-check` verifies `x86-64-baseline`
  per artifact on `x86_64`, with `armv8-a` targeted for `aarch64` hosts such as
  NVIDIA DGX Spark.

## Quick Start

### Prerequisites

- C17 toolchain (`gcc` or `clang`), `make`, `pkg-config`, `wayland-scanner`, `python3`
- Released `libsynapse-core` and installed/staged `libsynapse-mdns >= 0.1.0-alpha.1` (API major 1)
- `libwayland-client` and `libsystemd`

### Build and Verify

```bash
make CORE_ROOT=/path/to/staged-libsynapse-core \
     MDNS_ROOT=/path/to/staged-libsynapse-mdns clean all test
make isa-check
build/synapse-continuity --version
```

### Basic Usage

```bash
# Read-only local inventory and capability readiness (text or versioned JSON)
build/synapse-continuity status --format json
build/synapse-continuity providers --format text
build/synapse-continuity clipboard --format json
build/synapse-continuity device --format text

# Start the local broker (no remote TCP listener unless --tcp-port is passed)
build/synapse-continuityd --socket "$XDG_RUNTIME_DIR/synapse-continuity/continuity.sock"
```

## Documentation

- **[User Manual](docs/usermanual/index.adoc)** — operator guide for running
  `synapse-continuityd`, clipboard exchange, consented spool transfers, inbox
  messages, dual-arch builds, and troubleshooting.
- **[Architecture (arc42)](docs/arc42/arc42-template.adoc)** — system context,
  C4 views, building blocks, runtime flows, deployment, quality requirements,
  risks/debt, ADRs (`docs/adr/`), and **Appendices** (indexing
  `docs/architecture.md`, `docs/design-phase1.md`, `docs/json-contracts.md`,
  `docs/mdns-internal.md`, `CHANGELOG.md`, and `AGENTS.md`).

## Contributing

Follow the repository engineering and safety rules in [AGENTS.md](AGENTS.md).
New work targets Git Flow branches from `develop`, must keep deterministic
`en_US` CLI output and versioned `synapse.continuity.*/v1` JSON contracts, and
must pass strict compiler, sanitizer, hostile-environment, and ISA gates.

## License

First-party Synapse Continuity source and documentation are licensed under the
MIT License; see [LICENSE](LICENSE). Third-party libraries and protocol XMLs
retain their respective licenses.
