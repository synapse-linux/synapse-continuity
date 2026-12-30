// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <linux/memfd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-data-control-v1-protocol.h"
#include "wlr-data-control-unstable-v1-protocol.h"

#define DISPLAY_NAME_LIMIT 128U
#define CLIPBOARD_MIME_LIMIT 64U
#define CLIPBOARD_MAX_PAYLOAD (16U * 1024U * 1024U)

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

static bool scan_ext_ready(void *data);

static int memfd_create_unsealed(void) {
#ifdef __linux__
    return (int)syscall(SYS_memfd_create, "synapse-continuity", MFD_ALLOW_SEALING);
#else
    return -1;
#endif
}

static int memfd_seal(int fd) {
    return fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK);
}

static ssize_t clipboard_read_retry(int fd, void *buffer, size_t capacity) {
    for (;;) {
        ssize_t received = read(fd, buffer, capacity);
        if (received < 0 && errno == EINTR) continue;
        return received;
    }
}

static int clipboard_write_all(int fd, const void *buffer, size_t length) {
    const uint8_t *bytes = (const uint8_t *)buffer;
    size_t offset = 0;
    while (offset < length) {
        ssize_t written = write(fd, bytes + offset, length - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return -1;
        offset += (size_t)written;
    }
    return 0;
}

int continuity_clipboard_load_file(const char *path, int *fd_out, uint64_t *len_out) {
    if (!path || !fd_out || !len_out) return -1;
    int fd = memfd_create_unsealed();
    if (fd < 0) return -1;
    int in = open(path, O_RDONLY);
    if (in < 0) {
        close(fd);
        return -1;
    }
    uint64_t total = 0;
    char buf[4096];
    for (;;) {
        ssize_t r = clipboard_read_retry(in, buf, sizeof(buf));
        if (r < 0) {
            close(in);
            close(fd);
            return -1;
        }
        if (r == 0) break;
        if (total + (uint64_t)r > CLIPBOARD_MAX_PAYLOAD) {
            close(in);
            close(fd);
            return -1;
        }
        if (clipboard_write_all(fd, buf, (size_t)r) != 0) {
            close(in);
            close(fd);
            return -1;
        }
        total += (uint64_t)r;
    }
    close(in);
    if (memfd_seal(fd) != 0) {
        close(fd);
        return -1;
    }
    *fd_out = fd;
    *len_out = total;
    return 0;
}

int continuity_clipboard_payload_create(const void *payload, size_t length, int *fd_out,
                                        uint64_t *len_out) {
    if (!payload || length == 0U || length > CLIPBOARD_MAX_PAYLOAD || !fd_out || !len_out)
        return -1;
    int fd = memfd_create_unsealed();
    if (fd < 0) return -1;
    if (clipboard_write_all(fd, payload, length) != 0 || memfd_seal(fd) != 0) {
        close(fd);
        return -1;
    }
    *fd_out = fd;
    *len_out = (uint64_t)length;
    return 0;
}

int continuity_clipboard_write_bytes(const char *mime, const void *payload, size_t length,
                                     continuity_clipboard_status *out) {
    int fd = -1;
    uint64_t total = 0U;
    if (continuity_clipboard_payload_create(payload, length, &fd, &total) != 0) return -1;
    int rc = continuity_clipboard_write(mime, fd, total, out);
    close(fd);
    return rc;
}

int continuity_clipboard_copy(int src, uint64_t len, int dst) {
    char buf[4096];
    uint64_t remaining = len;
    if (lseek(src, 0, SEEK_SET) < 0) return -1;
    while (remaining > 0) {
        size_t chunk = (remaining < sizeof(buf)) ? (size_t)remaining : sizeof(buf);
        ssize_t r = clipboard_read_retry(src, buf, chunk);
        if (r <= 0) return -1;
        if (clipboard_write_all(dst, buf, (size_t)r) != 0) return -1;
        remaining -= (uint64_t)r;
    }
    return 0;
}

/* ---- write path ---- */

/* libwayland creates a proxy for every new_id event, and ext-data-control makes
 * the client responsible for the offer objects it introduces: an offer is valid
 * until a new offer or NULL is received, and the client must destroy the
 * previous one. A seat with a clipboard manager keeps announcing offers, so an
 * unreclaimed offer proxy is a leak on every clipboard operation, not just on
 * the paths that consume data. */
typedef struct {
    struct ext_data_control_offer_v1 *pending;
    struct ext_data_control_offer_v1 *selection;
    struct ext_data_control_offer_v1 *primary;
} offer_lifecycle;

static void reclaim_offer(struct ext_data_control_offer_v1 **slot) {
    if (*slot) {
        ext_data_control_offer_v1_destroy(*slot);
        *slot = NULL;
    }
}

static void offers_release(offer_lifecycle *offers) {
    if (!offers) return;
    reclaim_offer(&offers->pending);
    reclaim_offer(&offers->selection);
    reclaim_offer(&offers->primary);
}

static void offer_introduced(offer_lifecycle *offers, struct ext_data_control_offer_v1 *offer) {
    /* A second introduction without a selection means the earlier offer was
     * never adopted, so it is reclaimed here. */
    reclaim_offer(&offers->pending);
    offers->pending = offer;
}

static void offer_selected(offer_lifecycle *offers, struct ext_data_control_offer_v1 *offer,
                           bool primary) {
    struct ext_data_control_offer_v1 **slot = primary ? &offers->primary : &offers->selection;
    if (*slot && *slot != offer) reclaim_offer(slot);
    *slot = offer;
    /* The introduced object is now the current selection; the slot owns it. */
    if (offers->pending == offer) offers->pending = NULL;
}

typedef struct {
    int source_fd;
    uint64_t payload_len;
    bool send_seen;
    bool send_failed;
    bool cancelled;
    offer_lifecycle offers;
} write_ctx;

static void source_send_handler(void *data, struct ext_data_control_source_v1 *source,
                                const char *mime_type, int fd) {
    (void)source;
    (void)mime_type;
    write_ctx *ctx = (write_ctx *)data;
    if (continuity_clipboard_copy(ctx->source_fd, ctx->payload_len, fd) != 0)
        ctx->send_failed = true;
    close(fd);
    ctx->send_seen = true;
}

static void source_cancelled_handler(void *data, struct ext_data_control_source_v1 *source) {
    (void)source;
    write_ctx *ctx = (write_ctx *)data;
    ctx->cancelled = true;
}

static const struct ext_data_control_source_v1_listener source_listener = {
    .send = source_send_handler,
    .cancelled = source_cancelled_handler,
};

/* ---- read path ---- */

typedef struct {
    int receive_fd;
    char mime[CLIPBOARD_MIME_LIMIT];
    bool offer_seen;
    bool selection_seen;
    offer_lifecycle offers;
} read_ctx;

static void offer_offer_handler(void *data, struct ext_data_control_offer_v1 *offer, const char *mime_type) {
    (void)offer;
    (void)mime_type;
    read_ctx *ctx = (read_ctx *)data;
    ctx->offer_seen = true;
}

static const struct ext_data_control_offer_v1_listener offer_listener = {
    .offer = offer_offer_handler,
};

static void device_data_offer_handler(void *data, struct ext_data_control_device_v1 *device,
                                      struct ext_data_control_offer_v1 *offer) {
    (void)device;
    read_ctx *ctx = (read_ctx *)data;
    offer_introduced(&ctx->offers, offer);
    (void)ext_data_control_offer_v1_add_listener(offer, &offer_listener, ctx);
}

static void device_selection_handler(void *data, struct ext_data_control_device_v1 *device,
                                     struct ext_data_control_offer_v1 *offer) {
    (void)device;
    read_ctx *ctx = (read_ctx *)data;
    ctx->selection_seen = true;
    offer_selected(&ctx->offers, offer, false);
    if (offer && ctx->receive_fd < 0) {
        ctx->receive_fd = memfd_create_unsealed();
        if (ctx->receive_fd >= 0)
            ext_data_control_offer_v1_receive(offer, ctx->mime[0] ? ctx->mime : "text/plain", ctx->receive_fd);
    }
}

static void device_finished_handler(void *data, struct ext_data_control_device_v1 *device) {
    read_ctx *ctx = (read_ctx *)data;
    (void)device;
    if (ctx) offers_release(&ctx->offers);
}

static void device_primary_selection_handler(void *data, struct ext_data_control_device_v1 *device,
                                             struct ext_data_control_offer_v1 *offer) {
    read_ctx *ctx = (read_ctx *)data;
    (void)device;
    /* The read path consumes the regular selection; a primary offer is still
     * introduced by the compositor and still has to be reclaimed. */
    if (ctx) offer_selected(&ctx->offers, offer, true);
}

static const struct ext_data_control_device_v1_listener device_listener = {
    .data_offer = device_data_offer_handler,
    .selection = device_selection_handler,
    .finished = device_finished_handler,
    .primary_selection = device_primary_selection_handler,
};


static void write_device_offer(void *data, struct ext_data_control_device_v1 *device,
                               struct ext_data_control_offer_v1 *offer) {
    (void)device;
    write_ctx *ctx = (write_ctx *)data;
    offer_introduced(&ctx->offers, offer);
}

static void write_device_selection(void *data, struct ext_data_control_device_v1 *device,
                                   struct ext_data_control_offer_v1 *offer) {
    (void)device;
    write_ctx *ctx = (write_ctx *)data;
    offer_selected(&ctx->offers, offer, false);
}

static void write_device_primary(void *data, struct ext_data_control_device_v1 *device,
                                 struct ext_data_control_offer_v1 *offer) {
    (void)device;
    write_ctx *ctx = (write_ctx *)data;
    offer_selected(&ctx->offers, offer, true);
}

static void write_device_finished(void *data, struct ext_data_control_device_v1 *device) {
    (void)device;
    write_ctx *ctx = (write_ctx *)data;
    offers_release(&ctx->offers);
}

/* A source-only client still receives the seat's own offers while it holds the
 * selection. Without this listener those proxies would never be reclaimed. */
static const struct ext_data_control_device_v1_listener write_device_listener = {
    .data_offer = write_device_offer,
    .selection = write_device_selection,
    .primary_selection = write_device_primary,
    .finished = write_device_finished,
};

/* ---- bounded dispatch ---- */

static void bounded_dispatch(struct wl_display *wl, int fd, bool (*done)(void *), void *ctx, int seconds) {
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += seconds;
    for (;;) {
        if (done(ctx)) break;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > deadline.tv_sec) break;
        struct pollfd pfd = {.fd = fd, .events = POLLIN, .revents = 0};
        int r = poll(&pfd, 1, 50);
        if (r > 0) {
            if (wl_display_dispatch(wl) < 0) break;
        }
    }
}

