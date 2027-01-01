<!-- SPDX-License-Identifier: MIT -->
# Synapse Continuity

[![License: MIT](https://img.shields.io/badge/license-MIT-blue)](LICENSE)
[![Standard: C17](https://img.shields.io/badge/standard-C17-informational)](Makefile)
[![Status: Alpha](https://img.shields.io/badge/status-0.1.0--alpha.2-orange)](CHANGELOG.md)

First-party C17 Continuity capability broker (`synapse-continuityd`), CLI
session helper (`synapse-continuity`), 64-locale Qt6 graphical plugin
(`synapse-continuity-touch`), and zero-DLL native Windows 10/11 client
(`synapse-continuity-gui.exe`). Synapse owns the capability contracts, policy
boundaries, and safety invariants; KDE Connect, Deskflow, PipeWire/XDG Portals,
and the native `SYC4` peer transport are interoperable adapters.

> **Security posture (`0.1.0-alpha.2`):** Authenticated `SYC4` peer
> cryptography (`Ed25519` identity + `0600` trust/revocation store + ephemeral
> `X25519` + `HKDF-SHA256` + `ChaCha20-Poly1305` AEAD) with graphical QR/URI
> pairing (`synapse://pair/v1`) and 8 granular per-peer capability grants
> (`M04`) is active via `--crypto required`. On Linux, remote TCP listening
> remains **opt-in** (`--tcp-port <n>`). Legacy `--crypto off` preserves the
> explicit ADR-0005 `trust: "unattested"` / `originProven: false` boundary.
> mDNS discovery (`libsynapse-mdns`) is reachability data and never trust.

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
- **Direct cross-node clipboard & SHA-256 file transfers** — `clipboard send`
  streams the local Wayland selection from a sealed `memfd` directly over the
  peer channel with zero disk temporary files; `file send` carries sanitized
  `fileName` and end-to-end `SHA-256` verification enforced on receipt and
  `transfer save`; `message copy` copies consented inbox items into the local
  Wayland clipboard without deleting them.
- **MPRIS2 media inventory, local control & peer snapshots (`media-control/v1`)** —
  `media players` enumerates session MPRIS2 services with owner-scoped handles;
  `media command` executes capability-verified playback/seek actions (`play`,
  `pause`, `play-pause`, `stop`, `next`, `previous`, `seek-relative`,
  `seek-to`); `media send` and `peers media` exchange bounded media snapshots.
- **Native `libei` & XDG Portal input sharing (`input-sharing/v1`)** —
  `input share` (`InputCapture` portal) and `input receive` (`RemoteDesktop`
  portal + `SO_PEERCRED`-owned broker lease) stream exclusive keyboard and
  pointer events over `SC1` `input/v1` with 500 ms heartbeats and 2 s
  automatic button/key neutralization.
- **TTL-bounded Activity Handoff & opt-in Peer Attention Ring** —
  `handoff send | list | accept | dismiss` manages expiring activity offers
  with strict URI scheme allowlists and no shell execution; `ring arm | disarm | status | send | list | alert`
  provides opt-in, rate-limited node locator alerts.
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
- **Cross-platform touch auxiliary display, desktop Continuity panel & first-party graphical plugin (TD0–TD2, ADR-0007/0008)** —
  portable C17 policy core (`touch-display`), touch-only default with opt-in
  time-bounded input leases, independent power/screen states, thin Linux /
  Windows / macOS adapters (`touch-adapter`), anti-cheat-safe local companion
  dashboards (`touch-dashboard`), and a Qt6 graphical host
  (`synapse-continuity-touch --surface touch|panel` via `make gui-all` /
  `gui/CMakeLists.txt`) conforming to `synapse.graphical-plugin-manifest/v1`
  (`ContinuityPopupContent` for Quick Share / Media / Handoff / Locator Ring and
  `TouchHostWindow` for auxiliary touch screens) with all 64 pinned Synapse
  release locale catalogs (`en_US` + `it_IT` complete, deterministic `en_US`
  fallback, and RTL layout mirroring).
- **Cross-platform `0.1.0-alpha.2` suite (`M02`–`M13`)** — shared C17 dynamic
  capability registry (`capabilities/v2`), reactive zero-fork-idle `snapshot` /
  `watch` IPC (`M03`), graphical `synapse://pair/v1` QR pairing & per-peer
  capability grants (`M04`), 64 KiB streaming large-file & directory transfers
  with `.part` resume (`file-stream/v2`, `M05`), opt-in multi-MIME clipboard
  sync & split-pane multimedia quick picker (`clipboard-sync/v2`, `--surface clipboard`, `M06`),
  cross-platform Application Activity Handoff v2 & C17 SDK (`activity-handoff/v2`, `M07`),
  2D monitor topology & emergency local return (`input-topology/v2`, `M08`),
  zero-DLL native Windows 10/11 Fluent client with System Tray, Explorer
  right-click, `synapse://` URI handler, `ms-settings:` deep links, and media
  transport (`M09`), plus optional Synapse ecosystem discovery and consent-gated
  local AI staging (`agent`, `SYN-05`, `M13`).
- **Strict baseline portability** — `make isa-check` verifies `x86-64-baseline`
  per artifact on `x86_64`, with `armv8-a` targeted for `aarch64` hosts such as
  NVIDIA DGX Spark.

## Quick Start

### Prerequisites

- C17 toolchain (`gcc` or `clang`), `make`, `pkg-config`, `wayland-scanner`, `python3`
- Released `libsynapse-core` and installed/staged `libsynapse-mdns >= 0.1.0-alpha.1` (API major 1)
- `libwayland-client`, `libsystemd`, `libei-1.0`, `json-c`, and OpenSSL `libcrypto` (plus `libeis-1.0` and `dbus-run-session` for test suites)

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
  `docs/mdns-internal.md`, `docs/input-sharing-protocol.md`,
  `docs/touch-display-adapters.md`, `docs/touch-display-hardware-checklist.md`,
  `CHANGELOG.md`, and `AGENTS.md`).

## Contributing

Follow the repository engineering and safety rules in [AGENTS.md](AGENTS.md).
New work targets Git Flow branches from `develop`, must keep deterministic
`en_US` CLI output and versioned `synapse.continuity.*/v1` JSON contracts, and
must pass strict compiler, sanitizer, hostile-environment, and ISA gates.

## License

First-party Synapse Continuity source and documentation are licensed under the
MIT License; see [LICENSE](LICENSE). Third-party libraries and protocol XMLs
retain their respective licenses.
