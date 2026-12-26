<!-- SPDX-License-Identifier: MIT -->
# Touch Auxiliary Display Platform Adapters (TD1)

TD1 defines the cross-platform adapter contract (`synapse.continuity.touch-adapter/v1`) that binds the portable **TD0** policy core (`src/touch_display.{h,c}`) to host-specific display power, brightness, touch routing, pointer/keyboard isolation, and non-activating surface controls across **Linux (Wayland & X11)**, **Windows 10/11**, and **macOS**.

## Design Principles

1. **Single authoritative policy (`TD0`):** Independent display power states (`active`/`dimmed`/`blank`/`sleep`), touch-only default (`pointer=false`, `keyboard=false`), time-bounded opt-in leases, and automatic lease drop on blank/sleep are owned exclusively by TD0.
2. **Zero shell execution:** Native Linux apply operations execute only allowlisted absolute binaries (`hyprctl`, `wlr-randr`, `xrandr`, `xinput`, `ddcutil`) via `fork` + `execv` with validated arguments — never `/bin/sh`.
3. **Explicit opt-in apply (`--ack`):** `display adapter apply` requires either `--dry-run` or `--ack synapse-continuity/touch-adapter/v1` and fails closed on non-native targets.
4. **Zero focus-stealing for companion dashboards:** Every platform adapter exposes a non-activating surface mechanism so touching a local companion dashboard on the auxiliary screen never steals keyboard focus or minimizes fullscreen applications on the primary monitor.

## Platform Matrix

| Capability | Linux Wayland | Linux X11 | Windows 10/11 (`adapters/windows/touch_adapter_win32.c`) | macOS (`adapters/macos/touch_adapter_macos.m`) |
| :--- | :--- | :--- | :--- | :--- |
| Independent per-output power | `hyprctl dispatch dpms` / `wlr-randr` + overlay fallback | `xrandr --output <id> --off/--auto` + overlay fallback | `Dxva2` VCP `0xD6` + black overlay fallback | DDC/CI VCP `0xD6` + black overlay fallback |
| Brightness & dimming | `ddcutil setvcp 10` + overlay fallback | `ddcutil` or `xrandr --brightness` + overlay fallback | `Dxva2 SetMonitorBrightness` + overlay fallback | DDC/CI VCP `0x10` + overlay fallback |
| Touch-to-output mapping | `hyprctl keyword input:touchdevice:output` / compositor `libinput` | `xinput map-to-output <touch> <output>` | Windows HID pointer-device display mapping | Requires vendor HID / Input Monitoring (documented `requires-permission`) |
| Pointer barrier (touch-only default) | Compositor pointer confinement to primary outputs | `XFixesCreatePointerBarrier` | `ClipCursor` on primary monitor union rect | `CGEventTap` clamping/dropping auxiliary mouse events (explicit `AXIsProcessTrusted` check) |
| Keyboard isolation & zero focus-steal | `layer-shell` `keyboard_interactivity=none` | `WM_HINTS input=False` + EWMH non-activating | `WS_EX_NOACTIVATE \| WS_EX_TOPMOST` | `NSPanel` with `NSWindowStyleMaskNonactivatingPanel` |

## CLI Commands

```sh
# Probe host capabilities (read-only)
synapse-continuity display adapter probe [--target linux-wayland|linux-x11|windows|macos] [--format json|text]

# Compute deterministic action plan from current TD0 state (read-only)
synapse-continuity display adapter plan [--target linux-wayland|linux-x11|windows|macos] [--format json|text]

# Dry-run or apply plan on the native host
synapse-continuity display adapter apply --dry-run [--target ...] [--format json|text]
synapse-continuity display adapter apply --ack synapse-continuity/touch-adapter/v1 [--format json|text]
```

## Qualification Boundary

Linux unit and integration tests validate the shared C17 adapter contract, Linux Wayland/X11 planning and shell-free `execv` dispatch, and cross-platform plan generation for Windows and macOS. Native compilation and runtime execution of `adapters/windows/touch_adapter_win32.c` and `adapters/macos/touch_adapter_macos.m` must be qualified on real Windows 10/11 and macOS hosts.
