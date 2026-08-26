// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#define ENVIRONMENT_LIMIT (64U * 1024U)
#define DISPLAY_NAME_LIMIT 128U
#define PROBE_TIMEOUT_USEC 250000U

const continuity_capability continuity_capabilities[CONTINUITY_CAPABILITY_COUNT] = {
    {"clipboard/v1", "planned"},
    {"files-and-urls/v1", "planned"},
    {"activity-handoff/v1", "planned"},
    {"device-status/v1", "inventory-only"},
    {"notifications/v1", "planned"},
    {"media-control/v1", "planned"},
    {"find-ring/v1", "planned"},
    {"input-sharing/v1", "planned"},
};

static bool executable_in_path(const char *name) {
    const char *path = getenv("PATH");
    if (!path || !*path || strnlen(path, ENVIRONMENT_LIMIT + 1U) > ENVIRONMENT_LIMIT) return false;
    char *copy = strdup(path);
    if (!copy) return false;
    bool found = false;
    char *save = NULL;
    for (char *part = strtok_r(copy, ":", &save); part; part = strtok_r(NULL, ":", &save)) {
        if (!*part) continue;
        size_t needed = strlen(part) + strlen(name) + 2U;
        if (needed > PATH_MAX) continue;
        char candidate[PATH_MAX];
        int written = snprintf(candidate, sizeof(candidate), "%s/%s", part, name);
        if (written < 0 || (size_t)written >= sizeof(candidate)) continue;
        struct stat info;
        if (stat(candidate, &info) == 0 && S_ISREG(info.st_mode) && access(candidate, X_OK) == 0) {
            found = true;
            break;
        }
    }
    free(copy);
    return found;
}

static bool bus_name_owned(sd_bus *bus, const char *name) {
    if (!bus) return false;
    sd_bus_creds *credentials = NULL;
    int result = sd_bus_get_name_creds(bus, name, SD_BUS_CREDS_PID, &credentials);
    sd_bus_creds_unref(credentials);
    return result >= 0;
}

static bool systemd_unit_active(sd_bus *bus, const char *unit) {
    if (!bus) return false;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int result = sd_bus_call_method(bus,
                                    "org.freedesktop.systemd1",
                                    "/org/freedesktop/systemd1",
                                    "org.freedesktop.systemd1.Manager",
                                    "GetUnit",
                                    &error,
                                    &reply,
                                    "s",
                                    unit);
    if (result < 0) {
        sd_bus_error_free(&error);
        sd_bus_message_unref(reply);
        return false;
    }
    const char *object_path = NULL;
    result = sd_bus_message_read(reply, "o", &object_path);
    char *state = NULL;
    if (result >= 0) {
        result = sd_bus_get_property_string(bus,
                                            "org.freedesktop.systemd1",
                                            object_path,
                                            "org.freedesktop.systemd1.Unit",
                                            "ActiveState",
                                            &error,
                                            &state);
    }
    bool active = result >= 0 && state && strcmp(state, "active") == 0;
    free(state);
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    return active;
}

static bool safe_display_name(const char *name) {
    if (!name || !*name || strnlen(name, DISPLAY_NAME_LIMIT + 1U) > DISPLAY_NAME_LIMIT) return false;
    for (const unsigned char *cursor = (const unsigned char *)name; *cursor; cursor++) {
        if (!((*cursor >= 'a' && *cursor <= 'z') || (*cursor >= 'A' && *cursor <= 'Z') ||
              (*cursor >= '0' && *cursor <= '9') || *cursor == '-' || *cursor == '_' || *cursor == '.')) return false;
    }
    return true;
}

static bool wayland_socket_ready(void) {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    const char *display = getenv("WAYLAND_DISPLAY");
    if (!runtime || runtime[0] != '/' || strnlen(runtime, PATH_MAX + 1U) > PATH_MAX || !safe_display_name(display)) return false;
    char path[PATH_MAX];
    int written = snprintf(path, sizeof(path), "%s/%s", runtime, display);
    if (written < 0 || (size_t)written >= sizeof(path)) return false;
    struct stat info;
    return lstat(path, &info) == 0 && S_ISSOCK(info.st_mode) && info.st_uid == getuid();
}

static provider_status make_provider(const char *id,
                                     bool inventory_supported,
                                     bool installed,
                                     bool ready,
                                     const char *state,
                                     const char *reason) {
    provider_status provider = {
        .id = id,
        .inventory_supported = inventory_supported,
        .installed = installed,
        .ready = ready,
        .state = state,
        .reason = reason,
    };
    return provider;
}

void continuity_inventory_probe(continuity_inventory *inventory) {
    memset(inventory, 0, sizeof(*inventory));

    sd_bus *user_bus = NULL;
    if (sd_bus_open_user(&user_bus) >= 0) (void)sd_bus_set_method_call_timeout(user_bus, PROBE_TIMEOUT_USEC);

    bool kde_installed = executable_in_path("kdeconnect-cli");
    bool kde_ready = bus_name_owned(user_bus, "org.kde.kdeconnect");
    inventory->providers[inventory->provider_count++] = make_provider(
        "kdeconnect", true, kde_installed || kde_ready, kde_ready,
        kde_ready ? "available" : (kde_installed ? "installed" : "unavailable"),
        kde_ready ? "session-service-present" : (kde_installed ? "session-service-absent" : "executable-absent"));

    bool deskflow_executable = executable_in_path("deskflow-core") || executable_in_path("deskflow");
    bool deskflow_active = systemd_unit_active(user_bus, "deskflow-continuous.service") ||
                           systemd_unit_active(user_bus, "deskflow.service");
    inventory->providers[inventory->provider_count++] = make_provider(
        "deskflow", true, deskflow_executable || deskflow_active, deskflow_active,
        deskflow_active ? "available" : (deskflow_executable ? "installed" : "unavailable"),
        deskflow_active ? "user-service-active" : (deskflow_executable ? "user-service-inactive" : "executable-absent"));

    bool wayland_ready = wayland_socket_ready();
    inventory->providers[inventory->provider_count++] = make_provider(
        "clipboard-wayland", true, wayland_ready, wayland_ready,
        wayland_ready ? "available" : "unavailable",
        wayland_ready ? "session-socket-present" : "session-socket-absent");

    inventory->providers[inventory->provider_count++] = make_provider(
        "macos-builtins", true, false, false, "not-configured", "adapter-not-implemented");

    sd_bus_unref(user_bus);
}
