// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_TOUCH_ADAPTER_H
#define SYNAPSE_CONTINUITY_TOUCH_ADAPTER_H

#include "touch_display.h"

#include <stdbool.h>
#include <stddef.h>

#define TOUCH_ADAPTER_ACK_TOKEN "synapse-continuity/touch-adapter/v1"
#define TOUCH_ADAPTER_MAX_ACTIONS 8U
#define TOUCH_ADAPTER_MAX_ARGV 10U
#define TOUCH_ADAPTER_ARG_LEN 96U

typedef enum {
    TOUCH_PLATFORM_UNKNOWN = 0,
    TOUCH_PLATFORM_LINUX_WAYLAND = 1,
    TOUCH_PLATFORM_LINUX_X11 = 2,
    TOUCH_PLATFORM_WINDOWS = 3,
    TOUCH_PLATFORM_MACOS = 4
} touch_adapter_platform;

typedef struct {
    bool per_output_power;
    bool hardware_brightness;
    bool dim_overlay_fallback;
    bool touch_output_mapping;
    bool pointer_barrier;
    bool keyboard_isolation;
    bool non_activating_surface;
} touch_adapter_caps;

typedef struct {
    char operation[40];
    char backend[48];
    char status[32];
    char detail[256];
    char argv[TOUCH_ADAPTER_MAX_ARGV][TOUCH_ADAPTER_ARG_LEN];
    size_t argc;
} touch_adapter_action;

typedef struct {
    touch_adapter_platform platform;
    bool native_host;
    bool display_configured;
    bool applied;
    bool dry_run;
    touch_adapter_caps caps;
    touch_adapter_action actions[TOUCH_ADAPTER_MAX_ACTIONS];
    size_t action_count;
} touch_adapter_plan;

const char *continuity_touch_platform_name(touch_adapter_platform plat);
bool continuity_touch_platform_parse(const char *name, touch_adapter_platform *out);
touch_adapter_platform continuity_touch_platform_detect(void);

/* Probe host capabilities for the selected platform (never mutates display state). */
void continuity_touch_adapter_probe(touch_adapter_platform plat, touch_adapter_plan *out);

/* Build a deterministic, shell-free action plan from TD0 touch display state. */
int continuity_touch_adapter_build_plan(const continuity_touch_display *cfg,
                                        touch_adapter_platform plat,
                                        touch_adapter_plan *out);

/* Apply a plan on the native Linux host (or validate dry-run).
 * Real execution requires dry_run == false and explicit ack matching TOUCH_ADAPTER_ACK_TOKEN.
 * Executes allowlisted absolute binaries directly via fork+execv (never /bin/sh). */
int continuity_touch_adapter_apply(touch_adapter_plan *plan, bool dry_run, const char *ack);

/* Emit JSON (synapse.continuity.touch-adapter/v1) or en_US text output. */
void continuity_touch_adapter_print(const touch_adapter_plan *plan, bool json_fmt);

#endif
