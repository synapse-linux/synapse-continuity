<!-- SPDX-License-Identifier: MIT -->
# Synapse Continuity — Canonical Roadmap (`M00`–`M14`)

## Current work / Resume here

- **Active branch:** `feature/continuity-reengineering-and-handoff` (branched from `develop@0611b45`)
- **Completed milestones:** `M00` (State reconstruction, 19+5 capability matrix, open-source ecosystem audit, canonical roadmap integration)
- **Active milestone:** `M01` — Resolution of all reproducible `P0` defects (`P0-01` through `P0-08`)
- **Next milestones in sequence:** `M02` (Unified C17 contracts & dynamic capability registry) → `M03` (Reactive persistent IPC / aggregated snapshot GUI) → `M04` (Graphical pairing & encrypted input transport) → `M05` (Streaming large-file & directory share) → `M06` (Universal multi-MIME clipboard sync) → **`M07` (Cross-platform Application Activity Handoff v2 + Public SDK — primary strategic differentiator)** → `M08`–`M14`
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
| **`P0-01`** | GUI ↔ Portable CLI contract | `gui/touch_surface_adapter.cpp` calls `display status` first (`0a562fa` added `display` to `sc_cli_main.c`), but `gui/main.cpp --smoke-exit` still exits `0` when initial backend refresh fails or returns invalid data. | In progress | `M01` |
| **`P0-02`** | Cross-engine device status report | `sc_cli_main.c:build_device_json()` omits `"peer"` and `"reportedAt"`, causing `src/device.c:continuity_device_report_parse()` to reject portable/Windows reports with `status-document`. | Open | `M01` |
| **`P0-03`** | Activity Handoff list schema | Under `synapse.continuity.handoffs/v1`, Linux emits `"handoffs"` (`peer_suite.c`) whereas portable CLI emits `"offers"` (`sc_cli_main.c:621`). | Open | `M01` |
| **`P0-04`** | Default CMake `Release` build | With `SYNAPSE_USE_OPENSSL=ON`, GCC 16.2.1 + OpenSSL 4.1.1 fails under `-Werror=unused-function` on static helpers in `src/cross_platform/sc_crypto.c`. | Open | `M01` |
| **`P0-05`** | Protected mode vs Input Sharing | `src/daemon.c:1633` disables `input_receiver.listener_enabled` whenever `--crypto required` is active instead of authenticating and encrypting input frames over `SYC4`. | Open | `M01`/`M04` |
| **`P0-06`** | Daemon CLI startup options | Linux `src/daemon.c` (`--crypto required\|legacy`, `--bind` restricted to `127.0.0.1`, opt-in TCP) and portable `sc_daemon_main.c` (`--crypto required\|off`, implicit port `52419`, ignored unknown flags) diverge. | Open | `M01` |
| **`P0-07`** | Blocking interoperability test | `tests/test-cross-platform-wire.py` performs unbounded `stdout.readline()` calls without timeouts or stderr failure propagation. | Open | `M01` |
| **`P0-08`** | Outdated User Manual & docs | `docs/usermanual/index.adoc` still describes pre-Phase-4 unauthenticated plaintext-only operation (`develop@7b04dba`). | Open | `M01`/`M14` |

---

## 3. Canonical Capability Matrix (`CONT-01` – `CONT-19` & `SYN-01` – `SYN-05`)

Full machine-readable metadata, directional OS compatibility, and verification
links are maintained in [`../data/continuity-capability-matrix.json`](../data/continuity-capability-matrix.json).

| ID | Capability | Implementation | Qualification | Primary Milestone |
| :--- | :--- | :--- | :--- | :--- |
| **`CONT-01`** | Peer-to-Peer File & Directory Transfer | `IMPLEMENTED` (≤ 8 MiB v1; chunked v2 in `M05`) | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | `M05` (`P2-01`) |
| **`CONT-02`** | Shared & Synchronized Multi-Format Clipboard | `IMPLEMENTED` (explicit v1; opt-in sync v2 in `M06`) | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | `M06` (`P2-02`) |
| **`CONT-03`** | **Cross-Platform Application Activity Handoff** | `IMPLEMENTED` (URI v1; rich app state v2 in `M07`) | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | **`M07` (`P2-03`)** |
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
| **`SYN-03`** | Open Application Activity Handoff SDK & Conflict Resolver | `DESIGN` → `IMPLEMENTED` in `M07` | `TODO` | **`M07`** |
| **`SYN-04`** | Non-Activating Context-Aware Auxiliary Touch Deck | `IMPLEMENTED` | `AUTOMATED TESTS PASSED` · `PHYSICAL TEST PENDING` | `M11` |
| **`SYN-05`** | Consent-Gated Local AI & Automation Continuity API | `DESIGN` → `IMPLEMENTED` in `M13` | `TODO` | `M13` |

---

## 4. Ordered Execution Milestones (`M00` – `M14`)

- **`M00` — State Reconstruction, 19+5 Matrix & Open-Source Audit** (`DONE`)
- **`M01` — P0 Backend, Schema, Compiler, Input & Daemon Option Reconciliation** (`P0-01`..`P0-08`)
- **`M02` — Shared C17 Contract Core & Dynamic Capability Registry (`capabilities/v2`)**
- **`M03` — Reactive Persistent IPC / Aggregated Non-Blocking Snapshot GUI** (eliminating 15-subprocess polling bursts; measured before/after)
- **`M04` — Graphical Pairing (QR/URI + SAS), Per-Capability Grants & Encrypted Input Transport**
- **`M05` — Streaming Large-File & Directory Transfer (`file-stream/v2`)** (chunked constant-memory streaming > 8 MiB, resume, progress/ETA, free-space guard, duplicate policy, drag-and-drop, file-manager `Share with Device` action)
- **`M06` — Universal Opt-In Multi-MIME Clipboard (`clipboard-sync/v2`)** (text, URL, PNG image, HTML, file references, sensitive-hint exclusion, loop/hash deduplication, configurable direction, temporary pause)
- **`M07` — Rich Cross-Platform Application Activity Handoff & Public SDK (`activity-handoff/v2`)** (resource ID, app ID, document revision/SHA-256, page, cursor line/column, selection, media timestamp, logical state, declarative local app handlers, explicit revision-conflict resolution, Linux ↔ Windows end-to-end verification)
- **`M08` — Universal Keyboard & Pointer Topology (`input-topology/v2`)** (2D screen arrangement, multi-monitor & DPI normalization, emergency local-return hotkey, modifier release guarantee, reconnect & file drag-and-drop handoff)
- **`M09` — Multi-OS Qualification Matrix (Linux, Windows 10/11, macOS)**
- **`M10` — Android Companion Protocol, QR Pairing & Document Scan Architecture**
- **`M11` — Context-Aware Touch Dashboards vs Wireless Extended Display Architecture**
- **`M12` — Authenticated Media & Screen Streaming Architecture (PipeWire)**
- **`M13` — Optional First-Party Synapse Ecosystem & Developer/AI Agent Integrations** (`synapse-files`, `synapse-doc`/`editor`/`chart`, `synapse-knowledge`, `synapse-settings`, `sdm`, Paranoid IDE)
- **`M14` — Full Regression Qualification, `arc42`/C4/ADR/Manual Refresh & Public Interactive Website Matrix**
