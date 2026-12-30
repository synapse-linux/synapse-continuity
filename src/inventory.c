// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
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
    {"clipboard/v1", "partial"},
    {"files-and-urls/v1", "partial"},
    {"activity-handoff/v1", "partial"},
    {"device-status/v1", "partial"},
    {"notifications/v1", "partial"},
    {"media-control/v1", "partial"},
    {"find-ring/v1", "partial"},
    {"input-sharing/v1", "partial"},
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

static bool user_process_running(const char *comm_expected) {
    DIR *proc = opendir("/proc");
    if (!proc) return false;
    uid_t my_uid = getuid();
    bool found = false;
    struct dirent *ent;
    while ((ent = readdir(proc)) != NULL) {
        if (ent->d_name[0] < '1' || ent->d_name[0] > '9') continue;
        char dir_path[64];
        int dn = snprintf(dir_path, sizeof(dir_path), "/proc/%s", ent->d_name);
        if (dn <= 0 || (size_t)dn >= sizeof(dir_path)) continue;
        struct stat st;
        if (stat(dir_path, &st) != 0 || st.st_uid != my_uid) continue;
        char comm_path[80];
        int cn = snprintf(comm_path, sizeof(comm_path), "/proc/%s/comm", ent->d_name);
        if (cn <= 0 || (size_t)cn >= sizeof(comm_path)) continue;
        int fd = open(comm_path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char comm[64];
        ssize_t r = read(fd, comm, sizeof(comm) - 1U);
        close(fd);
        if (r <= 0) continue;
        comm[r] = '\0';
        while (r > 0 && (comm[r - 1] == '\n' || comm[r - 1] == '\r')) comm[--r] = '\0';
        if (strcmp(comm, comm_expected) == 0) {
            found = true;
            break;
        }
    }
    closedir(proc);
    return found;
}

static bool x11_clipboard_ready(void) {
    const char *x11 = getenv("DISPLAY");
    if (!x11 || !*x11 || strnlen(x11, DISPLAY_NAME_LIMIT + 1U) > DISPLAY_NAME_LIMIT) return false;
    for (const unsigned char *c = (const unsigned char *)x11; *c; ++c) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
              (*c >= '0' && *c <= '9') || *c == ':' || *c == '.' || *c == '_' || *c == '-'))
            return false;
    }
    return executable_in_path("xclip") || executable_in_path("xsel");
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
                           systemd_unit_active(user_bus, "deskflow-core-live.service") ||
                           systemd_unit_active(user_bus, "deskflow.service") ||
                           user_process_running("deskflow-core") ||
                           user_process_running("deskflow");
    inventory->providers[inventory->provider_count++] = make_provider(
        "deskflow", true, deskflow_executable || deskflow_active, deskflow_active,
        deskflow_active ? "available" : (deskflow_executable ? "installed" : "unavailable"),
        deskflow_active ? "user-service-active" : (deskflow_executable ? "user-service-inactive" : "executable-absent"));

    bool wayland_ready = wayland_socket_ready();
    bool x11_ready = !wayland_ready && x11_clipboard_ready();
    bool clip_ready = wayland_ready || x11_ready;
    inventory->providers[inventory->provider_count++] = make_provider(
        "clipboard-wayland", true, clip_ready, clip_ready,
        clip_ready ? "available" : "unavailable",
        wayland_ready ? "session-socket-present"
                      : (x11_ready ? "x11-clipboard-present" : "session-socket-absent"));

    inventory->providers[inventory->provider_count++] = make_provider(
        "macos-builtins", true, false, false, "not-configured", "adapter-not-implemented");

    sd_bus_unref(user_bus);
}
