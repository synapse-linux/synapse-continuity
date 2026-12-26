<!-- SPDX-License-Identifier: MIT -->
# ADR-0003: Compositor-Retention-Verified Wayland Clipboard and Explicit Spool/Consent Transfers

- **Status:** Accepted
- **Date:** 2026-09-24
- **Baseline:** `develop@7b04dba` (`0.1.0-alpha.1`)

## Context

On Wayland, clipboard selections live only while the offering client stays alive unless a compositor or clipboard manager actively pulls the offered bytes. Reporting success merely because `set_selection` was sent silently loses payloads on seats without a clipboard manager or when a text-oriented clipboard manager refuses binary MIME types (`application/octet-stream`). In addition, automatically applying inbound remote payloads to the local seat before pairing or user approval creates an unsafe remote-write vector.

## Decision

1. **Primary + Compatibility Wayland Protocols:** Build client bindings at compile time from `protocols/ext-data-control-v1.xml` (primary Synapse-owned path) and `protocols/wlr-data-control-unstable-v1.xml` (compatibility adapter for toolkits/compositors). Only one adapter may automatically own the clipboard capability for a peer and direction; both use bounded non-blocking dispatch and reclaim all Wayland offer/registry/seat proxies explicitly.
2. **Retention as the Acceptance Criterion:** `clipboard write` and `transfer accept` succeed **only** when the compositor actually pulls the offered sealed `memfd` within the bounded serving window (`retained: true`, `reason: "written"`). An unpulled offer exits non-zero (`retained: false`, `reason: "not-retained"`).
3. **Never Auto-Apply Remote Transfers:** Inbound TCP transfers (other than bounded `application/x-synapse-message+v1` inbox items and `application/x-synapse-device+v1` status reports) are spooled to `mode 0600` files and recorded as pending in `state.json`.
   - `transfer accept <token>` requires interactive `[y/N]` consent and broker-verified compositor retention before removing the record and unlinking the spool; on any refusal, both record and spool survive intact.
   - `transfer save <token> --out <file>` provides the honest destination for binary or headless payloads, copying with `O_CREAT | O_EXCL` (`mode 0600`), refusing existing targets, removing partial writes on error, and preserving the pending record.

## Consequences

- **Positive:** Eliminates silent clipboard data loss, guarantees binary transfers have a safe disk destination on text-only seats, and ensures unattested remote bytes never mutate the seat without operator consent.
- **Negative / Trade-offs:** Clipboard writes block for up to the bounded serving window when no clipboard manager pulls the offer, and every remote payload requires explicit operator confirmation until Phase 4 pairing/policy lands.
