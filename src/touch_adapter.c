// SPDX-License-Identifier: MIT
// TD1: Cross-platform touch auxiliary display adapter contract, Linux Wayland/X11
// implementation, and deterministic Windows/macOS policy planners.
// Zero shell execution: only allowlisted absolute binaries invoked via fork+execv.

#define _GNU_SOURCE

#include "touch_adapter.h"

#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define TD_ADAPTER_SCHEMA "synapse.continuity.touch-adapter/v1"

static void copy_trunc(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strnlen(src, cap - 1U);
    memcpy(dst, src, len);
    dst[len] = '\0';
}

const char *continuity_touch_platform_name(touch_adapter_platform plat) {
    switch (plat) {
    case TOUCH_PLATFORM_LINUX_WAYLAND: return "linux-wayland";
    case TOUCH_PLATFORM_LINUX_X11:     return "linux-x11";
    case TOUCH_PLATFORM_WINDOWS:       return "windows";
    case TOUCH_PLATFORM_MACOS:         return "macos";
    case TOUCH_PLATFORM_UNKNOWN:
    default:                           return "unknown";
    }
}

bool continuity_touch_platform_parse(const char *name, touch_adapter_platform *out) {
    if (!name || !out) return false;
    if (strcmp(name, "linux-wayland") == 0) { *out = TOUCH_PLATFORM_LINUX_WAYLAND; return true; }
    if (strcmp(name, "linux-x11") == 0)     { *out = TOUCH_PLATFORM_LINUX_X11; return true; }
    if (strcmp(name, "windows") == 0)       { *out = TOUCH_PLATFORM_WINDOWS; return true; }
    if (strcmp(name, "macos") == 0)         { *out = TOUCH_PLATFORM_MACOS; return true; }
    return false;
}

static bool is_allowlisted_tool(const char *tool) {
    return tool &&
           (strcmp(tool, "hyprctl") == 0 ||
            strcmp(tool, "wlr-randr") == 0 ||
            strcmp(tool, "xrandr") == 0 ||
            strcmp(tool, "xinput") == 0 ||
            strcmp(tool, "ddcutil") == 0);
}

static bool resolve_tool_path(const char *tool, char *out_path, size_t cap) {
    if (!is_allowlisted_tool(tool) || !out_path || cap < 16U) return false;

    const char *override_dir = getenv("SYNAPSE_TOUCH_BIN_DIR");
    if (override_dir && override_dir[0] == '/') {
        int n = snprintf(out_path, cap, "%s/%s", override_dir, tool);
        if (n > 0 && (size_t)n < cap && access(out_path, X_OK) == 0) {
            return true;
        }
        return false;
    }

    static const char *const dirs[] = {"/usr/bin", "/usr/local/bin", "/bin"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        int n = snprintf(out_path, cap, "%s/%s", dirs[i], tool);
        if (n > 0 && (size_t)n < cap && access(out_path, X_OK) == 0) {
            return true;
        }
    }
    return false;
}

static bool host_is_linux_platform(touch_adapter_platform plat) {
#if defined(__linux__)
    return plat == TOUCH_PLATFORM_LINUX_WAYLAND || plat == TOUCH_PLATFORM_LINUX_X11;
#else
    (void)plat;
    return false;
#endif
}

touch_adapter_platform continuity_touch_platform_detect(void) {
    const char *forced = getenv("SYNAPSE_TOUCH_PLATFORM");
    touch_adapter_platform parsed = TOUCH_PLATFORM_UNKNOWN;
    if (forced && continuity_touch_platform_parse(forced, &parsed)) {
        return parsed;
    }
#if defined(__linux__)
    const char *wl = getenv("WAYLAND_DISPLAY");
    if (wl && *wl) return TOUCH_PLATFORM_LINUX_WAYLAND;
    const char *x11 = getenv("DISPLAY");
    if (x11 && *x11) return TOUCH_PLATFORM_LINUX_X11;
    return TOUCH_PLATFORM_LINUX_WAYLAND;
#elif defined(_WIN32)
    return TOUCH_PLATFORM_WINDOWS;
#elif defined(__APPLE__)
    return TOUCH_PLATFORM_MACOS;
#else
    return TOUCH_PLATFORM_UNKNOWN;
#endif
}

