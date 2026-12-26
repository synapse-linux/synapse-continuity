<!-- SPDX-License-Identifier: MIT -->
# ADR-0004: Dual-Architecture Baseline Target Builds (`x86-64-baseline` and `armv8-a`)

- **Status:** Accepted
- **Date:** 2026-09-29
- **Baseline:** `develop@7b04dba` (`0.1.0-alpha.1`)

## Context

Synapse Continuity is compiled in C17 for heterogeneous Synapse Linux hosts spanning baseline `x86_64` workstations/laptops and `aarch64` compute hosts such as NVIDIA DGX Spark. Compiler `-march` flags alone do not guarantee runtime ISA portability: linked distribution C runtimes and shared libraries on rolling developer hosts can inject `x86-64-v2/v3/v4` ELF ISA notes, causing dynamic loaders on lower-ISA targets to fail at load time with `CPU ISA level is lower than required`.

## Decision

Adopt a dual-architecture baseline portability contract with per-artifact verification:

1. **`x86_64` Target Baseline (`x86-64-baseline`):** Compile with `-march=x86-64 -mtune=generic` plus `-Wa,-mx86-used-note=yes` (when supported by the assembler) and enforce `make isa-check`, which inspects `readelf -n` on both final ELF binaries (`synapse-continuity`, `synapse-continuityd`) to verify `x86 ISA needed: x86-64-baseline`.
2. **`aarch64` Target Baseline (`armv8-a` / NVIDIA DGX Spark):** Target portable `armv8-a` baseline instructions on `aarch64` builds without host-specific `-mcpu=native` extensions, verifying final artifacts on the target image or in a neutral target-architecture container alongside hardened flags (`-D_FORTIFY_SOURCE=3`, `-fstack-protector-strong`, `-fPIE`, `-Wl,-z,relro,-z,now -pie`).
3. **Build-Directory Isolation:** Keep generated Wayland headers and objects strictly inside `$(BUILD_DIR)/gen` under owned `Makefile` rules (verified by `make build-directory-test` with `make -rR` and poisoned default headers) so target-specific artifacts never mix with stale host builds.

## Implementation Note (`develop@7b04dba`)

At `develop@7b04dba`, `Makefile` explicitly wires `-march=x86-64 -mtune=generic` and the `x86-64-baseline` check in `isa-check`. Parameterizing `Makefile` and `isa-check` to auto-select `armv8-a` flags and ELF checks natively on `aarch64` hosts (such as NVIDIA DGX Spark) without manual flag overrides is tracked as active technical debt in arc42 §11.

## Consequences

- **Positive:** Prevents silent ISA-level regressions caused by host toolchains/glibc, ensures deterministic clean-room builds across `x86_64` and `aarch64`, and keeps hardening flags uniform on generated and first-party objects.
- **Negative / Trade-offs:** Artifacts destined for baseline targets cannot simply be copied from a `v3/v4`-optimized rolling host; they must be built on the target image or in a neutral baseline container.