static bool write_done(void *data) {
    write_ctx *ctx = (write_ctx *)data;
    return ctx->cancelled;
}

/* ---- connect/bind helpers ---- */

/* libwayland does not destroy proxies the client created, so the registry and
 * any bound seat object must be released explicitly before the connection is
 * dropped; otherwise every probe leaks a small amount of connection state. */
static void close_display(struct wl_registry *registry, struct wl_display *wl) {
    if (registry) wl_registry_destroy(registry);
    if (wl) wl_display_disconnect(wl);
}


static int connect_and_bind(global_scan *scan, struct wl_display **wl_out,
                            struct ext_data_control_manager_v1 **manager_out,
                            struct ext_data_control_device_v1 **device_out) {
    if (!scan || !wl_out || !manager_out || !device_out) return -1;
    const char *display = getenv("WAYLAND_DISPLAY");
    if (!display || !*display || strnlen(display, DISPLAY_NAME_LIMIT) >= DISPLAY_NAME_LIMIT) return -1;

    struct wl_display *wl = wl_display_connect(display);
    if (!wl) return -1;
    struct wl_registry *registry = wl_display_get_registry(wl);
    if (!registry) {
        close_display(NULL, wl);
        return -1;
    }
    memset(scan, 0, sizeof(*scan));
    wl_registry_add_listener(registry, &registry_listener, scan);
    (void)wl_display_flush(wl);

    int fd = wl_display_get_fd(wl);
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    bounded_dispatch(wl, fd, (bool (*)(void *))scan_ext_ready, scan, 1);

    if (scan->ext_manager == 0) {
        close_display(registry, wl);
        return -1;
    }
    struct ext_data_control_manager_v1 *manager =
        wl_registry_bind(registry, scan->ext_manager, &ext_data_control_manager_v1_interface, 1);
    struct wl_seat *seat = scan->seat ? wl_registry_bind(registry, scan->seat, &wl_seat_interface, 1) : NULL;
    if (!manager || !seat) {
        if (manager) ext_data_control_manager_v1_destroy(manager);
        if (seat) wl_seat_destroy(seat);
        close_display(registry, wl);
        return -1;
    }
    struct ext_data_control_device_v1 *device = ext_data_control_manager_v1_get_data_device(manager, seat);
    if (!device) {
        ext_data_control_manager_v1_destroy(manager);
        wl_seat_destroy(seat);
        close_display(registry, wl);
        return -1;
    }
    /* The seat and the registry are only needed to obtain the data device.
     * The connection itself stays open: callers own it from here. */
    wl_seat_destroy(seat);
    close_display(registry, NULL);
    (void)wl_display_flush(wl);
    *wl_out = wl;
    *manager_out = manager;
    *device_out = device;
    return 0;
}

