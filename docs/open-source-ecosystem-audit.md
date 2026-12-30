<!-- SPDX-License-Identifier: MIT -->
# Open-Source Continuity & Cross-Device Ecosystem Technical Audit

This appendix documents the architectural evaluation of mature open-source
projects relevant to Synapse Continuity (`M00`, Section 9). In accordance with
`AGENTS.md`, Synapse retains authoritative ownership of application contracts,
`0600` canonical state, `Ed25519` peer trust, capability leases, and user
consent, while reusing or interoperating with license-compatible upstream
components rather than duplicating complex subsystems without technical cause.

## 1. Summary Comparison Matrix

| Project | Version / Baseline Audited | License | Primary Domain | Integration Decision in Synapse Continuity | Maintenance Cost |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **libei / libeis** | `1.6.0` (installed) | MIT | Emulated Input / Capture on Wayland | **Direct C17 linkage** (`src/input_ei.c`, `src/input_capture_ei.c`) | Low |
| **XDG Desktop Portals** | `1.22.2` (installed) | LGPL-2.1+ (D-Bus IPC boundary) | Wayland `InputCapture`, `RemoteDesktop`, `ScreenCast` | **Direct D-Bus IPC consumer** (`src/input_portal.c`, `src/input_capture_portal.c`) | Low |
| **Deskflow** | `1.27.0` (installed) | GPL-2.0-only with OpenSSL exception | Cross-OS keyboard, mouse & clipboard (`Linux/Win/macOS`) | **External process/provider adapter** (never linked into MIT C17 core) | Low |
| **Input Leap** | `3.0.2` upstream | GPL-2.0-only | Cross-OS KVM fork of Barrier | **Superseded by Deskflow `1.27.0`** (`libei` + Wayland support is further ahead in Deskflow) | None (not adopted) |
| **PipeWire** | `1.6.12` (installed) | MIT | Low-latency audio, video, camera & screen graphs | **Selected media/display graph backend** for `M11`/`M12` (`CONT-05`, `CONT-06`, `CONT-08`) | Medium |
| **KDE Connect** | `24.12` / Protocol v7–v8 | GPL-2.0-or-later | Desktop ↔ Android TLS device suite | **Read-only D-Bus discovery adapter** + mobile capability reference; no GPL code copied | Low |
| **GSConnect** | `v58` (GNOME Shell JS) | GPL-2.0-or-later | GNOME implementation of KDE Connect protocol | **Architectural reference only** (tightly coupled to GJS/GNOME Shell) | None |
| **LocalSend** | `1.16.x` (Dart/Flutter, REST HTTPS v2) | MIT | Cross-platform LAN file transfer | **UX & chunked-transfer reference**; Synapse uses binary `SYC4` (`Ed25519`+`ChaCha20-Poly1305`) in C17 to avoid Flutter/Dart runtime weight | None |
| **Warpinator** | `1.8.x` (Python/gRPC) | GPL-3.0-or-later | LAN file transfer | **Not reused** (GPL-3.0 + Python/gRPC footprint incompatible with zero-dep C17 MIT core) | None |
| **Sunshine / Moonlight** | `2025.x` / `6.1.x` | GPL-3.0-only (Sunshine) / GPL-3.0 (Moonlight) | Hardware-encoded low-latency desktop/game streaming | **Optional external user tool**; protocol lessons inform `M11`/`M12` PipeWire/VAAPI design without linking GPL-3.0 code | None |
| **scrcpy** | `3.1` | Apache-2.0 | Low-latency Android screen mirroring & input injection | **Primary Apache-2.0 architectural & companion reference** for `CONT-13` (`M10`/`M12`) | Low–Medium |

---

## 2. Detailed Project Evaluations

### 2.1 `libei` (`1.6.0`, MIT) and `xdg-desktop-portal` (`1.22.2`, LGPL-2.1+ via D-Bus)
- **Architecture & Contracts:** Standard freedesktop.org Emulated Input (`EI`) protocol negotiated via `org.freedesktop.portal.InputCapture` and `org.freedesktop.portal.RemoteDesktop` D-Bus sessions, passing authenticated `AF_UNIX` file descriptors (`SCM_RIGHTS`).
- **Resource & Error Handling:** Bounded event rings; explicit compositor revocation closes the EIS socket immediately.
- **Limitations:** Linux/Wayland only; requires compositor support (Hyprland, KDE KWin, GNOME Mutter).
- **Synapse Strategy:** Linked directly in the Linux native build (`Makefile`) and wrapped by `SYC4` authenticated transport (`M01`/`M04`) plus 2-second key/button release neutralization.

