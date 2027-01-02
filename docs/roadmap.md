<!-- SPDX-License-Identifier: MIT -->
# Synapse Continuity — Canonical Roadmap (`M00`–`M14`)

## Current work / Resume here

- **Active branch:** `feature/continuity-windows-kvm-qualification` (branched from `develop@a9b29fa`)
- **Completed milestones:** `M00` (`a85d7a3`), `M01` (`2a167a9`), `M02`+`M03` (`e7ce7a3`), `M04` (`79de440`), `M05` (`d9d5ec5`, `04c71b6`), `M06` + `M06-UI` (`f59a6d8`, `0a1e607`, `fafffaa`, `8a588e9`), `M07` (`5bdf05f`), `M08` (`63a0918`), `M09` Windows (`3bdc565` + **10/10 real Windows NT `10.0.19044.0` QEMU/KVM qualification PASS**, [`docs/verification/windows-kvm-qualification-2027-01-01.json`](verification/windows-kvm-qualification-2027-01-01.json)), `M11`+`M12` ADRs (`5f4638b`), `M13` (`068c101`), `M14` (`b4c4577`, docs reconciliation, full CPU-only regression & public website matrix sync)
- **Deferred by owner:** Android companion (`M10`) and macOS packaging/qualification (`M09` macOS) — active track focused on **Linux ↔ Windows 10/11**
- **Next physical gate:** Two-machine physical LAN qualification (`PHYSICAL TEST PENDING` items: mDNS multicast discovery, live physical ergonomics/Wi-Fi roaming) between Synapse Linux (`GZ302EAC`) and a physical Windows 10/11 host, plus owner-approved merge/push/release when ready.
- **Structured single source of truth:** [`../data/continuity-capability-matrix.json`](../data/continuity-capability-matrix.json) (`synapse.continuity.capability-matrix/v2`)

---

## 1. Scope, Strategic Priorities, and Maturity Rules

Synapse Continuity enables an operator to use multiple heterogeneous devices
(Synapse Linux, other Linux distributions, Windows 10/11, macOS, Android,
iOS/iPadOS within public OS API limits, secondary touch monitors/tablets, mini
PCs, and workstations) as a single coherent workspace — locally over LAN,
without mandatory cloud accounts, and without requiring Synapse Linux as the
primary desktop OS.

### Non-Negotiable Engineering Rules

1. **Authority & Provider Ownership:** Synapse owns capability contracts,
   canonical state (`0600`), consent, leases, and lifecycle in C17. External
   transports and tools (Deskflow, KDE Connect, XDG Portals, `libei`, PipeWire)
   are replaceable adapters with preserved attributions and licenses.
2. **Strict Maturity State Taxonomy:** Every capability and platform pair is
   tracked independently across ten states:
   - `TODO` — Identified requirement without approved design or code.
   - `DESIGN` — Architecture, contract, and safety bounds specified.
   - `IMPLEMENTED` — Source implementation present in repository.
   - `BUILD VERIFIED` — Compiles cleanly under strict compiler and ISA gates.
   - `AUTOMATED TESTS PASSED` — Deterministic unit, contract, hostile-fixture,
     and loopback interoperability suites pass.
   - `PHYSICAL TEST PENDING` — Ready for two-host physical verification.
   - `PHYSICALLY VERIFIED` — Verified bidirectionally on physical target hardware.
   - `RELEASE QUALIFIED` — Passed GCC, Clang, ASan/UBSan, packaging, licensing,
     localization, and physical acceptance gates for a specific version.
   - `BLOCKED` — Halted by an explicit external dependency or OS restriction.
   - `DEFERRED` — Explicitly outside immediate product priority.
3. **Honest Equivalence:** Compilation never implies verification; loopback tests
   never imply physical interoperability; an auxiliary touch dashboard is not a
   wireless extended monitor; MPRIS metadata is not audio/video streaming; an
   internal peer message inbox is not cellular SMS relay; opening a bare URL is
   not full application state handoff; manual one-shot clipboard transfer is not
   continuous synchronized clipboard.