static bool scan_ext_ready(void *data) {
    global_scan *scan = (global_scan *)data;
    return scan->ext_manager != 0;
}

static void disconnect_all(struct wl_display *wl, struct ext_data_control_manager_v1 *manager,
                           struct ext_data_control_device_v1 *device) {
    if (device) ext_data_control_device_v1_destroy(device);
    if (manager) ext_data_control_manager_v1_destroy(manager);
    if (wl) wl_display_disconnect(wl);
}

/* ---- Universal Linux Desktop Fallback (GNOME Wayland wl-clipboard & X11 xclip/xsel) ----
 * Activated strictly when ext-data-control-v1 and wlr-data-control-unstable-v1 are absent on a
 * genuine live desktop session. Uses direct fork+execv pipes to/from sealed memfds (zero shell,
 * zero payload bytes in argv/env). */
typedef enum {
    EXT_CLIP_NONE = 0,
    EXT_CLIP_WL_CLIPBOARD,
    EXT_CLIP_X11_XCLIP,
    EXT_CLIP_X11_XSEL
} ext_clip_kind;

static bool find_allowlisted_bin(const char *name, char *out, size_t cap) {
    static const char *const dirs[] = {"/usr/bin", "/usr/local/bin", "/bin"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        int n = snprintf(out, cap, "%s/%s", dirs[i], name);
        if (n > 0 && (size_t)n < cap) {
            struct stat st;
            if (stat(out, &st) == 0 && S_ISREG(st.st_mode) && access(out, X_OK) == 0)
                return true;
        }
    }
    return false;
}

