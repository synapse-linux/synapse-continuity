<!-- SPDX-License-Identifier: MIT -->
# Physical Touch Secondary Monitor Acceptance Checklist

All software layers (**TD0** policy core, **TD1** Linux Wayland/X11 & Windows/macOS adapters, **TD2a** local companion dashboards, **Phase 4A/4B** encrypted daemon transport, and **Qt6/QML** typed bridge) are built and verified offline/headless.

Run the checks below once the physical touch secondary monitor is connected.

## 1. Linux (Wayland / Hyprland or X11)
1. **Register the physical output and USB touch digitizer:**
   ```sh
   synapse-continuity display register \
     --id <OUTPUT_NAME> --touch <USB_TOUCH_ID> \
     --width <W> --height <H> --refresh <HZ> --label "Desk Touch"
   ```
2. **Verify touch-to-output mapping:**
   - Run `synapse-continuity display adapter plan --format text` and then `display adapter apply --ack synapse-continuity/touch-adapter/v1`.
   - Confirm touches on the secondary monitor never move the cursor on the primary monitor.
3. **Verify independent power & dimming:**
   - Run `display power --state dimmed --brightness 20` and `display power --state sleep --brightness 0`.
   - Confirm the primary monitor stays awake and full brightness; confirm touching the sleeping secondary display wakes only the secondary display (`wake-on-touch`) without enabling mouse/keyboard.
4. **Verify fullscreen gaming zero focus-steal (TD2a):**
   - Install a local dashboard profile (`display dashboard install --file ...`) and launch a fullscreen application on the primary monitor.
   - Tap checklist/timer widgets on the secondary touch monitor; confirm the primary fullscreen application keeps keyboard focus and never minimizes.
5. **Verify opt-in mouse/keyboard lease:**
   - Tap **Unlock Mouse/KB (5m)** (`display grant-input --pointer --keyboard --ttl 300`), verify access, then confirm automatic lock on TTL expiry or `display power --state sleep`.

## 2. Windows 10/11 Qualification
- Compile `adapters/windows/touch_adapter_win32.c` (`-ldxva2 -luser32`) natively on Windows.
- Verify `Dxva2` brightness/standby (or automatic black overlay fallback if the panel lacks DDC/CI), `ClipCursor` pointer barrier on the primary monitor rect when `pointer=false`, and `WS_EX_NOACTIVATE` non-activating companion window while a fullscreen game runs on the primary display.

## 3. macOS Qualification
- Compile `adapters/macos/touch_adapter_macos.m` (`-framework CoreGraphics -framework AppKit -framework ApplicationServices`) natively on macOS.
- Verify explicit `AXIsProcessTrusted()` handling, `CGEventTap` pointer barrier, `NSPanel` (`NSWindowStyleMaskNonactivatingPanel`) zero focus-steal, and vendor/HID touch calibration on the physical panel.
