<!-- SPDX-License-Identifier: MIT -->
# ADR-0002: Versioned `libsynapse-mdns` API-Major-1 Dependency Without Private Avahi Fallback

- **Status:** Accepted
- **Date:** 2026-09-29
- **Baseline:** `develop@7b04dba` (`0.1.0-alpha.1`)

## Context

Native peer discovery and continuous advertisement over `_synapse-continuity._tcp` originally embedded Avahi client/entry-group mechanics inside the Continuity source tree. Keeping Avahi plumbing inside Continuity duplicated generic DNS-SD browse/publish/retry logic, tangled Continuity peer identity policy with transport mechanics, and risked inconsistent failure behavior across Synapse components.

## Decision

Consume the independent, owner-authorized **`libsynapse-mdns`** C17 SDK (`pkg-config` requirement `synapse-mdns >= 0.1.0-alpha.1`, header `<synapse/mdns.h>`, SONAME `libsynapse-mdns.so.1`, versioned symbols `SYNAPSE_MDNS_1.0`) as a mandatory dependency:

1. **Strict Compile-Time & Startup Gates:** `src/continuity_internal.h` asserts `_Static_assert(SYNAPSE_MDNS_API_MAJOR == 1U, ...)`. Both `synapse-continuity` and `synapse-continuityd` call `synapse_mdns_api_major()` at the start of `main()` and refuse startup (exit code `2`) on mismatch **before** creating state files, binding sockets, or announcing readiness.
2. **No Private Fallback:** `Makefile` (`check-mdns`) fails the build explicitly when the SDK is absent or outdated; no sibling source copy or direct `libavahi-client` link remains in Continuity. Avahi is strictly a runtime dependency of `libsynapse-mdns`.
3. **Clear Policy Split:** `libsynapse-mdns` owns Avahi browse/publish loops, complete protocol-bounded TXT retention, and bounded (3-second spaced) collision/client recovery. Continuity (`src/ndiscovery.c`, `src/nadvertise.c`) retains service type `_synapse-continuity._tcp`, TXT schema (`synapse=1`, `id=peer-<machineid>`, `version=1`), self-loop filtering, IPv4 preference over IPv6, transient address/port projection, and KDE Connect session D-Bus aggregation.

## Consequences

- **Positive:** Clean architectural separation between neutral DNS-SD mechanics and Continuity peer policy; deterministic negative dependency testing (`tests/mdns-dependency.py`) and network-free policy unit testing (`make mdns-test`).
- **Negative / Trade-offs:** Builds require a staged or installed `libsynapse-mdns` SDK (`MDNS_ROOT` or system `pkg-config`). Discovery remains transient reachability data only — never identity persistence or peer trust.