static touch_adapter_action *push_action(touch_adapter_plan *plan,
                                         const char *op,
                                         const char *backend,
                                         const char *status,
                                         const char *detail) {
    if (!plan || plan->action_count >= TOUCH_ADAPTER_MAX_ACTIONS) return NULL;
    touch_adapter_action *act = &plan->actions[plan->action_count++];
    memset(act, 0, sizeof(*act));
    copy_trunc(act->operation, sizeof(act->operation), op);
    copy_trunc(act->backend, sizeof(act->backend), backend);
    copy_trunc(act->status, sizeof(act->status), status);
    copy_trunc(act->detail, sizeof(act->detail), detail);
    return act;
}

static void action_add_arg(touch_adapter_action *act, const char *arg) {
    if (!act || !arg || act->argc >= TOUCH_ADAPTER_MAX_ARGV) return;
    copy_trunc(act->argv[act->argc], TOUCH_ADAPTER_ARG_LEN, arg);
    act->argc++;
}

void continuity_touch_adapter_probe(touch_adapter_platform plat, touch_adapter_plan *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->platform = plat;
    out->native_host = host_is_linux_platform(plat);
    out->caps.dim_overlay_fallback = true;

    char tool_path[256];
    if (plat == TOUCH_PLATFORM_LINUX_WAYLAND) {
        bool has_hypr = resolve_tool_path("hyprctl", tool_path, sizeof(tool_path)) &&
                        (getenv("HYPRLAND_INSTANCE_SIGNATURE") != NULL ||
                         getenv("SYNAPSE_TOUCH_BIN_DIR") != NULL);
        bool has_wlr = resolve_tool_path("wlr-randr", tool_path, sizeof(tool_path));
        bool has_ddc = resolve_tool_path("ddcutil", tool_path, sizeof(tool_path));
        out->caps.per_output_power = has_hypr || has_wlr;
        out->caps.hardware_brightness = has_ddc;
        out->caps.touch_output_mapping = has_hypr || true; /* compositor / libinput mapping */
        out->caps.pointer_barrier = true;
        out->caps.keyboard_isolation = true;
        out->caps.non_activating_surface = true; /* layer-shell keyboard_interactivity=none */
    } else if (plat == TOUCH_PLATFORM_LINUX_X11) {
        bool has_xrandr = resolve_tool_path("xrandr", tool_path, sizeof(tool_path));
        bool has_xinput = resolve_tool_path("xinput", tool_path, sizeof(tool_path));
        bool has_ddc = resolve_tool_path("ddcutil", tool_path, sizeof(tool_path));
        out->caps.per_output_power = has_xrandr;
        out->caps.hardware_brightness = has_ddc || has_xrandr;
        out->caps.touch_output_mapping = has_xinput;
        out->caps.pointer_barrier = true;  /* XFixesCreatePointerBarrier */
        out->caps.keyboard_isolation = true;
        out->caps.non_activating_surface = true; /* _NET_WM_STATE / WM_HINTS input=false */
    } else if (plat == TOUCH_PLATFORM_WINDOWS) {
        out->caps.per_output_power = true;       /* Dxva2 VCP 0xD6 + black overlay fallback */
        out->caps.hardware_brightness = true;    /* Dxva2 SetMonitorBrightness */
        out->caps.touch_output_mapping = true;   /* GetPointerDeviceRects / HID binding */
        out->caps.pointer_barrier = true;        /* ClipCursor on primary monitor rect */
        out->caps.keyboard_isolation = true;
        out->caps.non_activating_surface = true; /* WS_EX_NOACTIVATE */
    } else if (plat == TOUCH_PLATFORM_MACOS) {
        out->caps.per_output_power = true;       /* DDC/CI + black overlay fallback */
        out->caps.hardware_brightness = true;    /* DDC/CI VCP 0x10 */
        out->caps.touch_output_mapping = false;  /* macOS HID touch requires vendor/user-space calibration */
        out->caps.pointer_barrier = true;        /* CGEventTap (requires Accessibility) */
        out->caps.keyboard_isolation = true;     /* CGEventTap + non-activating NSPanel */
        out->caps.non_activating_surface = true; /* NSWindowStyleMaskNonactivatingPanel */
    }
}