static bool valid_x11_display(void) {
    const char *x11 = getenv("DISPLAY");
    if (!x11 || !*x11 || strnlen(x11, DISPLAY_NAME_LIMIT) >= DISPLAY_NAME_LIMIT) return false;
    for (const unsigned char *c = (const unsigned char *)x11; *c; ++c) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
              (*c >= '0' && *c <= '9') || *c == ':' || *c == '.' || *c == '_' || *c == '-'))
            return false;
    }
    return true;
}

static ext_clip_kind detect_ext_clip(bool saw_live_wayland_seat, const char **proto_out) {
    char p1[128], p2[128];
    if (saw_live_wayland_seat &&
        find_allowlisted_bin("wl-copy", p1, sizeof(p1)) &&
        find_allowlisted_bin("wl-paste", p2, sizeof(p2))) {
        if (proto_out) *proto_out = "wl-clipboard";
        return EXT_CLIP_WL_CLIPBOARD;
    }
    const char *wl = getenv("WAYLAND_DISPLAY");
    if ((!wl || !*wl) && valid_x11_display()) {
        if (find_allowlisted_bin("xclip", p1, sizeof(p1))) {
            if (proto_out) *proto_out = "x11-xclip";
            return EXT_CLIP_X11_XCLIP;
        }
        if (find_allowlisted_bin("xsel", p1, sizeof(p1))) {
            if (proto_out) *proto_out = "x11-xsel";
            return EXT_CLIP_X11_XSEL;
        }
    }
    return EXT_CLIP_NONE;
}

static bool live_wayland_without_datacontrol(void) {
    const char *display = getenv("WAYLAND_DISPLAY");
    if (!display || !*display || strnlen(display, DISPLAY_NAME_LIMIT) >= DISPLAY_NAME_LIMIT)
        return false;
    struct wl_display *wl = wl_display_connect(display);
    if (!wl) return false;
    global_scan scan = {0};
    struct wl_registry *reg = wl_display_get_registry(wl);
    if (!reg) {
        wl_display_disconnect(wl);
        return false;
    }
    wl_registry_add_listener(reg, &registry_listener, &scan);
    (void)wl_display_flush(wl);
    int fd = wl_display_get_fd(wl);
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    bounded_dispatch(wl, fd, (bool (*)(void *))scan_ext_ready, &scan, 1);
    close_display(reg, wl);
    return (scan.seat != 0 && scan.ext_manager == 0 && scan.wlr_manager == 0);
}

