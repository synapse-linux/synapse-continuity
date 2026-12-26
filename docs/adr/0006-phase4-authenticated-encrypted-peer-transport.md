<!-- SPDX-License-Identifier: MIT -->
# ADR-0006: Phase 4 Authenticated Encrypted Peer Transport

- **Status:** Accepted
- **Date:** 2026-12-26
- **Updates:** ADR-0005 (`--crypto required` supersedes unattested plaintext for authenticated peer sessions)

## Context

ADR-0005 established an honest `unattested` plaintext LAN boundary for Phase 1–3 framing and spool validation. Multi-node Synapse fleet control and cross-host content transfer require cryptographic peer identity, explicit trust/revocation management, forward-secret authenticated encryption, and tamper-proof provenance labels without mutating system credentials or silently falling back to plaintext.

## Decision

Implement Phase 4A/4B peer identity, trust, and encrypted transport inside the authoritative C17 core (`src/trust.{h,c}`, `src/crypto_channel.{h,c}`, `src/daemon.c`, `src/main.c`):

1. **Per-Node Ed25519 Identity (`0600`):** Persist a local Ed25519 identity keypair in `0600` state storage with deterministic SHA-256 peer fingerprint and symmetric 6-digit Short Authentication String (SAS) derivation (`synapse-continuity identity`, `sas`).
2. **Explicit Atomic Trust & Revocation Store (`0600`):** Peers are trusted only via explicit operator verification (`trust add` / `revoke` / `list`). Conflicting fingerprints for a known peer ID are rejected fail-closed; revoked peers are permanently rejected until re-authorized.
3. **Authenticated Ephemeral Key Exchange & AEAD Framing:** Peer sessions negotiate ephemeral X25519 keys signed by each side's Ed25519 identity key, derive directional session keys via HKDF-SHA256, and protect framed payloads with ChaCha20-Poly1305 AEAD (`synapse-continuityd --crypto required`).
4. **Honest Provenance Propagation:** Only sessions that complete Ed25519+X25519+AEAD verification against a non-revoked trusted peer record propagate `trust: "verified"` and `originProven: true`. Legacy `--crypto off` connections retain ADR-0005 `trust: "unattested"` / `originProven: false` labels and are refused whenever `--crypto required` is active.

## Consequences

- **Positive:** Prevents silent plaintext downgrade, detects peer impersonation and tampering, and enables authenticated multi-node fleet telemetry and Activity Handoff (`handoff-v1`).
- **Negative / Trade-offs:** Requires explicit out-of-band SAS/fingerprint verification before two nodes trust each other; physical multi-host acceptance across LAN/Thunderbolt remains an explicit hardware gate.