int continuity_touch_adapter_build_plan(const continuity_touch_display *cfg,
                                        touch_adapter_platform plat,
                                        touch_adapter_plan *out) {
    if (!cfg || !out) return -1;
    continuity_touch_adapter_probe(plat, out);
    out->display_configured = cfg->configured;
    if (!cfg->configured) return 0;

    bool screen_on = (cfg->power_state == TOUCH_POWER_ACTIVE || cfg->power_state == TOUCH_POWER_DIMMED);
    unsigned eff_brightness = cfg->brightness;
    if (cfg->power_state == TOUCH_POWER_DIMMED && eff_brightness > 25U) {
        eff_brightness = 25U;
    } else if (!screen_on) {
        eff_brightness = 0U;
    }

    char num_buf[32];
    char tool_path[256];

    if (plat == TOUCH_PLATFORM_LINUX_WAYLAND) {
        bool has_hypr = resolve_tool_path("hyprctl", tool_path, sizeof(tool_path)) &&
                        (getenv("HYPRLAND_INSTANCE_SIGNATURE") != NULL ||
                         getenv("SYNAPSE_TOUCH_BIN_DIR") != NULL);
        bool has_wlr = resolve_tool_path("wlr-randr", tool_path, sizeof(tool_path));
        bool has_ddc = resolve_tool_path("ddcutil", tool_path, sizeof(tool_path));

        if (has_hypr) {
            touch_adapter_action *a = push_action(
                out, "set_power", "hyprctl", "ready",
                screen_on ? "enable auxiliary output DPMS independently of primary"
                          : "suspend auxiliary output DPMS independently of primary");
            action_add_arg(a, "hyprctl");
            action_add_arg(a, "dispatch");
            action_add_arg(a, "dpms");
            action_add_arg(a, screen_on ? "on" : "off");
            action_add_arg(a, cfg->id);
        } else if (has_wlr) {
            touch_adapter_action *a = push_action(
                out, "set_power", "wlr-randr", "ready",
                screen_on ? "power on auxiliary Wayland output"
                          : "power off auxiliary Wayland output");
            action_add_arg(a, "wlr-randr");
            action_add_arg(a, "--output");
            action_add_arg(a, cfg->id);
            action_add_arg(a, screen_on ? "--on" : "--off");
        } else {
            push_action(out, "set_power", "wayland-overlay", "fallback-overlay",
                        "no compositor DPMS helper detected; use black overlay blanking on auxiliary output");
        }

        if (has_ddc) {
            snprintf(num_buf, sizeof(num_buf), "%u", eff_brightness);
            touch_adapter_action *b = push_action(
                out, "set_brightness", "ddcutil", "ready",
                "set hardware backlight via DDC/CI VCP 0x10 on auxiliary monitor");
            action_add_arg(b, "ddcutil");
            action_add_arg(b, "--terse");
            action_add_arg(b, "setvcp");
            action_add_arg(b, "10");
            action_add_arg(b, num_buf);
        } else {
            push_action(out, "set_brightness", "wayland-overlay", "fallback-overlay",
                        "ddcutil unavailable; apply software dimming overlay on auxiliary output");
        }

        if (has_hypr) {
            char kv[128];
            snprintf(kv, sizeof(kv), "input:touchdevice:output");
            touch_adapter_action *t = push_action(
                out, "map_touch_output", "hyprctl", "ready",
                "bind touch digitizer exclusively to auxiliary output");
            action_add_arg(t, "hyprctl");
            action_add_arg(t, "keyword");
            action_add_arg(t, kv);
            action_add_arg(t, cfg->id);
        } else {
            push_action(out, "map_touch_output", "libinput-udev", "ready",
                        "bind touch device to auxiliary output via compositor/udev output mapping");
        }

        push_action(out, "enforce_pointer_barrier", "wayland-compositor", "ready",
                    cfg->pointer_enabled
                        ? "pointer lease active: allow pointer entry onto auxiliary output until lease expiry"
                        : "touch-only default: confine pointer to primary outputs (deny auxiliary entry)");
        push_action(out, "enforce_keyboard_isolation", "wayland-layer-shell", "ready",
                    cfg->keyboard_enabled
                        ? "keyboard lease active: allow keyboard focus on auxiliary surface until lease expiry"
                        : "touch-only default: set keyboard_interactivity=none on auxiliary surface");
        push_action(out, "configure_non_activating_surface", "wayland-layer-shell", "ready",
                    "render auxiliary surface without stealing focus from primary fullscreen apps");
        return 0;
    }

    if (plat == TOUCH_PLATFORM_LINUX_X11) {
        bool has_xrandr = resolve_tool_path("xrandr", tool_path, sizeof(tool_path));
        bool has_xinput = resolve_tool_path("xinput", tool_path, sizeof(tool_path));
        bool has_ddc = resolve_tool_path("ddcutil", tool_path, sizeof(tool_path));

        if (has_xrandr) {
            touch_adapter_action *a = push_action(
                out, "set_power", "xrandr", "ready",
                screen_on ? "enable auxiliary X11 output independently"
                          : "power off auxiliary X11 output independently");
            action_add_arg(a, "xrandr");
            action_add_arg(a, "--output");
            action_add_arg(a, cfg->id);
            action_add_arg(a, screen_on ? "--auto" : "--off");
        } else {
            push_action(out, "set_power", "x11-overlay", "fallback-overlay",
                        "xrandr unavailable; use black overlay on auxiliary X11 output");
        }

        if (has_ddc) {
            snprintf(num_buf, sizeof(num_buf), "%u", eff_brightness);
            touch_adapter_action *b = push_action(
                out, "set_brightness", "ddcutil", "ready",
                "set hardware backlight via DDC/CI VCP 0x10");
            action_add_arg(b, "ddcutil");
            action_add_arg(b, "--terse");
            action_add_arg(b, "setvcp");
            action_add_arg(b, "10");
            action_add_arg(b, num_buf);
        } else if (has_xrandr) {
            snprintf(num_buf, sizeof(num_buf), "%.2f", (double)eff_brightness / 100.0);
            touch_adapter_action *b = push_action(
                out, "set_brightness", "xrandr", "ready",
                "set software gamma brightness on auxiliary X11 output");
            action_add_arg(b, "xrandr");
            action_add_arg(b, "--output");
            action_add_arg(b, cfg->id);
            action_add_arg(b, "--brightness");
            action_add_arg(b, num_buf);
        } else {
            push_action(out, "set_brightness", "x11-overlay", "fallback-overlay",
                        "no DDC/CI or xrandr available; use software dimming overlay");
        }

        if (has_xinput) {
            touch_adapter_action *t = push_action(
                out, "map_touch_output", "xinput", "ready",
                "map touch digitizer matrix strictly to auxiliary X11 output");
            action_add_arg(t, "xinput");
            action_add_arg(t, "map-to-output");
            action_add_arg(t, cfg->touch_device_id);
            action_add_arg(t, cfg->id);
        } else {
            push_action(out, "map_touch_output", "xinput", "unsupported",
                        "xinput not found; touch-to-output mapping requires xinput on X11");
        }

        push_action(out, "enforce_pointer_barrier", "x11-xfixes", "ready",
                    cfg->pointer_enabled
                        ? "pointer lease active: release XFixes pointer barrier on auxiliary edge"
                        : "touch-only default: install XFixes pointer barrier isolating auxiliary output");
        push_action(out, "enforce_keyboard_isolation", "x11-icccm", "ready",
                    cfg->keyboard_enabled
                        ? "keyboard lease active: permit WM_HINTS input focus until lease expiry"
                        : "touch-only default: set WM_HINTS input=False to prevent keyboard focus steal");
        push_action(out, "configure_non_activating_surface", "x11-ewmh", "ready",
                    "set non-activating EWMH window flags so fullscreen primary apps stay focused");
        return 0;
    }

    if (plat == TOUCH_PLATFORM_WINDOWS) {
        push_action(out, "set_power", "win32-dxva2", "ready",
                    screen_on ? "Dxva2 SetVCPFeature(0xD6, 0x01) power ON with overlay fallback"
                              : "Dxva2 SetVCPFeature(0xD6, 0x04) standby with black overlay fallback");
        push_action(out, "set_brightness", "win32-dxva2", "ready",
                    "Dxva2 SetMonitorBrightness on auxiliary HMONITOR (alpha overlay fallback if unsupported)");
        push_action(out, "map_touch_output", "win32-hid-pointer", "ready",
                    "bind touch HID digitizer to auxiliary display rectangle via Windows pointer device mapping");
        push_action(out, "enforce_pointer_barrier", "win32-clipcursor", "ready",
                    cfg->pointer_enabled
                        ? "pointer lease active: release ClipCursor restriction until lease expiry"
                        : "touch-only default: ClipCursor to primary monitor union rect (block mouse entry)");
        push_action(out, "enforce_keyboard_isolation", "win32-noactivate", "ready",
                    cfg->keyboard_enabled
                        ? "keyboard lease active: allow foreground activation on auxiliary window until expiry"
                        : "touch-only default: enforce WS_EX_NOACTIVATE and reject WM_MOUSEACTIVATE");
        push_action(out, "configure_non_activating_surface", "win32-noactivate", "ready",
                    "WS_EX_NOACTIVATE | WS_EX_TOPMOST host surface prevents focus steal from fullscreen games");
        return 0;
    }

    if (plat == TOUCH_PLATFORM_MACOS) {
        push_action(out, "set_power", "macos-ddc", "ready",
                    screen_on ? "DDC/CI VCP 0xD6 ON with black overlay fallback on auxiliary CGDirectDisplayID"
                              : "DDC/CI VCP 0xD6 standby with black overlay fallback on auxiliary CGDirectDisplayID");
        push_action(out, "set_brightness", "macos-ddc", "ready",
                    "DDC/CI VCP 0x10 brightness with software overlay dimming fallback");
        push_action(out, "map_touch_output", "macos-hid-touch", "requires-permission",
                    "macOS lacks built-in multi-monitor touch calibration; requires Input Monitoring / HID mapping");
        push_action(out, "enforce_pointer_barrier", "macos-cgeventtap", "requires-permission",
                    cfg->pointer_enabled
                        ? "pointer lease active: pass pointer events in auxiliary display bounds until expiry"
                        : "touch-only default: CGEventTap clamps/drops pointer entry (requires AXIsProcessTrusted)");
        push_action(out, "enforce_keyboard_isolation", "macos-cgeventtap", "requires-permission",
                    cfg->keyboard_enabled
                        ? "keyboard lease active: allow keyboard events on auxiliary panel until expiry"
                        : "touch-only default: keep auxiliary NSPanel non-key and block keyboard focus");
        push_action(out, "configure_non_activating_surface", "macos-nspanel", "ready",
                    "NSWindowStyleMaskNonactivatingPanel prevents stealing focus from primary fullscreen apps");
        return 0;
    }

    return -1;
}

