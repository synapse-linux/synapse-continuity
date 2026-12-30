// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_capture_portal.h"

#include <systemd/sd-bus.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define PORTAL_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define INPUT_CAPTURE_IFACE "org.freedesktop.portal.InputCapture"
#define REQUEST_IFACE "org.freedesktop.portal.Request"
#define SESSION_IFACE "org.freedesktop.portal.Session"
#define SESSION_PATH "/org/freedesktop/portal/session/synapse_capture_test"

static int failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    atomic_bool stop;
    bool ready;
    bool deny_start;
    bool fail_barrier;
    bool emit_initial_signals;
    bool emit_activation_id;
    bool emit_disabled_signal;
    bool emit_zones_changed;
    bool emitted_initial_signals;
    bool active;
    uint32_t version;
    uint32_t supported;
    uint32_t response_capabilities;
    uint32_t selected_capabilities;
    uint32_t persist_mode;
    uint32_t last_zone_set;
    int32_t barrier_position[4];
    unsigned create_v1_count;
    unsigned create_v2_count;
    unsigned start_count;
    unsigned zones_count;
    unsigned barrier_count;
    unsigned connect_count;
    unsigned enable_count;
    unsigned disable_count;
    unsigned close_count;
    int peer_fd;
    int service_error;
} fake_portal;

static int add_object_path_variant(sd_bus_message *message, const char *key,
                                   const char *value) {
    int r = sd_bus_message_open_container(message, 'e', "sv");
    if (r < 0) return r;
    r = sd_bus_message_append(message, "s", key);
    if (r < 0) return r;
    r = sd_bus_message_open_container(message, 'v', "o");
    if (r < 0) return r;
    r = sd_bus_message_append(message, "o", value);
    if (r < 0) return r;
    r = sd_bus_message_close_container(message);
    if (r < 0) return r;
    return sd_bus_message_close_container(message);
}

static int add_uint_variant(sd_bus_message *message, const char *key,
                            uint32_t value) {
    int r = sd_bus_message_open_container(message, 'e', "sv");
    if (r < 0) return r;
    r = sd_bus_message_append(message, "s", key);
    if (r < 0) return r;
    r = sd_bus_message_open_container(message, 'v', "u");
    if (r < 0) return r;
    r = sd_bus_message_append(message, "u", value);
    if (r < 0) return r;
    r = sd_bus_message_close_container(message);
    if (r < 0) return r;
    return sd_bus_message_close_container(message);
}

static int parse_options(sd_bus_message *message, char token[64],
                         uint32_t *capabilities, uint32_t *persist_mode) {
    token[0] = '\0';
    int r = sd_bus_message_enter_container(message, 'a', "{sv}");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
        const char *key = NULL;
        r = sd_bus_message_read(message, "s", &key);
        if (r < 0 || !key) return r < 0 ? r : -EBADMSG;
        char type = 0;
        const char *contents = NULL;
        r = sd_bus_message_peek_type(message, &type, &contents);
        if (r <= 0 || type != 'v' || !contents) return r < 0 ? r : -EBADMSG;
        r = sd_bus_message_enter_container(message, 'v', contents);
        if (r < 0) return r;
        if (strcmp(key, "handle_token") == 0 && strcmp(contents, "s") == 0) {
            const char *value = NULL;
            r = sd_bus_message_read(message, "s", &value);
            if (r < 0 || !value || strlen(value) >= 64U) return r < 0 ? r : -EBADMSG;
            memcpy(token, value, strlen(value) + 1U);
        } else if (strcmp(key, "capabilities") == 0 && strcmp(contents, "u") == 0) {
            r = sd_bus_message_read(message, "u", capabilities);
            if (r < 0) return r;
        } else if (strcmp(key, "persist_mode") == 0 && strcmp(contents, "u") == 0) {
            r = sd_bus_message_read(message, "u", persist_mode);
            if (r < 0) return r;
        } else {
            r = sd_bus_message_skip(message, contents);
            if (r < 0) return r;
        }
        r = sd_bus_message_exit_container(message);
        if (r < 0) return r;
        r = sd_bus_message_exit_container(message);
        if (r < 0) return r;
    }
    if (r < 0) return r;
    return sd_bus_message_exit_container(message);
}

