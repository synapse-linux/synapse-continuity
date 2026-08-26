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

The planned `synapse-continuityd` broker uses authenticated framed Unix IPC with
`SO_PEERCRED`. Payloads will be passed as bounded sealed file descriptors and
will never appear in argv, environment variables, logs, status JSON or persistent
history. Presentation QML consumes JSON only.

Every peer identity is opaque and transport fingerprints are linked only by
explicit confirmation. One adapter may automatically own a capability for one
peer and direction. Missing origin metadata disables automatic fan-out instead
of guessing.

## Phase 0

The current executable performs local read-only inventory only:

- executable presence for KDE Connect and Deskflow;
- ownership of the KDE Connect session D-Bus name;
- active state of known Deskflow user units through systemd D-Bus;
- presence of the current user's bounded Wayland socket;
- declaration that the macOS built-in adapter is not configured or implemented.

It never invokes provider executables, starts units, opens the Wayland socket,
reads clipboard data, discovers peers or contacts the network.
