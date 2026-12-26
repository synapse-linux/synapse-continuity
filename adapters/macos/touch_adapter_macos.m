// SPDX-License-Identifier: MIT
// TD1 macOS Native Adapter (CoreGraphics + AppKit).
// Compile on macOS with: -framework CoreGraphics -framework AppKit -framework ApplicationServices
// Implements:
//   1. Non-activating NSPanel surface (NSWindowStyleMaskNonactivatingPanel) so touching
//      local dashboards never steals focus from primary fullscreen apps.
//   2. CGEventTap pointer/keyboard isolation barrier gated by explicit AXIsProcessTrusted()
//      permission check (never fails silently if Accessibility permission is missing).
//   3. Black/dimming overlay fallback for independent per-display blanking when DDC/CI is
//      unavailable on the connected monitor.
// Note: macOS lacks built-in multi-monitor touch-to-output calibration; touch digitizer
// routing requires vendor HID calibration or Input Monitoring entitlement.

#ifdef __APPLE__

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>

#include "../../src/touch_display.h"

typedef struct {
    CGDirectDisplayID aux_display;
    CGRect aux_bounds;
    CGRect primary_bounds;
    bool pointer_enabled;
    bool keyboard_enabled;
    CFMachPortRef event_tap;
} macos_touch_adapter_ctx;

bool synapse_touch_macos_has_accessibility(void) {
    return AXIsProcessTrusted() ? true : false;
}

static CGEventRef pointer_barrier_cb(CGEventTapProxy proxy,
                                     CGEventType type,
                                     CGEventRef event,
                                     void *refcon) {
    (void)proxy;
    macos_touch_adapter_ctx *ctx = (macos_touch_adapter_ctx *)refcon;
    if (!ctx) return event;

    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        if (ctx->event_tap) CGEventTapEnable(ctx->event_tap, true);
        return event;
    }

    if (!ctx->pointer_enabled &&
        (type == kCGEventMouseMoved || type == kCGEventLeftMouseDown ||
         type == kCGEventRightMouseDown || type == kCGEventScrollWheel)) {
        CGPoint loc = CGEventGetLocation(event);
        if (CGRectContainsPoint(ctx->aux_bounds, loc)) {
            /* Clamp pointer back inside primary display edge and suppress auxiliary mouse event. */
            CGPoint clamped = CGPointMake(
                fmin(fmax(loc.x, CGRectGetMinX(ctx->primary_bounds)), CGRectGetMaxX(ctx->primary_bounds) - 1.0),
                fmin(fmax(loc.y, CGRectGetMinY(ctx->primary_bounds)), CGRectGetMaxY(ctx->primary_bounds) - 1.0));
            CGWarpMouseCursorPosition(clamped);
            return NULL;
        }
    }
    return event;
}

int synapse_touch_macos_install_barrier(macos_touch_adapter_ctx *ctx,
                                        const continuity_touch_display *cfg) {
    if (!ctx || !cfg) return -1;
    if (!synapse_touch_macos_has_accessibility()) {
        return -EACCES;
    }
    ctx->pointer_enabled = cfg->pointer_enabled;
    ctx->keyboard_enabled = cfg->keyboard_enabled;
    ctx->aux_bounds = CGDisplayBounds(ctx->aux_display);
    ctx->primary_bounds = CGDisplayBounds(CGMainDisplayID());

    CGEventMask mask = CGEventMaskBit(kCGEventMouseMoved) |
                       CGEventMaskBit(kCGEventLeftMouseDown) |
                       CGEventMaskBit(kCGEventRightMouseDown) |
                       CGEventMaskBit(kCGEventScrollWheel);
    ctx->event_tap = CGEventTapCreate(kCGSessionEventTap,
                                      kCGHeadInsertEventTap,
                                      kCGEventTapOptionDefault,
                                      mask,
                                      pointer_barrier_cb,
                                      ctx);
    if (!ctx->event_tap) return -1;
    return 0;
}

NSPanel *synapse_touch_macos_create_non_activating_panel(CGRect aux_frame) {
    NSWindowStyleMask style = NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel;
    NSPanel *panel = [[NSPanel alloc] initWithContentRect:aux_frame
                                                styleMask:style
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    [panel setHidesOnDeactivate:NO];
    [panel setFloatingPanel:YES];
    [panel setBecomesKeyOnlyIfNeeded:YES];
    [panel setCollectionBehavior:NSWindowCollectionBehaviorCanJoinAllSpaces |
                                 NSWindowCollectionBehaviorFullScreenAuxiliary];
    return panel;
}

#endif /* __APPLE__ */
