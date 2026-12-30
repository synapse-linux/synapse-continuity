<!-- SPDX-License-Identifier: MIT -->
# ADR-0009: Shared Dynamic Capability Registry and Reactive Snapshot/Watch IPC

- **Status:** Accepted
- **Date:** 2026-12-30

## Context

Capabilities were reported as a static list of eight `partial` entries
(`synapse.continuity.capabilities/v1`) and every graphical refresh spawned 15
synchronous CLI processes (360 processes per minute at the 2.5 s timer). The
Linux and portable engines each carried their own notion of "what works", and the
GUIs could not tell "implemented" from "usable right now with this peer".

## Decision

1. **One C17 evaluator (`src/capability_registry.{h,c}`)** linked by both the
   native Linux engine and the portable engine. It evaluates all 24 tracked
   capabilities (`CONT-01`..`CONT-19`, `SYN-01`..`SYN-05`) from a platform probe and
   reports, per capability: `implemented`, `compiled`, `locallyAvailable`,
   `remoteSupported`, `userAuthorized`, `sessionActive`, `testQualified`,
   `releaseQualified`, `temporarilyUnavailable` and a machine-readable
   `unavailableReason`. Release qualification stays a separate, manually
   maintained field and is never inferred from a passing build.
2. **Backward compatibility.** Bare `capabilities` keeps the `v1` contract;
   `capabilities registry|--v2 [--peer <id>]` serves
   `synapse.continuity.capabilities/v2`.
3. **Aggregated snapshot.** `snapshot` (`synapse.continuity.snapshot/v1`) runs the
   existing read-only handlers in-process and returns every section the GUI needs
   (identity, device, trust, transfers, handoffs, ring, media, dashboards,
   capability registry) in one process.
4. **Persistent watch.** `watch [--interval-ms N]` streams NDJSON: an initial
   snapshot, then a new snapshot only when the private state files change
   (coalesced), plus `synapse.continuity.watch-heartbeat/v1`. GUIs track
   `snapshotAgeMs`, `snapshotStale` and `watchConnected`; a backend failure after
   a valid load keeps the last good state and marks it stale instead of blanking
   the surface. Selections, drafts and pending confirmations live in the bridge and
   are never reset by a pushed snapshot.

## Consequences

- Measured on the Z13 (`tests/benchmark-gui-reactivity.py`): 15 → 1 process per
  refresh (35.0 → 5.5 ms Linux, 19.3 → 4.0 ms portable), 360 → 0 processes per
  minute while idle with `watch`, 183 ms change-to-push latency.
- The registry is the single source for GUI, CLI and diagnostics; the public site
  dataset remains separately curated for qualification states.
- `watch` currently detects change by hashing a fixed list of private state
  files; a daemon-pushed event bus remains possible later without changing the
  wire format seen by GUIs.
