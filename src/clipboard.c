// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <wayland-client.h>

#include "../build/gen/ext-data-control-v1-protocol.h"
#include "../build/gen/wlr-data-control-unstable-v1-protocol.h"

#define DISPLAY_NAME_LIMIT 128U

typedef struct {
    uint32_t ext_manager;
    uint32_t wlr_manager;
    uint32_t seat;
} global_scan;

static void global_handler(void *data, struct wl_registry *registry, uint32_t name,
                           const char *interface, uint32_t version) {
    (void)registry;
    (void)version;
    global_scan *scan = (global_scan *)data;
    if (strcmp(interface, ext_data_control_manager_v1_interface.name) == 0) {
        scan->ext_manager = name;
    } else if (strcmp(interface, zwlr_data_control_manager_v1_interface.name) == 0) {
        scan->wlr_manager = name;
    } else if (strcmp(interface, wl_seat_interface.name) == 0) {
        scan->seat = name;
    }
}

static void global_remove_handler(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = global_handler,
    .global_remove = global_remove_handler,
};

int continuity_clipboard_probe(continuity_clipboard_status *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->protocol, sizeof(out->protocol), "%s", "ext-data-control-v1");

    const char *display = getenv("WAYLAND_DISPLAY");
    if (!display || !*display || strnlen(display, DISPLAY_NAME_LIMIT) >= DISPLAY_NAME_LIMIT) {
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "no-display");
        return 0;
    }

    struct wl_display *wl = wl_display_connect(display);
    if (!wl) {
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "connect-failed");
        return 0;
    }

    global_scan scan;
    memset(&scan, 0, sizeof(scan));
    struct wl_registry *registry = wl_display_get_registry(wl);
    if (!registry) {
        wl_display_disconnect(wl);
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "no-registry");
        return 0;
    }
    wl_registry_add_listener(registry, &registry_listener, &scan);

    /* bounded dispatch: never block forever on a non-compositor socket */
    int fd = wl_display_get_fd(wl);
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += 1;
    for (;;) {
        if (scan.ext_manager != 0 || scan.wlr_manager != 0) break;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > deadline.tv_sec) break;
        struct pollfd pfd = {.fd = fd, .events = POLLIN, .revents = 0};
        int r = poll(&pfd, 1, 50);
        if (r <= 0) break;
        if (wl_display_dispatch(wl) < 0) break;
    }

    if (scan.ext_manager == 0 && scan.wlr_manager == 0) {
        wl_display_disconnect(wl);
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "no-data-control-manager");
        return 0;
    }

    if (scan.ext_manager != 0) {
        snprintf(out->protocol, sizeof(out->protocol), "%s", "ext-data-control-v1");
    } else {
        snprintf(out->protocol, sizeof(out->protocol), "%s", "wlr-data-control-unstable-v1");
    }

    struct ext_data_control_manager_v1 *manager = NULL;
    struct wl_seat *seat = NULL;
    if (scan.ext_manager != 0) {
        manager = wl_registry_bind(registry, scan.ext_manager, &ext_data_control_manager_v1_interface, 1);
        if (scan.seat != 0) seat = wl_registry_bind(registry, scan.seat, &wl_seat_interface, 1);
    }

    if (!manager) {
        /* only the wlr adapter is present: report it as the compatibility adapter */
        out->ready = true;
        snprintf(out->reason, sizeof(out->reason), "%s", "wlr-adapter-available");
        wl_display_disconnect(wl);
        return 0;
    }

    struct ext_data_control_device_v1 *device = NULL;
    if (seat) {
        device = ext_data_control_manager_v1_get_data_device(manager, seat);
        if (!device) {
            wl_display_disconnect(wl);
            out->ready = false;
            snprintf(out->reason, sizeof(out->reason), "%s", "device-failed");
            return 0;
        }
    }

    out->ready = true;
    snprintf(out->reason, sizeof(out->reason), "%s", "manager-bound");
    if (device) ext_data_control_device_v1_destroy(device);
    if (manager) ext_data_control_manager_v1_destroy(manager);
    if (seat) wl_seat_destroy(seat);
    wl_display_disconnect(wl);
    return 0;
}

int continuity_print_clipboard(const continuity_clipboard_status *out, output_format format) {
    if (!out) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.clipboard/v1\",\"ready\":%s,\"protocol\":\"%s\",\"reason\":\"%s\"}\n",
               out->ready ? "true" : "false", out->protocol, out->reason);
        return 0;
    }
    printf("clipboard backend: %s\n", out->ready ? "ready" : "not ready");
    printf("protocol: %s\n", out->protocol);
    printf("reason: %s\n", out->reason);
    return 0;
}
