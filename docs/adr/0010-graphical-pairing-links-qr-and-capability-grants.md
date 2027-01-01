<!-- SPDX-License-Identifier: MIT -->
# ADR-0010: Graphical Pairing Links/QR and Per-Peer Capability Grants

- **Status:** Accepted
- **Date:** 2026-12-30

## Context

Pairing required copying a peer ID and a 64-character hex key between machines,
usually through a terminal. Once paired, a peer could use every capability; the
only finer controls were the input receiver lease and the ring arm window.

## Decision

1. **Pairing link (`synapse.continuity.pair-invite/v1`).**
   `trust invite [--host H] [--port P] [--label L] [--qr svg|utf8|none]` emits
   `synapse://pair/v1?p=<peerId>&k=<base64url Ed25519 key>&f=<sha256 prefix>[&h=][&t=][&l=]`,
   at most 154 bytes. `trust accept-uri --uri <link>` validates the scheme, every
   parameter, the key encoding and the fingerprint prefix, refuses unknown
   parameters and self-pairing, adds the peer, stores the endpoint (portable) and
   prints the SAS that both screens must show. The link carries only public data.
2. **QR rendering without new dependencies.** `src/pairing_grants.c` contains a
   small ISO/IEC 18004 byte-mode encoder (versions 5-L and 7-L, mask 0) used by the
   CLI (SVG/UTF-8), the Qt bridge (SVG data URI) and the Win32 client (GDI). Its
   output is checked module-for-module against the system `libqrencode` in
   `tests/pairing-grants.c`; `libqrencode` is a test oracle only and is never
   linked into shipped binaries.
3. **Capability grants (`synapse.continuity.capability-grants/v1`).** Per peer and
   scope: `files`, `clipboard`, `clipboard-sync`, `handoff`, `input`, `media`,
   `ring`, `ai-agent`. Pairing installs defaults (first five on; `clipboard-sync`,
   `input`, `ai-agent` off). `grants set --peer --scope --allow|--deny [--ttl]`
   records explicit, optionally time-bounded decisions; `trust revoke` and
   `grants revoke` deny every scope immediately. Store: `capability-grants.json`,
   mode 0600, atomic replace; a corrupt store fails closed.
4. **Enforcement in both receivers before anything is stored.** The incoming MIME
   maps to a scope (device status needs none). The portable receiver refuses
   before acknowledging, and the sender reports the refusal code (for example
   `capability-denied-by-user`). The Linux daemon refuses before spooling and
   emits `synapse.continuity.peer-receive-denied/v1`. The armed input receiver
   keeps its own local lease as consent; an explicit denial or revocation of
   `input` still wins.

## Consequences

- Two devices can be paired from the GUI on Linux (Qt) and Windows (Win32) by
  showing/scanning or copying/pasting one link and comparing the code.
- Not yet covered: camera scanning inside the desktop clients (the QR targets the
  future mobile companion and any QR reader), grant enforcement on the native
  Linux legacy plaintext path beyond declared identity, and per-scope GUI
  controls in the Win32 client.