---

## 2. Reconciled Baseline Defect Ledger (`P0-01` – `P0-08`)

Baseline audited from `develop@f21f9f0` through `develop@0611b45`:

| ID | Area | Verified Cause | Status | Target |
| :--- | :--- | :--- | :--- | :--- |
| **`P0-01`** | GUI ↔ Portable CLI contract | `gui/touch_surface_adapter.cpp` calls `display status` first (`0a562fa`), and `gui/main.cpp --smoke-exit` now fails closed (`exit 5`) on broken or schema-incompatible backends. | `AUTOMATED TESTS PASSED` | `M01` |
| **`P0-02`** | Cross-engine device status report | `sc_cli_main.c:build_device_json()` now emits `"peer"` and `"reportedAt"`; both Linux and Portable receivers validate envelope schema while keeping transport identity authoritative. | `AUTOMATED TESTS PASSED` | `M01` |
| **`P0-03`** | Activity Handoff list schema | Unified `synapse.continuity.handoffs/v1` array key on `"handoffs"` across Linux, Portable, Qt6 QML, and Win32 GUI. | `AUTOMATED TESTS PASSED` | `M01` |
| **`P0-04`** | Default CMake `Release` build | Guarded non-OpenSSL little-endian helpers under `#if !defined(SC_USE_OPENSSL)` in `sc_crypto.c`; verified `ON`/`OFF` under GCC 16.2.1 & Clang 23.1.7 with `-Werror`. | `AUTOMATED TESTS PASSED` | `M01` |
| **`P0-05`** | Protected mode vs Input Sharing | Added `SYC4` authenticated `ChaCha20-Poly1305` stream bridge (`CONTINUITY_INPUT_STREAM_MIME`) in `crypto_channel.c` and enabled `input_receiver` under `--crypto required`. | `AUTOMATED TESTS PASSED` | `M01` |
| **`P0-06`** | Daemon CLI startup options | Unified `--crypto required\|legacy\|off`, `--bind <ipv4\|ipv6>`, `--mdns on\|off`, and unknown-flag `exit 2` across Linux and Portable daemons. | `AUTOMATED TESTS PASSED` | `M01` |
| **`P0-07`** | Blocking interoperability test | Replaced unbounded `readline()` in `tests/test-cross-platform-wire.py` with `selectors.DefaultSelector` deadlines and stderr diagnostics. | `AUTOMATED TESTS PASSED` | `M01` |
| **`P0-08`** | Outdated User Manual & docs | Reconciled `docs/usermanual/index.adoc`, `docs/arc42/`, `docs/architecture.md`, `docs/json-contracts.md`, `README.md`, and `CHANGELOG.md` to `0.1.0-alpha.2` (`M00`–`M14`). | `AUTOMATED TESTS PASSED` | `M01`/`M14` |

---

## 3. Canonical Capability Matrix (`CONT-01` – `CONT-19` & `SYN-01` – `SYN-05`)

Full machine-readable metadata, directional OS compatibility, and verification
links are maintained in [`../data/continuity-capability-matrix.json`](../data/continuity-capability-matrix.json).