static int request_path(const char *token, char path[256]) {
    if (!token || token[0] == '\0') return -EINVAL;
    int n = snprintf(path, 256, "/org/freedesktop/portal/desktop/request/test/%s", token);
    return n > 0 && n < 256 ? 0 : -ENAMETOOLONG;
}

static int emit_response(sd_bus *bus, const char *path, uint32_t code,
                         bool with_session, bool with_capabilities,
                         uint32_t capabilities, bool zones, uint32_t zone_set,
                         bool failed_barrier) {
    sd_bus_message *signal = NULL;
    int r = sd_bus_message_new_signal(bus, &signal, path, REQUEST_IFACE, "Response");
    if (r < 0) return r;
    r = sd_bus_message_append(signal, "u", code);
    if (r < 0) goto out;
    r = sd_bus_message_open_container(signal, 'a', "{sv}");
    if (r < 0) goto out;
    if (with_session) {
        r = add_object_path_variant(signal, "session_handle", SESSION_PATH);
        if (r < 0) goto out;
    }
    if (with_capabilities) {
        r = add_uint_variant(signal, "capabilities", capabilities);
        if (r < 0) goto out;
    }
    if (zones) {
        r = sd_bus_message_open_container(signal, 'e', "sv");
        if (r < 0) goto out;
        r = sd_bus_message_append(signal, "s", "zones");
        if (r < 0) goto out;
        r = sd_bus_message_open_container(signal, 'v', "a(uuii)");
        if (r < 0) goto out;
        r = sd_bus_message_open_container(signal, 'a', "(uuii)");
        if (r < 0) goto out;
        const struct { uint32_t w, h; int32_t x, y; } input[] = {
            {1920U, 1080U, 0, 0}, {1920U, 1080U, 1920, 0}
        };
        for (size_t i = 0; i < sizeof(input) / sizeof(input[0]); i++) {
            r = sd_bus_message_open_container(signal, 'r', "uuii");
            if (r < 0) goto out;
            r = sd_bus_message_append(signal, "uuii", input[i].w, input[i].h,
                                      input[i].x, input[i].y);
            if (r < 0) goto out;
            r = sd_bus_message_close_container(signal);
            if (r < 0) goto out;
        }
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
        r = add_uint_variant(signal, "zone_set", zone_set);
        if (r < 0) goto out;
    }
    if (failed_barrier) {
        r = sd_bus_message_open_container(signal, 'e', "sv");
        if (r < 0) goto out;
        r = sd_bus_message_append(signal, "s", "failed_barriers");
        if (r < 0) goto out;
        r = sd_bus_message_open_container(signal, 'v', "au");
        if (r < 0) goto out;
        r = sd_bus_message_open_container(signal, 'a', "u");
        if (r < 0) goto out;
        r = sd_bus_message_append(signal, "u", 1U);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
    } else if (!failed_barrier && !zones) {
        r = sd_bus_message_open_container(signal, 'e', "sv");
        if (r < 0) goto out;
        r = sd_bus_message_append(signal, "s", "failed_barriers");
        if (r < 0) goto out;
        r = sd_bus_message_open_container(signal, 'v', "au");
        if (r < 0) goto out;
        r = sd_bus_message_open_container(signal, 'a', "u");
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
    }
    r = sd_bus_message_close_container(signal);
    if (r < 0) goto out;
    r = sd_bus_send(bus, signal, NULL);
out:
    sd_bus_message_unref(signal);
    return r;
}

