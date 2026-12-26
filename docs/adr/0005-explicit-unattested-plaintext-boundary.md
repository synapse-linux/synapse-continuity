<!-- SPDX-License-Identifier: MIT -->
# ADR-0005: Explicit `unattested` Plaintext LAN Boundary Prior to Phase 4 Cryptography

- **Status:** Accepted
- **Date:** 2026-09-23
- **Baseline:** `develop@7b04dba` (`0.1.0-alpha.1`)

## Context

End-to-end validation of framing, chunked transfer, spooling, retention verification, inbox messaging, device status exchange, and mDNS discovery requires an operational cross-host peer loop before Phase 4 pairing, authenticated encryption, fingerprint pinning, and revocation are implemented. Silently opening a LAN listener or presenting unauthenticated peer identities as trusted would misrepresent the security posture and violate Synapse safety invariants.

## Decision

Operate the pre-Phase 4 native peer transport behind an explicit, fail-closed, honestly labeled boundary:

1. **Opt-in Listener Only:** `synapse-continuityd` opens **no** TCP peer listener by default (`tcpPort: null`). A remote surface exists only when the operator explicitly passes `--tcp-port <n>` (which binds the LAN unless `--bind 127.0.0.1` restricts it to loopback).
2. **Mandatory Honesty Labels:** Every remote-origin transfer, inbox message, and peer status report is unconditionally stamped `trust: "unattested"` and `originProven: false` by the transport layer; remote JSON payloads cannot override these fields.
3. **Automatic Trusted Routing Disabled:** `routes/v1` keeps `automaticRouting: false` and `mutationEnabled: false` for unattested peers. Discovery via `libsynapse-mdns` provides transient reachability (`address`, `port`) and is never persisted as identity or treated as trust.
4. **Loop Suppression Without False Origin Claims:** Peer handshakes declaring this machine's own `peer-<machineid>` are refused before spooling (`reason=self-loop`), and discovery filters self-advertisements. This is explicitly documented as identifier-based loop suppression, not cryptographic origin proof. Inbound logs record both `declared-peer` and `observed-source` IP without claiming correlation.

## Consequences

- **Positive:** Enables repeatable multi-host and loopback verification of transport framing, bounds, escaping, and consent mechanics while making the absence of cryptography unmistakable to operators and downstream consumers.
- **Negative / Trade-offs:** No live authenticated interoperability claim is permitted until Phase 4 lands; any peer on the LAN can connect to an opted-in `--tcp-port` and declare an arbitrary peer identifier (bounded to pending spool/inbox/status records, never auto-applied).