static int ext_clip_write(ext_clip_kind kind, const char *proto, const char *mime,
                          int payload_fd, uint64_t payload_len, continuity_clipboard_status *out) {
    char bin[128];
    const char *argv[8];
    int k = 0;
    if (kind == EXT_CLIP_WL_CLIPBOARD) {
        if (!find_allowlisted_bin("wl-copy", bin, sizeof(bin))) return -1;
        argv[k++] = bin;
        argv[k++] = "--type";
        argv[k++] = mime;
    } else if (kind == EXT_CLIP_X11_XCLIP) {
        if (!find_allowlisted_bin("xclip", bin, sizeof(bin))) return -1;
        argv[k++] = bin;
        argv[k++] = "-selection";
        argv[k++] = "clipboard";
        argv[k++] = "-t";
        argv[k++] = mime;
        argv[k++] = "-i";
    } else if (kind == EXT_CLIP_X11_XSEL) {
        if (!find_allowlisted_bin("xsel", bin, sizeof(bin))) return -1;
        argv[k++] = bin;
        argv[k++] = "--clipboard";
        argv[k++] = "--input";
    } else {
        return -1;
    }
    argv[k] = NULL;

    if (lseek(payload_fd, 0, SEEK_SET) < 0) return -1;
    int pfd[2];
    if (pipe(pfd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pfd[1]);
        if (dup2(pfd[0], STDIN_FILENO) < 0) _exit(127);
        close(pfd[0]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execv(bin, (char *const *)argv);
        _exit(127);
    }
    close(pfd[0]);
    uint8_t buf[4096];
    uint64_t sent = 0;
    bool ok = true;
    while (sent < payload_len) {
        ssize_t r = clipboard_read_retry(payload_fd, buf, sizeof(buf));
        if (r <= 0) { ok = false; break; }
        if (clipboard_write_all(pfd[1], buf, (size_t)r) != 0) { ok = false; break; }
        sent += (uint64_t)r;
    }
    close(pfd[1]);
    int wstatus = 0;
    (void)waitpid(pid, &wstatus, 0);
    if (!ok || sent != payload_len || !WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0) {
        out->ready = false;
        out->retained = false;
        snprintf(out->protocol, sizeof(out->protocol), "%s", proto);
        snprintf(out->reason, sizeof(out->reason), "%s", "send-failed");
        return -1;
    }
    out->ready = true;
    out->retained = true;
    snprintf(out->protocol, sizeof(out->protocol), "%s", proto);
    snprintf(out->reason, sizeof(out->reason), "%s", "written");
    return 0;
}

static int ext_clip_read(ext_clip_kind kind, const char *proto, const char *mime,
                         int *payload_fd, uint64_t *len_out, char *mime_out, size_t mime_cap,
                         continuity_clipboard_status *out) {
    char bin[128];
    const char *argv[8];
    int k = 0;
    if (kind == EXT_CLIP_WL_CLIPBOARD) {
        if (!find_allowlisted_bin("wl-paste", bin, sizeof(bin))) return -1;
        argv[k++] = bin;
        argv[k++] = "--no-newline";
    } else if (kind == EXT_CLIP_X11_XCLIP) {
        if (!find_allowlisted_bin("xclip", bin, sizeof(bin))) return -1;
        argv[k++] = bin;
        argv[k++] = "-selection";
        argv[k++] = "clipboard";
        argv[k++] = "-o";
    } else if (kind == EXT_CLIP_X11_XSEL) {
        if (!find_allowlisted_bin("xsel", bin, sizeof(bin))) return -1;
        argv[k++] = bin;
        argv[k++] = "--clipboard";
        argv[k++] = "--output";
    } else {
        return -1;
    }
    argv[k] = NULL;

    int mfd = memfd_create_unsealed();
    if (mfd < 0) return -1;
    int pfd[2];
    if (pipe(pfd) != 0) {
        close(mfd);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        close(mfd);
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(127);
        close(pfd[1]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execv(bin, (char *const *)argv);
        _exit(127);
    }
    close(pfd[1]);
    uint8_t buf[4096];
    uint64_t total = 0;
    bool ok = true;
    for (;;) {
        ssize_t r = clipboard_read_retry(pfd[0], buf, sizeof(buf));
        if (r < 0) { ok = false; break; }
        if (r == 0) break;
        if (total + (uint64_t)r > CLIPBOARD_MAX_PAYLOAD ||
            clipboard_write_all(mfd, buf, (size_t)r) != 0) {
            ok = false;
            break;
        }
        total += (uint64_t)r;
    }
    close(pfd[0]);
    int wstatus = 0;
    (void)waitpid(pid, &wstatus, 0);
    snprintf(out->protocol, sizeof(out->protocol), "%s", proto);
    if (!ok || !WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0 || total == 0U) {
        close(mfd);
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", total == 0U ? "empty" : "no-selection");
        return 0;
    }
    if (memfd_seal(mfd) != 0) {
        close(mfd);
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "seal-failed");
        return 0;
    }
    snprintf(mime_out, mime_cap, "%s", (mime && *mime) ? mime : "text/plain;charset=utf-8");
    *payload_fd = mfd;
    *len_out = total;
    out->ready = true;
    snprintf(out->reason, sizeof(out->reason), "%s", "read");
    return 0;
}

int continuity_clipboard_probe(continuity_clipboard_status *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->protocol, sizeof(out->protocol), "%s", "ext-data-control-v1");

    const char *display = getenv("WAYLAND_DISPLAY");
    if (!display || !*display || strnlen(display, DISPLAY_NAME_LIMIT) >= DISPLAY_NAME_LIMIT) {
        const char *ext_proto = NULL;
        if (detect_ext_clip(false, &ext_proto) != EXT_CLIP_NONE) {
            out->ready = true;
            snprintf(out->protocol, sizeof(out->protocol), "%s", ext_proto);
            snprintf(out->reason, sizeof(out->reason), "%s", "x11-adapter-available");
            return 0;
        }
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
    (void)wl_display_flush(wl);

    int fd = wl_display_get_fd(wl);
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    bounded_dispatch(wl, fd, (bool (*)(void *))scan_ext_ready, &scan, 1);

    if (scan.ext_manager == 0 && scan.wlr_manager == 0) {
        bool has_seat = (scan.seat != 0);
        close_display(registry, wl);
        const char *ext_proto = NULL;
        if (detect_ext_clip(has_seat, &ext_proto) != EXT_CLIP_NONE) {
            out->ready = true;
            snprintf(out->protocol, sizeof(out->protocol), "%s", ext_proto);
            snprintf(out->reason, sizeof(out->reason), "%s", "wl-clipboard-available");
            return 0;
        }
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
        out->ready = true;
        snprintf(out->reason, sizeof(out->reason), "%s", "wlr-adapter-available");
        if (seat) wl_seat_destroy(seat);
        close_display(registry, wl);
        return 0;
    }

    struct ext_data_control_device_v1 *device = NULL;
    if (seat) {
        device = ext_data_control_manager_v1_get_data_device(manager, seat);
        if (!device) {
            ext_data_control_manager_v1_destroy(manager);
            if (seat) wl_seat_destroy(seat);
            close_display(registry, wl);
            out->ready = false;
            snprintf(out->reason, sizeof(out->reason), "%s", "device-failed");
            return 0;
        }
    }
    if (seat) wl_seat_destroy(seat);
    close_display(registry, NULL);

    out->ready = true;
    snprintf(out->reason, sizeof(out->reason), "%s", "manager-bound");
    disconnect_all(wl, manager, device);
    return 0;
}

int continuity_clipboard_write(const char *mime, int payload_fd, uint64_t payload_len,
                               continuity_clipboard_status *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->protocol, sizeof(out->protocol), "%s", "ext-data-control-v1");
    if (!mime || !*mime || payload_fd < 0 || payload_len > CLIPBOARD_MAX_PAYLOAD) {
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "invalid-input");
        return -1;
    }

    struct wl_display *wl = NULL;
    struct ext_data_control_manager_v1 *manager = NULL;
    struct ext_data_control_device_v1 *device = NULL;
    global_scan scan;
    if (connect_and_bind(&scan, &wl, &manager, &device) != 0) {
        const char *ext_proto = NULL;
        ext_clip_kind ek = detect_ext_clip(live_wayland_without_datacontrol(), &ext_proto);
        if (ek != EXT_CLIP_NONE) {
            return ext_clip_write(ek, ext_proto, mime, payload_fd, payload_len, out);
        }
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "no-compositor");
        return 0;
    }

    struct ext_data_control_source_v1 *source = ext_data_control_manager_v1_create_data_source(manager);
    if (!source) {
        disconnect_all(wl, manager, device);
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "source-failed");
        return 0;
    }
    ext_data_control_source_v1_offer(source, mime);

    write_ctx ctx = {.source_fd = payload_fd, .payload_len = payload_len, .send_seen = false,
                     .send_failed = false, .cancelled = false,
                     .offers = {NULL, NULL, NULL}};
    (void)ext_data_control_device_v1_add_listener(device, &write_device_listener, &ctx);
    (void)ext_data_control_source_v1_add_listener(source, &source_listener, &ctx);
    ext_data_control_device_v1_set_selection(device, source);
    (void)wl_display_flush(wl);

    int fd = wl_display_get_fd(wl);
    bounded_dispatch(wl, fd, write_done, &ctx, 5);

    if (ctx.send_failed) {
        offers_release(&ctx.offers);
        ext_data_control_source_v1_destroy(source);
        disconnect_all(wl, manager, device);
        out->ready = false;
        out->retained = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "send-failed");
        return -1;
    }
    if (ctx.send_seen) {
        offers_release(&ctx.offers);
        ext_data_control_source_v1_destroy(source);
        disconnect_all(wl, manager, device);
        out->ready = true;
        out->retained = true;
        snprintf(out->reason, sizeof(out->reason), "%s", "written");
        return 0;
    }
    if (ctx.cancelled) {
        offers_release(&ctx.offers);
        ext_data_control_source_v1_destroy(source);
        disconnect_all(wl, manager, device);
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "cancelled");
        return -1;
    }

    /* No peer requested the payload during the offering window. Without a
     * puller the selection is dropped when this client leaves, so reporting
     * success here would be a false acceptance: a compositor without a
     * clipboard manager forgets the payload immediately. */
    offers_release(&ctx.offers);
    ext_data_control_source_v1_destroy(source);
    disconnect_all(wl, manager, device);
    out->ready = false;
    out->retained = false;
    snprintf(out->reason, sizeof(out->reason), "not-retained");
    return -1;
}