static bool arg_safe(const char *s) {
    if (!s || !*s) return false;
    for (const char *p = s; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20U || c == 0x7FU) return false;
    }
    return true;
}

static int exec_allowlisted(const char *tool, char *const argv[]) {
    char abs_path[256];
    if (!resolve_tool_path(tool, abs_path, sizeof(abs_path))) return -1;

    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execv(abs_path, argv);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

int continuity_touch_adapter_apply(touch_adapter_plan *plan, bool dry_run, const char *ack) {
    if (!plan || !plan->display_configured) return -1;
    plan->dry_run = dry_run;
    plan->applied = false;

    if (dry_run) {
        for (size_t i = 0; i < plan->action_count; ++i) {
            if (strcmp(plan->actions[i].status, "ready") == 0) {
                copy_trunc(plan->actions[i].status, sizeof(plan->actions[i].status), "dry-run");
            }
        }
        return 0;
    }

    if (!plan->native_host) return -1;
    if (!ack || strcmp(ack, TOUCH_ADAPTER_ACK_TOKEN) != 0) return -1;

    bool all_ok = true;
    for (size_t i = 0; i < plan->action_count; ++i) {
        touch_adapter_action *act = &plan->actions[i];
        if (strcmp(act->status, "ready") != 0 || act->argc == 0U) continue;
        if (!is_allowlisted_tool(act->argv[0])) {
            copy_trunc(act->status, sizeof(act->status), "failed");
            all_ok = false;
            continue;
        }
        char *exec_argv[TOUCH_ADAPTER_MAX_ARGV + 1U];
        bool ok_args = true;
        for (size_t k = 0; k < act->argc; ++k) {
            if (!arg_safe(act->argv[k])) {
                ok_args = false;
                break;
            }
            exec_argv[k] = act->argv[k];
        }
        exec_argv[act->argc] = NULL;
        if (!ok_args || exec_allowlisted(act->argv[0], exec_argv) != 0) {
            copy_trunc(act->status, sizeof(act->status), "failed");
            all_ok = false;
        } else {
            copy_trunc(act->status, sizeof(act->status), "applied");
        }
    }
    plan->applied = all_ok;
    return all_ok ? 0 : -1;
}

void continuity_touch_adapter_print(const touch_adapter_plan *plan, bool json_fmt) {
    if (!plan) return;
    if (!json_fmt) {
        printf("touch-adapter: platform=%s native_host=%s configured=%s dry_run=%s applied=%s\n",
               continuity_touch_platform_name(plan->platform),
               plan->native_host ? "true" : "false",
               plan->display_configured ? "true" : "false",
               plan->dry_run ? "true" : "false",
               plan->applied ? "true" : "false");
        printf("  caps: power=%s hw_brightness=%s overlay_fallback=%s touch_map=%s pointer_barrier=%s kb_isolation=%s non_activating=%s\n",
               plan->caps.per_output_power ? "true" : "false",
               plan->caps.hardware_brightness ? "true" : "false",
               plan->caps.dim_overlay_fallback ? "true" : "false",
               plan->caps.touch_output_mapping ? "true" : "false",
               plan->caps.pointer_barrier ? "true" : "false",
               plan->caps.keyboard_isolation ? "true" : "false",
               plan->caps.non_activating_surface ? "true" : "false");
        for (size_t i = 0; i < plan->action_count; ++i) {
            printf("  - [%s] %s (%s): %s\n",
                   plan->actions[i].status,
                   plan->actions[i].operation,
                   plan->actions[i].backend,
                   plan->actions[i].detail);
        }
        return;
    }

    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(TD_ADAPTER_SCHEMA));
    json_object_object_add(root, "platform", json_object_new_string(continuity_touch_platform_name(plan->platform)));
    json_object_object_add(root, "nativeHost", json_object_new_boolean(plan->native_host));
    json_object_object_add(root, "displayConfigured", json_object_new_boolean(plan->display_configured));
    json_object_object_add(root, "dryRun", json_object_new_boolean(plan->dry_run));
    json_object_object_add(root, "applied", json_object_new_boolean(plan->applied));

    json_object *caps = json_object_new_object();
    json_object_object_add(caps, "perOutputPower", json_object_new_boolean(plan->caps.per_output_power));
    json_object_object_add(caps, "hardwareBrightness", json_object_new_boolean(plan->caps.hardware_brightness));
    json_object_object_add(caps, "dimOverlayFallback", json_object_new_boolean(plan->caps.dim_overlay_fallback));
    json_object_object_add(caps, "touchOutputMapping", json_object_new_boolean(plan->caps.touch_output_mapping));
    json_object_object_add(caps, "pointerBarrier", json_object_new_boolean(plan->caps.pointer_barrier));
    json_object_object_add(caps, "keyboardIsolation", json_object_new_boolean(plan->caps.keyboard_isolation));
    json_object_object_add(caps, "nonActivatingSurface", json_object_new_boolean(plan->caps.non_activating_surface));
    json_object_object_add(root, "capabilities", caps);

    json_object *acts = json_object_new_array();
    for (size_t i = 0; i < plan->action_count; ++i) {
        const touch_adapter_action *act = &plan->actions[i];
        json_object *item = json_object_new_object();
        json_object_object_add(item, "operation", json_object_new_string(act->operation));
        json_object_object_add(item, "backend", json_object_new_string(act->backend));
        json_object_object_add(item, "status", json_object_new_string(act->status));
        json_object_object_add(item, "detail", json_object_new_string(act->detail));
        if (act->argc > 0U) {
            json_object *argv_arr = json_object_new_array();
            for (size_t k = 0; k < act->argc; ++k) {
                json_object_array_add(argv_arr, json_object_new_string(act->argv[k]));
            }
            json_object_object_add(item, "argv", argv_arr);
        }
        json_object_array_add(acts, item);
    }
    json_object_object_add(root, "actions", acts);

    const char *text = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (text) printf("%s\n", text);
    json_object_put(root);
}