static int emit_signal(sd_bus *bus, const char *member, bool with_activation,
                       bool with_barrier, bool with_cursor, uint32_t zone_set) {
    sd_bus_message *signal = NULL;
    int r = sd_bus_message_new_signal(bus, &signal, SESSION_PATH,
                                      INPUT_CAPTURE_IFACE, member);
    if (r < 0) return r;
    r = sd_bus_message_append(signal, "o", SESSION_PATH);
    if (r < 0) goto out;
    r = sd_bus_message_open_container(signal, 'a', "{sv}");
    if (r < 0) goto out;
    if (with_activation) {
        r = add_uint_variant(signal, "activation_id", 88U);
        if (r < 0) goto out;
    }
    if (with_barrier) {
        r = add_uint_variant(signal, "barrier_id", 1U);
        if (r < 0) goto out;
    }
    if (with_cursor) {
            r = sd_bus_message_open_container(signal, 'e', "sv");
        if (r < 0) goto out;
        r = sd_bus_message_append(signal, "s", "cursor_position");
        if (r < 0) goto out;
        r = sd_bus_message_open_container(signal, 'v', "(dd)");
        if (r < 0) goto out;
        r = sd_bus_message_append(signal, "(dd)", 3840.0, 540.0);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(signal);
        if (r < 0) goto out;
    }
    if (strcmp(member, "ZonesChanged") == 0) {
        r = add_uint_variant(signal, "zone_set", zone_set);
        if (r < 0) goto out;
    }
    r = sd_bus_message_close_container(signal);
    if (r < 0) goto out;
    r = sd_bus_send(bus, signal, NULL);
out:
    sd_bus_message_unref(signal);
    return r;
}

static int method_create_v1(sd_bus_message *message, void *userdata,
                            sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *parent = NULL;
    int r = sd_bus_message_read(message, "s", &parent);
    if (r < 0 || !parent) return r < 0 ? r : -EBADMSG;
    char token[64];
    uint32_t capabilities = 0, persist = UINT32_MAX;
    r = parse_options(message, token, &capabilities, &persist);
    if (r < 0) return r;
    char path[256];
    r = request_path(token, path);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->create_v1_count++;
    fake->selected_capabilities = capabilities;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "o", path);
    if (r < 0) return r;
    return emit_response(sd_bus_message_get_bus(message), path, 0U, true, true,
                         capabilities, false, 0U, false);
}

static int method_create_v2(sd_bus_message *message, void *userdata,
                            sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    char token[64];
    uint32_t capabilities = 0, persist = UINT32_MAX;
    int r = parse_options(message, token, &capabilities, &persist);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->create_v2_count++;
    pthread_mutex_unlock(&fake->mutex);
    sd_bus_message *reply = NULL;
    r = sd_bus_message_new_method_return(message, &reply);
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "{sv}");
    if (r < 0) goto out;
    r = add_object_path_variant(reply, "session_handle", SESSION_PATH);
    if (r < 0) goto out;
    r = sd_bus_message_close_container(reply);
    if (r < 0) goto out;
    r = sd_bus_send(sd_bus_message_get_bus(message), reply, NULL);
out:
    sd_bus_message_unref(reply);
    return r;
}

static int method_start(sd_bus_message *message, void *userdata,
                        sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *session = NULL, *parent = NULL;
    int r = sd_bus_message_read(message, "os", &session, &parent);
    if (r < 0 || !session || strcmp(session, SESSION_PATH) != 0 || !parent)
        return r < 0 ? r : -EBADMSG;
    char token[64];
    uint32_t capabilities = 0, persist = UINT32_MAX;
    r = parse_options(message, token, &capabilities, &persist);
    if (r < 0) return r;
    char path[256];
    r = request_path(token, path);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->start_count++;
    fake->selected_capabilities = capabilities;
    fake->persist_mode = persist;
    bool deny = fake->deny_start;
    uint32_t available = fake->response_capabilities;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "o", path);
    if (r < 0) return r;
    return emit_response(sd_bus_message_get_bus(message), path, deny ? 1U : 0U,
                         false, true, available, false, 0U, false);
}

static int method_get_zones(sd_bus_message *message, void *userdata,
                            sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *session = NULL;
    int r = sd_bus_message_read(message, "o", &session);
    if (r < 0 || !session || strcmp(session, SESSION_PATH) != 0)
        return r < 0 ? r : -EBADMSG;
    char token[64];
    uint32_t capabilities = 0, persist = UINT32_MAX;
    r = parse_options(message, token, &capabilities, &persist);
    if (r < 0) return r;
    char path[256];
    r = request_path(token, path);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->zones_count++;
    uint32_t zone_set = fake->zones_count;
    fake->last_zone_set = zone_set;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "o", path);
    if (r < 0) return r;
    return emit_response(sd_bus_message_get_bus(message), path, 0U, false, false,
                         0U, true, zone_set, false);
}