| ID | Capability | Implementation | Qualification | Primary Milestone |
| :--- | :--- | :--- | :--- | :--- |
| **`CONT-01`** | Peer-to-Peer File & Directory Transfer | `IMPLEMENTED` (streaming `file-stream/v2` in `M05`) | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | `M05` (`P2-01`) |
| **`CONT-02`** | Shared & Synchronized Multi-Format Clipboard | `IMPLEMENTED` (`clipboard-sync/v2` in `M06`) | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | `M06` (`P2-02`) |
| **`CONT-03`** | **Cross-Platform Application Activity Handoff** | `IMPLEMENTED` (`activity-handoff/v2` + SDK in `M07`) | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | **`M07` (`P2-03`)** |
| **`CONT-04`** | Cross-Node Keyboard & Pointer Sharing | `IMPLEMENTED` (`libei`/portals + Deskflow) | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | `M01`/`M04`/`M08` |
| **`CONT-05`** | Wireless Extended & Mirrored Secondary Display | `DESIGN` (distinct from local `SYN-04` touch deck) | `TODO` | `M11` (`P3-03`) |
| **`CONT-06`** | Network Audio, Video & Screen Stream Receiver | `DESIGN` (distinct from MPRIS `media-control/v1`) | `TODO` | `M12` (`P3-04`) |
| **`CONT-07`** | Mobile Text Message (SMS/RCS) Forwarding | `DESIGN` (distinct from internal 4 KiB peer inbox) | `TODO` | `M10` (`P3-01`) |
| **`CONT-08`** | Mobile Camera as Desktop Virtual Webcam | `TODO` | `TODO` | `M10`/`M12` |
| **`CONT-09`** | Desktop-Initiated Mobile Photo & Document Scan | `DESIGN` | `TODO` | `M10` (`P3-01`) |
| **`CONT-10`** | Secondary-Device Document Markup & Sketch Round-Trip | `DESIGN` (builds on `M07` revisioned handoff) | `TODO` | `M07`/`M11` |
| **`CONT-11`** | One-Click Mobile Hotspot Activation | `TODO` | `TODO` | `M10` (`P3-01`) |
| **`CONT-12`** | Mobile Voice Call Relay on Desktop | `TODO` | `TODO` | `M10`/`M12` |
| **`CONT-13`** | Mobile Screen Mirroring & Desktop Interaction | `DESIGN` (Android first; iOS API-constrained) | `TODO` | `M10`/`M12` |
| **`CONT-14`** | Remote Mobile Summary Widgets on Desktop | `DESIGN` | `TODO` | `M10`/`M11` |
| **`CONT-15`** | Cross-Device Payment Authorization | `DEFERRED` | `DEFERRED` | Out of current scope |
| **`CONT-16`** | Wearable Session Auto-Unlock | `DEFERRED` | `DEFERRED` | Out of current scope |
| **`CONT-17`** | Mobile Camera for Television Receiver | `DEFERRED` | `DEFERRED` | Out of current scope |
| **`CONT-18`** | Immersive Headset Virtual Desktop | `DEFERRED` | `DEFERRED` | Out of current scope |
| **`CONT-19`** | Headset View Broadcast | `DEFERRED` | `DEFERRED` | Out of current scope |
| **`SYN-01`** | Authenticated Multi-OS Device & Battery Status | `IMPLEMENTED` | `AUTOMATED TESTS PASSED` | `M01`/`M02` |
| **`SYN-02`** | Opt-In Time-Bounded Device Locator Ring | `IMPLEMENTED` | `AUTOMATED TESTS PASSED` | `M02` |
| **`SYN-03`** | Open Application Activity Handoff SDK & Conflict Resolver | `IMPLEMENTED` (`continuity_handoff_sdk.h`, `M07`) | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | **`M07`** |
| **`SYN-04`** | Non-Activating Context-Aware Auxiliary Touch Deck | `IMPLEMENTED` | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | `M11` |
| **`SYN-05`** | Consent-Gated Local AI & Automation Continuity API | `IMPLEMENTED` (`agent_automation_v1.c`, `M13`) | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | `M13` |

---

## 4. Ordered Execution Milestones (`M00` – `M14`)

