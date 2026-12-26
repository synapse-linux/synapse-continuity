<!-- SPDX-License-Identifier: MIT -->
# ADR-0001: Broker/Daemon Split with `AF_UNIX`, `SO_PEERCRED`, and Sealed `memfd` Payloads

- **Status:** Accepted
- **Date:** 2026-09-24
- **Baseline:** `develop@7b04dba` (`0.1.0-alpha.1`)

## Context

Synapse Continuity handles untrusted remote peer payloads, persistent canonical state (`state.json`), and local desktop session operations (Wayland clipboard, desktop notifications). Letting arbitrary short-lived CLI processes mutate shared state concurrently, pass payload bytes through `argv`/environment variables, or ask a daemon to open arbitrary filesystem paths creates privilege, race, and data-leak risks (`/proc/<pid>/cmdline`, shell history, TOCTOU file swaps).

## Decision

Split the runtime into two C17 executables with strict ownership boundaries:

1. **`synapse-continuityd` (Policy Broker):** Owns the canonical state file (`mode 0600`, atomic temp-and-rename, monotonic `revision`), the `0600` inbound transfer spool, and a single `AF_UNIX` stream socket (`mode 0700`, refusing to displace a live listener). Every accepted local connection is authenticated via `SO_PEERCRED` (`credential.uid == getuid()`).
2. **`synapse-continuity` (CLI & Session Helper):** Performs interactive `[y/N]` consent prompts and user-bus desktop notifications (`src/notify.c`, compiled **only** into the CLI so the broker never opens a session notification bus). When a broker is live, capability mutations (`transfer.accept`, `transfer.save`, `message.dismiss`, `message.notify`, `clipboard.write --via-broker`) dispatch to the broker; a live broker refusal is final.
3. **Framed Versioned IPC + Sealed `memfd` Handoff:** Requests use 16-byte little-endian `SC1\0` v1 framing carrying `synapse.continuity.message/v1` JSON. Payload bytes never appear in `argv`, environment variables, logs, or JSON. Local payload intake attaches one descriptor via `SCM_RIGHTS` paired with frame flag `0x0001`; `continuity_validate_payload_fd()` accepts only a regular `memfd` sealed with `F_SEAL_WRITE | F_SEAL_SHRINK` between 1 byte and `8 MiB` (`CONTINUITY_NATIVE_MAX_TRANSFER`). Flag/descriptor mismatches close the connection without response.

## Consequences

- **Positive:** Prevents payload leakage into process command lines or logs, eliminates client-chosen path reads by the broker, enforces single-writer ownership over state and spool files, and isolates desktop notification delivery at link time.
- **Negative / Trade-offs:** Adds local socket framing and `memfd` copy overhead for `--via-broker` writes; direct fallback paths remain in the CLI only for broker-absent sessions.