static int read_barrier(sd_bus_message *message, fake_portal *fake) {
    int r = sd_bus_message_enter_container(message, 'a', "a{sv}");
    if (r < 0) return r;
    r = sd_bus_message_enter_container(message, 'a', "{sv}");
    if (r < 0) return r;
    bool got = false;
    while ((r = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
        const char *key = NULL;
        r = sd_bus_message_read(message, "s", &key);
        if (r < 0 || !key) return r < 0 ? r : -EBADMSG;
        char type = 0;
        const char *contents = NULL;
        r = sd_bus_message_peek_type(message, &type, &contents);
        if (r <= 0 || type != 'v' || !contents) return r < 0 ? r : -EBADMSG;
        r = sd_bus_message_enter_container(message, 'v', contents);
        if (r < 0) return r;
        if (strcmp(key, "position") == 0 && strcmp(contents, "(iiii)") == 0) {
            r = sd_bus_message_read(message, "(iiii)", &fake->barrier_position[0],
                                    &fake->barrier_position[1],
                                    &fake->barrier_position[2],
                                    &fake->barrier_position[3]);
            if (r < 0) return r;
            got = true;
        } else {
            r = sd_bus_message_skip(message, contents);
            if (r < 0) return r;
        }
        r = sd_bus_message_exit_container(message);
        if (r < 0) return r;
        r = sd_bus_message_exit_container(message);
        if (r < 0) return r;
    }
    if (r < 0) return r;
    r = sd_bus_message_exit_container(message);
    if (r < 0) return r;
    r = sd_bus_message_exit_container(message);
    if (r < 0) return r;
    return got ? 0 : -EBADMSG;
}

static int method_set_barriers(sd_bus_message *message, void *userdata,
                               sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *session = NULL;
    int r = sd_bus_message_read(message, "o", &session);
    if (r < 0 || !session || strcmp(session, SESSION_PATH) != 0)
        return r < 0 ? r : -EBADMSG;
    char token[64];
    uint32_t capabilities = 0, persist = UINT32_MAX;
    r = parse_options(message, token, &capabilities, &persist);
    if (r < 0) return r;
    r = read_barrier(message, fake);
    if (r < 0) return r;
    uint32_t zone_set = 0;
    r = sd_bus_message_read(message, "u", &zone_set);
    if (r < 0) return r;
    char path[256];
    r = request_path(token, path);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->barrier_count++;
    bool fail = fake->fail_barrier;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "o", path);
    if (r < 0) return r;
    return emit_response(sd_bus_message_get_bus(message), path, 0U, false, false,
                         0U, false, zone_set, fail);
}

static int method_connect_to_eis(sd_bus_message *message, void *userdata,
                                 sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *session = NULL;
    int r = sd_bus_message_read(message, "o", &session);
    if (r < 0 || !session || strcmp(session, SESSION_PATH) != 0)
        return r < 0 ? r : -EBADMSG;
    char token[64];
    uint32_t capabilities = 0, persist = UINT32_MAX;
    r = parse_options(message, token, &capabilities, &persist);
    if (r < 0) return r;
    int pair[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return -errno;
    pthread_mutex_lock(&fake->mutex);
    if (fake->peer_fd >= 0) close(fake->peer_fd);
    fake->peer_fd = pair[1];
    fake->connect_count++;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "h", pair[0]);
    close(pair[0]);
    return r;
}

static int method_enable(sd_bus_message *message, void *userdata,
                         sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *session = NULL;
    int r = sd_bus_message_read(message, "o", &session);
    if (r < 0 || !session || strcmp(session, SESSION_PATH) != 0)
        return r < 0 ? r : -EBADMSG;
    char token[64];
    uint32_t capabilities = 0, persist = UINT32_MAX;
    r = parse_options(message, token, &capabilities, &persist);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->enable_count++;
    bool emit = fake->emit_initial_signals && !fake->emitted_initial_signals;
    bool include_activation_id = fake->emit_activation_id;
    if (emit) {
        fake->emitted_initial_signals = true;
        fake->active = true;
    }
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "");
    if (r < 0 || !emit) return r;
    r = emit_signal(sd_bus_message_get_bus(message), "Activated",
                    include_activation_id, true, true, 0U);
    if (r < 0) return r;
    if (fake->emit_zones_changed) {
        r = emit_signal(sd_bus_message_get_bus(message), "ZonesChanged", false,
                        false, false, 1U);
        if (r < 0) return r;
    }
    if (fake->emit_disabled_signal)
        return emit_signal(sd_bus_message_get_bus(message), "Disabled", false,
                           false, false, 0U);
    return 0;
}