- **`M00` — State Reconstruction, 19+5 Matrix & Open-Source Audit** (`DONE` — `a85d7a3`)
- **`M01` — P0 Backend, Schema, Compiler, Input & Daemon Option Reconciliation** (`DONE` — `2a167a9`, `tests/test-p0-regressions.py` 4/4 PASS)
- **`M02` — Shared C17 Contract Core & Dynamic Capability Registry (`capabilities/v2`)** (`DONE` — `src/capability_registry.h/.c`, 24 dynamic capabilities evaluated identically across Linux & Portable C17)
- **`M03` — Reactive Persistent IPC / Aggregated Non-Blocking Snapshot GUI** (`DONE` — `tests/benchmark-gui-reactivity.py`: `15 -> 1` processes per refresh [`35.01 ms -> 5.45 ms`, **6.43x** Linux; `19.30 ms -> 3.98 ms`, **4.85x** Portable], `360 -> 0` child processes/minute idle via NDJSON `watch` [`183.1 ms` push latency, `9.1 MiB` / `6.4 MiB` RSS, `85.51 ms` Qt6 GUI startup])
- **`M04` — Graphical Pairing (QR/URI + SAS), Per-Capability Grants & Encrypted Input Transport** (`DONE` — `tests/pairing-grants.c` [URI, 9 hostile URIs, QR oracle 5/5 symbols, grants, MIME routing; GCC + Clang + ASan/UBSan], `tests/test-m04-pairing-grants.py` [both engines, both directions: deny/allow/revoke, refusal code reaches portable sender, `peer-receive-denied/v1` on Linux], QtTest `testGraphicalPairingQrAndCapabilityGrantsM04`, Linux ↔ Windows `.exe` under Wine pairing with matching SAS. Physical two-machine pairing: `PHYSICAL TEST PENDING`)
- **`M05` — Streaming Large-File & Directory Transfer (`file-stream/v2`)** (`DONE` — ADR-0012, `src/file_stream_v2.{h,c}`, `tests/file-stream-v2.c` [GCC + Clang + ASan/UBSan PASS], `tests/test-m05-file-stream.py` [24 MiB bidirectional `rss_delta_portable=1208KiB`, `rss_delta_linux=1180KiB`, 6 MiB -> 16 MiB disconnect resume, low-space guard, directory tree, M04 grant deny]. Physical two-machine test: `PHYSICAL TEST PENDING`)
- **`M06` — Universal Opt-In Multi-MIME Clipboard (`clipboard-sync/v2`)** (`DONE` — ADR-0013, `src/clipboard_sync_v2.{h,c}`, wired into `pairing_grants.c`, `daemon.c`, `sc_wire.c`, `Makefile`, `CMakeLists.txt`; verified via `tests/clipboard-sync-v2.c` under GCC+Clang ASan/UBSan. Physical two-machine test: `PHYSICAL TEST PENDING`)
- **`M07` — Rich Cross-Platform Application Activity Handoff & Public SDK (`activity-handoff/v2`)** (`DONE` — ADR-0011, `include/synapse/continuity_handoff_sdk.h`, `src/activity_handoff_v2.c`, `tests/activity-handoff-v2.c` [GCC + Clang + ASan/UBSan PASS], `tests/test-m07-activity-handoff.py` [`linux-vs-portable` PASS + `linux-vs-windows-wine` PASS covering code anchor resume, revision-mismatch abort & side-by-side resolution, document/media launch via non-shell `execv`, and M04 grant denial]. Physical two-machine test: `PHYSICAL TEST PENDING`)
- **`M08` — Universal Keyboard & Pointer Topology (`input-topology/v2`)** (`DONE` — ADR-0014, `src/input_topology_v2.{h,c}`, wired into `Makefile`, `CMakeLists.txt`, Linux & Portable CLIs, Qt6 2D arrangement map + emergency return chord `Ctrl+Alt+Shift+Escape`, `tests/input-topology-v2.c` PASS under GCC + Clang ASan/UBSan, `gui-test` PASS with `qmllint --max-warnings 0` and 192 typed i18n IDs. Physical two-machine test: `PHYSICAL TEST PENDING`)
- **`M09` — Multi-OS Qualification Matrix (Linux ↔ Windows 10/11 active; macOS `DEFERRED` by owner)** (`DONE` — Windows `AUTOMATED TESTS PASSED` [10/10 real Windows 10 Enterprise LTSC `NT 10.0.19044.0` QEMU/KVM scenarios `KVM-01`..`KVM-10` PASS, [`docs/verification/windows-kvm-qualification-2027-01-01.json`](verification/windows-kvm-qualification-2027-01-01.json)] · physical 2-PC LAN `PHYSICAL TEST PENDING`)
  - **`M09-WIN-01` (`AUTOMATED TESTS PASSED` [real Windows KVM `KVM-03`] · `PHYSICAL TEST PENDING`)**: System Tray (`Shell_NotifyIconW`, minimize-to-tray, localized context menu) + native tray/balloon notifications for incoming verified transfers and handoffs.
  - **`M09-WIN-02` (`AUTOMATED TESTS PASSED` [real Windows KVM `KVM-02`/`KVM-10`] · `PHYSICAL TEST PENDING`)**: File Explorer right-click context menu ("Send with Synapse Continuity…") via user-scope `HKCU\Software\Classes\*\shell` and `Directory\shell` (zero UAC), with `--share-file` staging, live in-place `setup.exe` upgrade over running autostarted daemon, and clean uninstall removal.
  - **`M09-WIN-03` (`AUTOMATED TESTS PASSED` [real Windows KVM `KVM-02`/`KVM-10`] · `PHYSICAL TEST PENDING`)**: `synapse://` URL protocol handler registration (`HKCU\Software\Classes\synapse`) for one-click `synapse://pair/v1?...` pairing links (`--pair-uri`), registered by Setup & GUI and removed by Uninstaller.
  - **`M09-WIN-04` (`AUTOMATED TESTS PASSED` [real Windows KVM `KVM-03`] · `PHYSICAL TEST PENDING`)**: Direct hardcoded `ms-settings:` deep links from the Windows GUI (`ms-settings:network-status`, `ms-settings:clipboard`, `ms-settings:notifications`) plus user-scope shell registration button.
  - **`M09-WIN-05` (`AUTOMATED TESTS PASSED` [real Windows KVM `KVM-08`] · `PHYSICAL TEST PENDING`)**: Cross-platform system media session probe (`sc_probe_media_players`) & allowlisted transport dispatch (`sc_media_transport_command` using Win32 `SendInput` `VK_MEDIA_*` with zero external DLLs) wired into `media players|command|send` and Windows GUI Section 4.
  - **`M09-WIN-06` (`DEFERRED`, optional)**: MSIX / Sparse Package registration for native Windows 11 Share Target sheet integration (optional future Store/MSIX packaging slice).