### 2.2 Deskflow (`1.27.0`, GPL-2.0-only) vs Input Leap (`3.0.2`, GPL-2.0-only)
- **Architecture & Protocols:** Client/server TCP KVM stream with TLS encryption, barrier-edge transitions, relative/absolute cursor scaling, and clipboard synchronization across Linux (Wayland `libei` + X11), Windows 10/11, and macOS.
- **License Boundary:** Because Deskflow is GPL-2.0-only and Synapse first-party source is MIT, Synapse Continuity **never copies or links** Deskflow code. Instead, `inventory.c` and the Linux/Windows GUIs treat `deskflow` as an optional external runtime adapter while Synapse's own `input-sharing/v1` + `SYC4` protocol matures across platforms.

### 2.3 KDE Connect (Protocol v7/v8, GPL-2.0+) and GSConnect (GPL-2.0+)
- **Architecture & Protocols:** UDP broadcast discovery (`1716/udp`) followed by self-signed TLS TCP sockets (`1716–1764/tcp`) exchanging newline-delimited JSON packets (`kdeconnect.<plugin>`) with auxiliary payload sockets for large files.
- **Strengths & Limits:** Comprehensive Android companion capabilities (notifications, SMS, telephony metadata, battery, MPRIS, photo/file share), but JSON-over-TLS relies on TOFU certificate pinning, lacks rich cross-OS **Application Activity Handoff** (document revision + cursor/page/selection state + conflict resolution), and carries heavy Qt/KDE Frameworks daemon dependencies on non-KDE systems.
- **Synapse Strategy:** Read-only session D-Bus discovery probe (`src/discovery.c`) on Linux; independent MIT C17 `SYC4` (`Ed25519` + `X25519` + `ChaCha20-Poly1305`) core for zero-DLL Windows, Linux, macOS, and the clean-room MIT Android companion (`M10`).

### 2.4 LocalSend (`1.16.x`, MIT) and Warpinator (`1.8.x`, GPL-3.0+)
- **Architecture:** LocalSend uses multicast UDP + HTTPS REST endpoints (`/api/localsend/v2/prepare-upload`, `/upload`) inside a Flutter UI; Warpinator uses zeroconf + Python gRPC/TLS.
- **Resource & Error Handling:** LocalSend's two-phase `prepare` → `consent/session-token` → `chunked stream` flow handles multi-file batches cleanly, whereas Flutter adds ~45–80 MiB RAM overhead even when idle.
- **Synapse Strategy:** Adopt a native binary two-phase consented streaming transfer (`synapse.continuity.file-stream/v2` in `M05`) inside our ~1.5 MiB RSS C17 `synapse-continuityd` daemon with constant-memory 256 KiB AEAD chunks, resume offsets, and pre-flight free-space checks.

### 2.5 PipeWire (`1.6.12`, MIT), `scrcpy` (`3.1`, Apache-2.0), and Sunshine/Moonlight (GPL-3.0)
- **Architecture:** PipeWire provides zero-copy DMA-BUF screen/camera/audio routing on Linux (`org.freedesktop.portal.ScreenCast` + `PipeWire` nodes). `scrcpy` (Apache-2.0 — permissive and MIT-compatible with attribution) demonstrates sub-35 ms Android `MediaCodec` H.264/H.265 hardware encoding + control socket Architecture.
- **Synapse Strategy:** Keep `touch-display/v1` (local attached touch monitor deck, `SYN-04`) strictly distinct from `wireless-display/v1` (`CONT-05`, `M11`) and `media-stream/v1` (`CONT-06`, `M12`), building future Linux streaming sinks/sources on MIT PipeWire + hardware VAAPI/Vulkan Video and referencing Apache-2.0 `scrcpy` patterns (with preserved Apache-2.0 notices if any code is ever adapted) for the Android companion.