static int method_disable(sd_bus_message *message, void *userdata,
                          sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *session = NULL;
    int r = sd_bus_message_read(message, "o", &session);
    if (r < 0 || !session || strcmp(session, SESSION_PATH) != 0)
        return r < 0 ? r : -EBADMSG;
    char token[64];
    uint32_t capabilities = 0, persist = UINT32_MAX;
    r = parse_options(message, token, &capabilities, &persist);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->disable_count++;
    bool active = fake->active;
    fake->active = false;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "");
    if (r < 0 || !active) return r;
    return emit_signal(sd_bus_message_get_bus(message), "Deactivated", true,
                       false, false, 0U);
}

static int method_close(sd_bus_message *message, void *userdata,
                        sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    pthread_mutex_lock(&fake->mutex);
    fake->close_count++;
    pthread_cond_broadcast(&fake->condition);
    pthread_mutex_unlock(&fake->mutex);
    return sd_bus_reply_method_return(message, "");
}

static int get_version(sd_bus *bus, const char *path, const char *interface,
                       const char *property, sd_bus_message *reply,
                       void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    fake_portal *fake = userdata;
    return sd_bus_message_append(reply, "u", fake->version);
}

static int get_supported(sd_bus *bus, const char *path, const char *interface,
                         const char *property, sd_bus_message *reply,
                         void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    fake_portal *fake = userdata;
    return sd_bus_message_append(reply, "u", fake->supported);
}

static const sd_bus_vtable portal_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("CreateSession", "sa{sv}", "o", method_create_v1, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CreateSession2", "a{sv}", "a{sv}", method_create_v2, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Start", "osa{sv}", "o", method_start, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetZones", "oa{sv}", "o", method_get_zones, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetPointerBarriers", "oa{sv}aa{sv}u", "o", method_set_barriers, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ConnectToEIS", "oa{sv}", "h", method_connect_to_eis, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Enable", "oa{sv}", "", method_enable, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Disable", "oa{sv}", "", method_disable, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("version", "u", get_version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedCapabilities", "u", get_supported, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

static const sd_bus_vtable session_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", method_close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static void *portal_thread(void *userdata) {
    fake_portal *fake = userdata;
    sd_bus *bus = NULL;
    sd_bus_slot *portal_slot = NULL;
    sd_bus_slot *session_slot = NULL;
    int r = sd_bus_open_user(&bus);
    if (r < 0) goto failed;
    r = sd_bus_request_name(bus, PORTAL_NAME, 0);
    if (r < 0) goto failed;
    r = sd_bus_add_object_vtable(bus, &portal_slot, PORTAL_PATH,
                                 INPUT_CAPTURE_IFACE, portal_vtable, fake);
    if (r < 0) goto failed;
    r = sd_bus_add_object_vtable(bus, &session_slot, SESSION_PATH,
                                 SESSION_IFACE, session_vtable, fake);
    if (r < 0) goto failed;
    pthread_mutex_lock(&fake->mutex);
    fake->ready = true;
    pthread_cond_broadcast(&fake->condition);
    pthread_mutex_unlock(&fake->mutex);
    while (!atomic_load(&fake->stop)) {
        r = sd_bus_process(bus, NULL);
        if (r < 0) goto failed;
        if (r == 0) {
            r = sd_bus_wait(bus, UINT64_C(20000));
            if (r < 0) goto failed;
        }
    }
    goto out;
failed:
    pthread_mutex_lock(&fake->mutex);
    fake->service_error = r;
    fake->ready = true;
    pthread_cond_broadcast(&fake->condition);
    pthread_mutex_unlock(&fake->mutex);
out:
    sd_bus_slot_unref(session_slot);
    sd_bus_slot_unref(portal_slot);
    sd_bus_close_unref(bus);
    return NULL;
}