- **`M10` — Android Companion Protocol, QR Pairing & Document Scan Architecture** (`DEFERRED` by owner — postponed in favor of Linux ↔ Windows 10/11)
- **`M11` — Context-Aware Touch Dashboards vs Wireless Extended Display Architecture** (`DONE` — ADR-0015 cleanly separates `SYN-04` [`IMPLEMENTED`, `touch-display/v1`] from `CONT-05` [`DESIGN`, PipeWire/XDG `ScreenCast` `wireless-display/v1`])
- **`M12` — Authenticated Media & Screen Streaming Architecture (PipeWire)** (`DONE` — ADR-0016 cleanly separates Tier 1 `media-control/v1` [`IMPLEMENTED` on Linux MPRIS2 + Windows `M09-WIN-05`] from Tier 2 `av-stream/v1` [`DESIGN`, PipeWire authenticated A/V receiver])
- **`M13` — Optional First-Party Synapse Ecosystem & Developer/AI Agent Integrations** (`DONE` — ADR-0017, `src/agent_automation_v1.{h,c}`, `agent integrations|list|stage-handoff|approve|reject` wired in Linux & Portable CLIs, `tests/agent-automation-v1.c` PASS under GCC + Clang ASan/UBSan; zero mandatory suite dependencies, fail-closed M04 `ai-agent` grant on both staging and approval, `"clipboardReadable":false`)
- **`M14` — Full Regression Qualification, `arc42`/C4/ADR/Manual Refresh & Public Interactive Website Matrix** (`DONE` — `arc42` ADR index `0001`–`0017`, Appendices `A`–`L`, `docs/usermanual/index.adoc`, `docs/json-contracts.md`, `README.md`, `CHANGELOG.md`, CPU-only GCC/Clang ASan+UBSan/Qt6/CMake/MinGW regression PASS, and `synapse-linux.github.io` `develop` matrix synced; physical two-host LAN tests remain `PHYSICAL TEST PENDING`)
