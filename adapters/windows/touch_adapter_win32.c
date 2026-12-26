// SPDX-License-Identifier: MIT
// TD1 Windows Native Adapter (Win32 + Dxva2).
// Compile on Windows 10/11 with: -ldxva2 -luser32
// Implements:
//   1. Independent auxiliary display power (DDC/CI VCP 0xD6) & brightness (SetMonitorBrightness),
//      with graceful fallback signal for black/dimming overlay when a monitor lacks DDC/CI.
//   2. Touch-only default pointer barrier via ClipCursor() on the primary monitor bounding rect
//      when TD0 inputPolicy.pointer_enabled == false.
//   3. Zero focus-stealing companion window style (WS_EX_NOACTIVATE | WS_EX_TOPMOST) so
//      touching local dashboards never interrupts fullscreen applications on the primary monitor.

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <highlevelmonitorconfigurationapi.h>
#include <lowlevelmonitorconfigurationapi.h>
#include <physicalmonitorenumerationapi.h>

#include "../../src/touch_display.h"

#define VCP_POWER_MODE 0xD6U
#define VCP_POWER_ON   0x01U
#define VCP_POWER_STANDBY 0x04U

typedef struct {
    HMONITOR auxiliary_monitor;
    RECT primary_clip_rect;
    bool has_primary_rect;
} win32_touch_adapter_ctx;

static BOOL CALLBACK enum_primary_cb(HMONITOR mon, HDC hdc, LPRECT rect, LPARAM data) {
    (void)hdc;
    win32_touch_adapter_ctx *ctx = (win32_touch_adapter_ctx *)data;
    if (!ctx || !rect || mon == ctx->auxiliary_monitor) return TRUE;
    if (!ctx->has_primary_rect) {
        ctx->primary_clip_rect = *rect;
        ctx->has_primary_rect = true;
    } else {
        UnionRect(&ctx->primary_clip_rect, &ctx->primary_clip_rect, rect);
    }
    return TRUE;
}

int synapse_touch_win32_apply_power(HMONITOR aux_mon,
                                    const continuity_touch_display *cfg,
                                    bool *used_overlay_fallback) {
    if (!aux_mon || !cfg) return -1;
    if (used_overlay_fallback) *used_overlay_fallback = false;

    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(aux_mon, &count) || count == 0) {
        if (used_overlay_fallback) *used_overlay_fallback = true;
        return 0;
    }

    PHYSICAL_MONITOR *mons = (PHYSICAL_MONITOR *)calloc(count, sizeof(PHYSICAL_MONITOR));
    if (!mons) return -1;
    if (!GetPhysicalMonitorsFromHMONITOR(aux_mon, count, mons)) {
        free(mons);
        if (used_overlay_fallback) *used_overlay_fallback = true;
        return 0;
    }

    bool screen_on = (cfg->power_state == TOUCH_POWER_ACTIVE ||
                      cfg->power_state == TOUCH_POWER_DIMMED);
    DWORD eff_brightness = cfg->brightness;
    if (cfg->power_state == TOUCH_POWER_DIMMED && eff_brightness > 25U) eff_brightness = 25U;
    if (!screen_on) eff_brightness = 0U;

    bool ddc_ok = true;
    for (DWORD i = 0; i < count; ++i) {
        if (!SetVCPFeature(mons[i].hPhysicalMonitor, VCP_POWER_MODE,
                           screen_on ? VCP_POWER_ON : VCP_POWER_STANDBY)) {
            ddc_ok = false;
        }
        if (screen_on) {
            DWORD min_b = 0, cur_b = 0, max_b = 100;
            if (GetMonitorBrightness(mons[i].hPhysicalMonitor, &min_b, &cur_b, &max_b) &&
                max_b > min_b) {
                DWORD scaled = min_b + ((max_b - min_b) * eff_brightness) / 100U;
                if (!SetMonitorBrightness(mons[i].hPhysicalMonitor, scaled)) ddc_ok = false;
            } else {
                ddc_ok = false;
            }
        }
    }

    DestroyPhysicalMonitors(count, mons);
    free(mons);
    if (!ddc_ok && used_overlay_fallback) *used_overlay_fallback = true;
    return 0;
}

int synapse_touch_win32_apply_pointer_barrier(HMONITOR aux_mon,
                                              const continuity_touch_display *cfg) {
    if (!aux_mon || !cfg) return -1;
    if (cfg->pointer_enabled) {
        return ClipCursor(NULL) ? 0 : -1;
    }

    win32_touch_adapter_ctx ctx = {0};
    ctx.auxiliary_monitor = aux_mon;
    EnumDisplayMonitors(NULL, NULL, enum_primary_cb, (LPARAM)&ctx);
    if (!ctx.has_primary_rect) return -1;
    return ClipCursor(&ctx.primary_clip_rect) ? 0 : -1;
}

DWORD synapse_touch_win32_non_activating_exstyle(const continuity_touch_display *cfg) {
    DWORD exstyle = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    if (!cfg || !cfg->keyboard_enabled) {
        /* Guarantees touching the auxiliary dashboard never steals keyboard focus
         * or minimizes fullscreen applications on the primary monitor. */
        exstyle |= WS_EX_NOACTIVATE;
    }
    return exstyle;
}

#endif /* _WIN32 */