static bool wait_ready(fake_portal *fake) {
    struct timespec deadline;
    if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) return false;
    deadline.tv_sec += 5;
    pthread_mutex_lock(&fake->mutex);
    while (!fake->ready) {
        int r = pthread_cond_timedwait(&fake->condition, &fake->mutex, &deadline);
        if (r == ETIMEDOUT) break;
    }
    bool ready = fake->ready && fake->service_error == 0;
    pthread_mutex_unlock(&fake->mutex);
    return ready;
}

static unsigned fake_zones_count(fake_portal *fake) {
    pthread_mutex_lock(&fake->mutex);
    unsigned count = fake->zones_count;
    pthread_mutex_unlock(&fake->mutex);
    return count;
}

static void pump_portal(continuity_input_capture_portal *portal, unsigned attempts) {
    for (unsigned i = 0; i < attempts; i++) {
        struct pollfd fd = {
            .fd = continuity_input_capture_portal_bus_fd(portal),
            .events = (short)continuity_input_capture_portal_bus_events(portal)
        };
        (void)poll(&fd, 1, 10);
        (void)continuity_input_capture_portal_dispatch(portal);
    }
}

static void fake_init(fake_portal *fake) {
    memset(fake, 0, sizeof(*fake));
    pthread_mutex_init(&fake->mutex, NULL);
    pthread_cond_init(&fake->condition, NULL);
    atomic_init(&fake->stop, false);
    fake->peer_fd = -1;
    fake->version = 2U;
    fake->supported = 3U;
    fake->response_capabilities = 3U;
    fake->emit_initial_signals = true;
    fake->emit_activation_id = true;
    fake->emit_zones_changed = true;
}

static void fake_finish(fake_portal *fake, pthread_t thread) {
    atomic_store(&fake->stop, true);
    (void)pthread_join(thread, NULL);
    if (fake->peer_fd >= 0) close(fake->peer_fd);
    pthread_cond_destroy(&fake->condition);
    pthread_mutex_destroy(&fake->mutex);
}