int continuity_clipboard_read(const char *mime, int *payload_fd, uint64_t *len_out, char *mime_out,
                              size_t mime_cap, continuity_clipboard_status *out) {
    if (!out || !payload_fd || !len_out || !mime_out) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->protocol, sizeof(out->protocol), "%s", "ext-data-control-v1");
    *payload_fd = -1;
    *len_out = 0;
    mime_out[0] = '\0';

    struct wl_display *wl = NULL;
    struct ext_data_control_manager_v1 *manager = NULL;
    struct ext_data_control_device_v1 *device = NULL;
    global_scan scan;
    if (connect_and_bind(&scan, &wl, &manager, &device) != 0) {
        const char *ext_proto = NULL;
        ext_clip_kind ek = detect_ext_clip(live_wayland_without_datacontrol(), &ext_proto);
        if (ek != EXT_CLIP_NONE) {
            return ext_clip_read(ek, ext_proto, mime, payload_fd, len_out, mime_out, mime_cap, out);
        }
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "no-compositor");
        return 0;
    }

    read_ctx ctx = {.receive_fd = -1, .mime = {0}, .offer_seen = false, .selection_seen = false};
    if (mime && *mime) snprintf(ctx.mime, sizeof(ctx.mime), "%s", mime);
    (void)ext_data_control_device_v1_add_listener(device, &device_listener, &ctx);

    int wfd = wl_display_get_fd(wl);
    int wflags = fcntl(wfd, F_GETFL, 0);
    if (wflags >= 0) (void)fcntl(wfd, F_SETFL, wflags | O_NONBLOCK);

    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += 3;

    uint64_t total = 0;
    int saw_selection = 0;
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > deadline.tv_sec) break;

        /* dispatch events for up to 200ms; selection handler issues receive */
        struct timespec d2 = now;
        d2.tv_nsec += 200000000L;
        if (d2.tv_nsec >= 1000000000L) {
            d2.tv_sec += 1;
            d2.tv_nsec -= 1000000000L;
        }
        for (;;) {
            struct timespec t;
            clock_gettime(CLOCK_MONOTONIC, &t);
            if (t.tv_sec > d2.tv_sec || (t.tv_sec == d2.tv_sec && t.tv_nsec >= d2.tv_nsec)) break;
            struct pollfd p = {.fd = wfd, .events = POLLIN, .revents = 0};
            int r = poll(&p, 1, 50);
            if (r > 0) {
                if (wl_display_dispatch(wl) < 0) break;
            }
        }

        if (ctx.receive_fd < 0) {
            if (!ctx.selection_seen) {
                /* no selection available yet */
                continue;
            }
            continue;
        }
        saw_selection = 1;

        /* flush the receive request, then poll the fd for the compositor's write */
        (void)wl_display_flush(wl);
        struct timespec d3;
        clock_gettime(CLOCK_MONOTONIC, &d3);
        d3.tv_nsec += 100000000L;
        if (d3.tv_nsec >= 1000000000L) {
            d3.tv_sec += 1;
            d3.tv_nsec -= 1000000000L;
        }
        for (;;) {
            struct timespec t;
            clock_gettime(CLOCK_MONOTONIC, &t);
            if (t.tv_sec > d3.tv_sec || (t.tv_sec == d3.tv_sec && t.tv_nsec >= d3.tv_nsec)) break;
            struct pollfd pf = {.fd = ctx.receive_fd, .events = POLLIN, .revents = 0};
            int pr = poll(&pf, 1, 50);
            if (pr > 0) break;
        }

        char buf[4096];
        off_t e = lseek(ctx.receive_fd, 0, SEEK_END);
        lseek(ctx.receive_fd, 0, SEEK_SET);
        for (;;) {
            ssize_t r = read(ctx.receive_fd, buf, sizeof(buf));
            if (r < 0) break;
            if (r == 0) break;
            total += (uint64_t)r;
        }
        (void)e;
        if (total > 0) break;

        /* no data yet: keep the fd for the current selection, await newer events */
    }

    if (!saw_selection || total == 0) {
        if (ctx.receive_fd >= 0) close(ctx.receive_fd);
        offers_release(&ctx.offers);
        disconnect_all(wl, manager, device);
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", total == 0 ? "empty" : "no-selection");
        return 0;
    }

    if (memfd_seal(ctx.receive_fd) != 0) {
        close(ctx.receive_fd);
        offers_release(&ctx.offers);
        disconnect_all(wl, manager, device);
        out->ready = false;
        snprintf(out->reason, sizeof(out->reason), "%s", "seal-failed");
        return 0;
    }

    snprintf(mime_out, mime_cap, "%s", ctx.mime[0] ? ctx.mime : (mime ? mime : "text/plain"));
    *payload_fd = ctx.receive_fd;
    *len_out = total;
    /* The seat may replace the selection while the payload is already sealed
     * into our fd; the offer objects are ours to reclaim before the device is
     * destroyed. */
    offers_release(&ctx.offers);
    disconnect_all(wl, manager, device);
    out->ready = true;
    snprintf(out->reason, sizeof(out->reason), "%s", "read");
    return 0;
}

