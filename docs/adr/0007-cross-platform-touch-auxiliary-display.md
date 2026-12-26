<!-- SPDX-License-Identifier: MIT -->
# ADR-0007: Cross-Platform Touch Auxiliary Display and Companion Dashboard Surface

- **Status:** Accepted
- **Date:** 2026-12-26

## Context

Users require an intermediate, cross-platform auxiliary touch monitor capability (Linux Wayland/X11, Windows 10/11, macOS) that operates as a touch-only surface by default with independent power/screen management, hosts zero-focus-stealing local companion dashboards alongside fullscreen applications, and also surfaces remote Synapse Linux fleet content over the Phase 4 encrypted Continuity channel.

## Decision

Separate portable policy, OS adapters, companion dashboard resolution, and presentation-only Qt6 QML across strict typed boundaries (`TD0–TD2`):

1. **Portable C17 Policy Core (`src/touch_display.{h,c}`, `schemas/touch-display-v1.schema.json`):** Owns the independent power state machine (`active`, `dimmed`, `blank`, `sleep`), wake-on-touch, touch-only default (`touch: true`, `pointer: false`, `keyboard: false`), time-bounded revocable input leases that automatically disarm on blank/sleep, fail-closed `check-event` admission, and atomic `0600` persistence.
2. **Thin Replaceable Platform Adapters (`src/touch_adapter.{h,c}`, `adapters/windows/touch_adapter_win32.c`, `adapters/macos/touch_adapter_macos.m`):** Translate TD0 policy into explicit `plan`/`apply` actions requiring operator acknowledgement (`--ack`) and allowlisted OS primitives (Wayland/X11 DPMS & DDC/CI, Win32 `Dxva2`/`ClipCursor`/`WS_EX_NOACTIVATE`, macOS DDC/CI/`CGEventTap`/`NSPanel`).
3. **Anti-Cheat-Safe Local Companion Dashboards (`src/touch_dashboard.{h,c}`, `schemas/touch-dashboard-v1.schema.json`):** Declarative profiles with active-window matching, manual pin override, and symlink-safe (`openat(O_NOFOLLOW)`) bounded read-only local data feeds. Never injects into host processes or reads protected memory.
4. **Presentation-Only Qt6 Touch Surface (`gui/TouchSurface.qml`, `gui/TouchHostWindow.qml`, `gui/main.cpp`, `gui/touch_surface_adapter.{h,cpp}`, `gui/plugin.json`):** Hosted in a non-activating window (`Qt::WindowDoesNotAcceptFocus`), consuming typed JSON projections from `synapse-continuity` for both local companion dashboards (`TD2a`) and authenticated remote Synapse fleet state (`TD2b`).

## Consequences

- **Positive:** Preserves full Synapse architectural boundaries across Linux, Windows, and macOS while keeping all core logic testable offline without physical monitor hardware.
- **Negative / Trade-offs:** Physical touch routing, non-activating behavior with real fullscreen apps, and Windows/macOS native adapter execution remain explicit physical hardware acceptance gates (`docs/touch-display-hardware-checklist.md`).