static void test_v2_barrier_and_lifecycle(void) {
    fake_portal fake;
    fake_init(&fake);
    fake.emit_disabled_signal = true;
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, portal_thread, &fake) == 0);
    CHECK(wait_ready(&fake));
    continuity_input_capture_portal_result result = CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE;
    continuity_input_capture_portal *portal = continuity_input_capture_portal_open(
        CONTINUITY_INPUT_CAPTURE_EDGE_RIGHT, &result);
    if (!portal) fprintf(stderr, "v2 open failed result=%d service_error=%d create=%u start=%u zones=%u barrier=%u connect=%u enable=%u\n", (int)result, fake.service_error, fake.create_v2_count, fake.start_count, fake.zones_count, fake.barrier_count, fake.connect_count, fake.enable_count);
    CHECK(portal != NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_PORTAL_OK);
    if (portal) {
        CHECK(continuity_input_capture_portal_enabled(portal));
        CHECK(continuity_input_capture_portal_bus_fd(portal) >= 0);
        int fd = continuity_input_capture_portal_take_eis_fd(portal);
        CHECK(fd >= 0);
        CHECK(continuity_input_capture_portal_take_eis_fd(portal) < 0);
        if (fd >= 0) {
            CHECK(write(fd, "x", 1U) == 1);
            char byte = 0;
            CHECK(read(fake.peer_fd, &byte, 1U) == 1 && byte == 'x');
            close(fd);
        }
        for (unsigned i = 0; i < 100U && fake_zones_count(&fake) < 2U; i++)
            pump_portal(portal, 1U);
        CHECK(fake_zones_count(&fake) == 2U);
        CHECK(continuity_input_capture_portal_enabled(portal));
        /* ZonesChanged invalidates the old barrier and temporarily ends capture. */
        CHECK(!continuity_input_capture_portal_active(portal));
        continuity_input_capture_portal_event event;
        bool got_activation = false, got_zones = false, got_disabled = false;
        while (continuity_input_capture_portal_pop(portal, &event)) {
            if (event.type == CONTINUITY_INPUT_CAPTURE_PORTAL_ACTIVATED) {
                got_activation = true;
                CHECK(event.has_activation_id && event.activation_id == 88U);
                CHECK(event.has_barrier_id && event.barrier_id == 1U);
                CHECK(event.has_cursor_position && event.cursor_x == 3840.0);
            } else if (event.type == CONTINUITY_INPUT_CAPTURE_PORTAL_ZONES_CHANGED) {
                got_zones = true;
                CHECK(event.has_zone_set && event.zone_set == 1U);
            } else if (event.type == CONTINUITY_INPUT_CAPTURE_PORTAL_DISABLED) {
                got_disabled = true;
            }
        }
        CHECK(got_activation && got_zones && got_disabled);
        CHECK(continuity_input_capture_portal_disable(portal) ==
              CONTINUITY_INPUT_CAPTURE_PORTAL_OK);
        pump_portal(portal, 10U);
        CHECK(!continuity_input_capture_portal_active(portal));
        bool got_deactivation = false;
        while (continuity_input_capture_portal_pop(portal, &event))
            if (event.type == CONTINUITY_INPUT_CAPTURE_PORTAL_DEACTIVATED)
                got_deactivation = true;
        CHECK(got_deactivation);
        continuity_input_capture_portal_close(portal);
    }
    CHECK(fake.create_v2_count == 1U);
    CHECK(fake.start_count == 1U);
    CHECK(fake.selected_capabilities == 3U);
    CHECK(fake.persist_mode == 0U);
    CHECK(fake.zones_count == 2U);
    CHECK(fake.barrier_count == 2U);
    CHECK(fake.barrier_position[0] == 3840 && fake.barrier_position[1] == 0 &&
          fake.barrier_position[2] == 3840 && fake.barrier_position[3] == 1079);
    CHECK(fake.connect_count == 1U);
    /* ZonesChanged and Disabled can reach the client in separate D-Bus
     * dispatches; either one combined re-enable or two sequential re-enables
     * is valid before the test's explicit Disable. */
    CHECK(fake.enable_count >= 2U && fake.enable_count <= 3U);
    CHECK(fake.disable_count >= 1U);
    CHECK(fake.close_count == 1U);
    fake_finish(&fake, thread);
}

static void test_activation_id_state(void) {
    fake_portal fake;
    fake_init(&fake);
    fake.emit_zones_changed = false;
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, portal_thread, &fake) == 0);
    CHECK(wait_ready(&fake));
    continuity_input_capture_portal_result result = CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE;
    continuity_input_capture_portal *portal = continuity_input_capture_portal_open(
        CONTINUITY_INPUT_CAPTURE_EDGE_RIGHT, &result);
    CHECK(portal != NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_PORTAL_OK);
    if (portal) {
        uint32_t activation_id = 0;
        bool has_activation = false;
        for (unsigned i = 0; i < 100U && !has_activation; i++) {
            pump_portal(portal, 1U);
            has_activation = continuity_input_capture_portal_activation_id(
                portal, &activation_id);
        }
        CHECK(continuity_input_capture_portal_active(portal));
        CHECK(has_activation && activation_id == 88U);
        CHECK(continuity_input_capture_portal_disable(portal) ==
              CONTINUITY_INPUT_CAPTURE_PORTAL_OK);
        CHECK(!continuity_input_capture_portal_activation_id(portal,
                                                              &activation_id));
        continuity_input_capture_portal_close(portal);
    }
    fake_finish(&fake, thread);

    fake_init(&fake);
    fake.emit_activation_id = false;
    fake.emit_zones_changed = false;
    CHECK(pthread_create(&thread, NULL, portal_thread, &fake) == 0);
    CHECK(wait_ready(&fake));
    portal = continuity_input_capture_portal_open(
        CONTINUITY_INPUT_CAPTURE_EDGE_RIGHT, &result);
    CHECK(portal != NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_PORTAL_OK);
    if (portal) {
        for (unsigned i = 0; i < 100U &&
             !continuity_input_capture_portal_active(portal); i++)
            pump_portal(portal, 1U);
        uint32_t activation_id = 0;
        CHECK(continuity_input_capture_portal_active(portal));
        CHECK(!continuity_input_capture_portal_activation_id(portal,
                                                              &activation_id));
        continuity_input_capture_portal_close(portal);
    }
    fake_finish(&fake, thread);
}

