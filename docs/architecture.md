# Architecture

## Ownership

Synapse Continuity implements product capabilities independently of transports.
A feature is complete only when its local backend, CLI, JSON contract,
validation, consent, routing, failure semantics and loopback tests pass without a
third-party daemon.

Transport adapters map those semantics onto existing ecosystems:

- KDE Connect through its session D-Bus interfaces;
- Deskflow for portal/libei desktop input and optional native clipboard routes;
- restricted built-in macOS SSH `pbcopy`/`pbpaste` or explicit HTTPS/Safari;
- future native Synapse and specialized adapters.

For Synapse-to-Synapse peers (e.g. this PC and the MacBook, both running
Synapse), the correct cross-device path is the **native Synapse continuity
transport**, not KDE Connect. KDE Connect remains an optional interop adapter
for non-Synapse peers. The native transport is future work and must be
implemented before a PC<->MacBook physical test.

## Capability suite

The minimum useful suite is:

1. clipboard;
2. safe file and URL transfer;
3. registered Activity Handoff;
4. peer inventory, reachability, battery and provider health;
5. notifications;
6. media control;
7. find, ping and ring;
8. exclusive keyboard and pointer sharing.

Phone camera, AirPods ownership, supported calls/SMS, hotspot and second-screen
work are later isolated adapters. Native proprietary Apple protocols are not
claimed without verified interoperability.

## Process boundary

The `synapse-continuityd` broker uses authenticated framed Unix IPC with
`SO_PEERCRED`. The daemon IPC carries identifiers, counts and short
diagnostics only: payload bytes never appear in argv, environment variables,
logs, status JSON or persistent history, and they never cross the daemon
socket. A captured remote payload is stored as a `0600` file and handed to the
compositor as a sealed `memfd` by the tool that applies it. Passing a payload
descriptor over the daemon socket would require `SCM_RIGHTS`; that is not
implemented and is not implied by the current framing.

Every peer identity is opaque and transport fingerprints are linked only by
explicit confirmation. One adapter may automatically own a capability for one
peer and direction. Missing origin metadata disables automatic fan-out instead
of guessing.

## Clipboard backend protocol

The local Wayland clipboard backend is a first-party capability, not a third-party
transport. Its protocol choice is split between core and adapter:

- `ext-data-control-v1` is the **primary Synapse-owned backend**. The feature
  semantics (contracts, policy, loop control, MIME/size limits, secret denial)
  and the ext path must pass without any other protocol present.
- `wlr-data-control-unstable-v1` is a **compatibility adapter**. GTK and most
  toolkits (e.g. LocalSend's pasteboard plugin) still read/write clipboard through
  `wlr-data-control` via GDK, so wlr must remain available for real interop but
  never becomes a core path.

Both protocols are exposed by the Synapse Hyprland fork (`ProtocolManager.cpp`:
`PROTO::dataWlr` v2 and `PROTO::extDataDevice` v1). Only one adapter may
automatically own the clipboard capability for a peer and direction; ext and wlr
must not both auto-write the same clipboard. wlr engages only as a compatibility
fallback, never in parallel automatic routing.

## Inventory baseline and the current operational loop

The read-only inventory baseline (still the shape of `status`, `providers` and
`capabilities`) covers:

- executable presence for KDE Connect and Deskflow;
- ownership of the KDE Connect session D-Bus name;
- active state of known Deskflow user units through systemd D-Bus;
- presence of the current user's bounded Wayland socket;
- declaration that the macOS built-in adapter is not configured or implemented.

Inventory itself never invokes a provider executable or starts a unit. Beyond
that baseline the current tree implements an operational loop with explicit
surfaces:

- the clipboard adapter connects to the session socket and reads or writes
  payload bytes through a sealed `memfd`; a write is reported successful only
  when the compositor actually pulled the payload;
- native peer discovery and advertisement over mDNS/Avahi, keyed on the machine
  identifier carried in the TXT record;
- an opt-in broker peer listener (`--tcp-port`, loopback by default) that
  captures a declared MIME and exact byte count into a `0600` payload file and
  requires explicit consent before applying it;
- canonical state persistence (`0600`, revisioned, escaping, bounded parse).

Still absent by design: pairing, authenticated crypto, peer trust, revocation
and loop prevention. Remote-origin payloads are reported `trust: "unattested"`
and `originProven: false`, so no live interoperability claim is made. No KDE
Connect, Deskflow, Bluetooth, networking or macOS state is mutated.