int continuity_print_clipboard(const continuity_clipboard_status *out, output_format format) {
    if (!out) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.clipboard/v1\",\"ready\":%s,\"retained\":%s,"
               "\"protocol\":\"%s\",\"reason\":\"%s\"}\n",
               out->ready ? "true" : "false", out->retained ? "true" : "false", out->protocol, out->reason);
        return 0;
    }
    printf("clipboard backend: %s\n", out->ready ? "ready" : "not ready");
    printf("protocol: %s\n", out->protocol);
    printf("retained: %s\n", out->retained ? "yes" : "no");
    printf("reason: %s\n", out->reason);
    return 0;
}

int continuity_clipboard_loopback(continuity_clipboard_loopback_report *report) {
    if (!report) return -1;
    memset(report, 0, sizeof(*report));
    const char payload[] = "clipboard-payload";
    const size_t payload_len = sizeof(payload) - 1;

    int fd = memfd_create_unsealed();
    if (fd < 0) return -1;
    if (write(fd, payload, payload_len) != (ssize_t)payload_len) {
        close(fd);
        return -1;
    }
    if (memfd_seal(fd) != 0) {
        close(fd);
        return -1;
    }
    report->sealed_ok = true;

    int out = memfd_create_unsealed();
    if (out < 0) {
        close(fd);
        return -1;
    }
    report->copy_ok = continuity_clipboard_copy(fd, payload_len, out) == 0;

    char buf[64];
    if (lseek(out, 0, SEEK_SET) < 0) {
        close(fd);
        close(out);
        return -1;
    }
    ssize_t r = read(out, buf, sizeof(buf));
    report->content_ok = (r == (ssize_t)payload_len && memcmp(buf, payload, payload_len) == 0);

    close(fd);
    close(out);
    return 0;
}

int continuity_print_clipboard_loopback(const continuity_clipboard_loopback_report *report, output_format format) {
    if (!report) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.clipboard-loopback/v1\",\"sealed\":%s,\"copy\":%s,\"content\":%s}\n",
               report->sealed_ok ? "true" : "false", report->copy_ok ? "true" : "false",
               report->content_ok ? "true" : "false");
        return 0;
    }
    printf("sealed memfd: %s\n", report->sealed_ok ? "ok" : "failed");
    printf("copy: %s\n", report->copy_ok ? "ok" : "failed");
    printf("content: %s\n", report->content_ok ? "ok" : "mismatch");
    return 0;
}