static void test_v1_and_fail_closed(void) {
    fake_portal fake;
    fake_init(&fake);
    fake.version = 1U;
    fake.emit_initial_signals = false;
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, portal_thread, &fake) == 0);
    CHECK(wait_ready(&fake));
    continuity_input_capture_portal_result result = CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE;
    continuity_input_capture_portal *portal = continuity_input_capture_portal_open(
        CONTINUITY_INPUT_CAPTURE_EDGE_LEFT, &result);
    if (!portal) fprintf(stderr, "v1 open failed result=%d service_error=%d create=%u start=%u zones=%u barrier=%u connect=%u enable=%u\n", (int)result, fake.service_error, fake.create_v1_count, fake.start_count, fake.zones_count, fake.barrier_count, fake.connect_count, fake.enable_count);
    CHECK(portal != NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_PORTAL_OK);
    if (portal) continuity_input_capture_portal_close(portal);
    CHECK(fake.create_v1_count == 1U);
    CHECK(fake.start_count == 0U);
    CHECK(fake.selected_capabilities == 3U);
    CHECK(fake.barrier_position[0] == 0 && fake.barrier_position[1] == 0 &&
          fake.barrier_position[2] == 0 && fake.barrier_position[3] == 1079);
    CHECK(fake.connect_count == 1U);
    CHECK(fake.enable_count == 1U);

    portal = continuity_input_capture_portal_open(
        CONTINUITY_INPUT_CAPTURE_EDGE_TOP, &result);
    CHECK(portal != NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_PORTAL_OK);
    if (portal) continuity_input_capture_portal_close(portal);
    CHECK(fake.barrier_position[0] == 0 && fake.barrier_position[1] == 0 &&
          fake.barrier_position[2] == 1919 && fake.barrier_position[3] == 0);

    portal = continuity_input_capture_portal_open(
        CONTINUITY_INPUT_CAPTURE_EDGE_BOTTOM, &result);
    CHECK(portal != NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_PORTAL_OK);
    if (portal) continuity_input_capture_portal_close(portal);
    CHECK(fake.barrier_position[0] == 0 && fake.barrier_position[1] == 1080 &&
          fake.barrier_position[2] == 1919 && fake.barrier_position[3] == 1080);
    fake_finish(&fake, thread);

    fake_init(&fake);
    fake.deny_start = true;
    fake.emit_initial_signals = false;
    CHECK(pthread_create(&thread, NULL, portal_thread, &fake) == 0);
    CHECK(wait_ready(&fake));
    portal = continuity_input_capture_portal_open(
        CONTINUITY_INPUT_CAPTURE_EDGE_RIGHT, &result);
    CHECK(portal == NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_PORTAL_DENIED);
    CHECK(fake.start_count == 1U);
    CHECK(fake.connect_count == 0U);
    CHECK(fake.close_count == 1U);
    fake_finish(&fake, thread);

    fake_init(&fake);
    fake.fail_barrier = true;
    fake.emit_initial_signals = false;
    CHECK(pthread_create(&thread, NULL, portal_thread, &fake) == 0);
    CHECK(wait_ready(&fake));
    portal = continuity_input_capture_portal_open(
        CONTINUITY_INPUT_CAPTURE_EDGE_RIGHT, &result);
    CHECK(portal == NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_PORTAL_UNSUPPORTED);
    CHECK(fake.barrier_count == 1U);
    CHECK(fake.connect_count == 0U);
    CHECK(fake.close_count == 1U);
    fake_finish(&fake, thread);
}

int main(void) {
    test_v2_barrier_and_lifecycle();
    test_activation_id_state();
    test_v1_and_fail_closed();
    if (failures) {
        fprintf(stderr, "input-capture-portal tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("input-capture-portal tests: PASS");
    return 0;
}
