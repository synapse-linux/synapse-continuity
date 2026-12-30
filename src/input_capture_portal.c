// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_capture_portal.h"

#include <systemd/sd-bus.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#define PORTAL_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define INPUT_CAPTURE_IFACE "org.freedesktop.portal.InputCapture"
#define REQUEST_IFACE "org.freedesktop.portal.Request"
#define SESSION_IFACE "org.freedesktop.portal.Session"
#define REQUEST_MATCH \
    "type='signal',sender='org.freedesktop.portal.Desktop'," \
    "interface='org.freedesktop.portal.Request',member='Response'"
#define CALL_TIMEOUT_USEC UINT64_C(5000000)
#define CONSENT_TIMEOUT_USEC UINT64_C(120000000)
#define PATH_CAP 256U
#define TOKEN_CAP 33U
#define ZONE_MAX 32U
#define EVENT_QUEUE_CAP 32U
#define CAP_KEYBOARD 1U
#define CAP_POINTER 2U
#define CAP_REQUIRED (CAP_KEYBOARD | CAP_POINTER)
#define BARRIER_ID 1U

struct capture_zone {
    uint32_t width;
    uint32_t height;
    int32_t x;
    int32_t y;
};

struct continuity_input_capture_portal {
    sd_bus *bus;
    sd_bus_slot *activated_slot;
    sd_bus_slot *deactivated_slot;
    sd_bus_slot *disabled_slot;
    sd_bus_slot *zones_slot;
    sd_bus_slot *closed_slot;
    char session_path[PATH_CAP];
    continuity_input_capture_edge edge;
    int eis_fd;
    uint32_t zone_set;
    uint32_t activation_id;
    bool has_activation_id;
    continuity_input_capture_portal_event events[EVENT_QUEUE_CAP];
    size_t event_head;
    size_t event_count;
    bool enabled;
    bool active;
    bool failed;
    bool closed;
    bool zones_refresh_pending;
    bool enable_pending;
};

typedef struct {
    char token[TOKEN_CAP];
    bool done;
    bool malformed;
    uint32_t response_code;
    bool has_session;
    char session_path[PATH_CAP];
    bool has_capabilities;
    uint32_t capabilities;
    bool has_zones;
    struct capture_zone zones[ZONE_MAX];
    size_t zone_count;
    bool has_zone_set;
    uint32_t zone_set;
    bool has_failed_barriers;
    uint32_t failed_barriers[ZONE_MAX];
    size_t failed_barrier_count;
} request_response;

typedef struct {
    request_response response;
    bool has_response_code;
} request_state;

typedef enum {
    RESULT_SESSION = 0,
    RESULT_CAPABILITIES,
    RESULT_ZONES,
    RESULT_BARRIERS
} result_shape;

typedef struct {
    const char *key;
    char type;
    union {
        const char *string;
        uint32_t number;
    } value;
} portal_option;

static uint64_t monotonic_usec(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000) +
           (uint64_t)ts.tv_nsec / UINT64_C(1000);
}

static int random_token(char out[TOKEN_CAP]) {
    uint8_t bytes[16];
    size_t offset = 0;
    while (offset < sizeof(bytes)) {
        ssize_t n = getrandom(bytes + offset, sizeof(bytes) - offset, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        offset += (size_t)n;
    }
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(bytes); i++) {
        out[i * 2U] = hex[bytes[i] >> 4];
        out[i * 2U + 1U] = hex[bytes[i] & 0x0fU];
    }
    out[32] = '\0';
    return 0;
}

static int add_option(sd_bus_message *message, const portal_option *option) {
    if (!message || !option || !option->key) return -EINVAL;
    const char *signature = option->type == 's' ? "s" :
                            option->type == 'u' ? "u" : NULL;
    if (!signature) return -EINVAL;
    int r = sd_bus_message_open_container(message, 'e', "sv");
    if (r < 0) return r;
    r = sd_bus_message_append(message, "s", option->key);
    if (r < 0) return r;
    r = sd_bus_message_open_container(message, 'v', signature);
    if (r < 0) return r;
    if (option->type == 's')
        r = sd_bus_message_append(message, "s", option->value.string);
    else
        r = sd_bus_message_append(message, "u", option->value.number);
    if (r < 0) return r;
    r = sd_bus_message_close_container(message);
    if (r < 0) return r;
    return sd_bus_message_close_container(message);
}

static int append_options(sd_bus_message *message, const portal_option *options,
                          size_t count) {
    int r = sd_bus_message_open_container(message, 'a', "{sv}");
    if (r < 0) return r;
    for (size_t i = 0; i < count; i++) {
        r = add_option(message, &options[i]);
        if (r < 0) return r;
    }
    return sd_bus_message_close_container(message);
}

static bool token_from_options(const portal_option *options, size_t count,
                               char token[TOKEN_CAP]) {
    if (!options || !token) return false;
    for (size_t i = 0; i < count; i++) {
        if (options[i].key && strcmp(options[i].key, "handle_token") == 0 &&
            options[i].type == 's' && options[i].value.string) {
            size_t length = strlen(options[i].value.string);
            if (length == 0U || length >= TOKEN_CAP) return false;
            memcpy(token, options[i].value.string, length + 1U);
            return true;
        }
    }
    return false;
}

static int parse_zones(sd_bus_message *message, request_response *response) {
    int r = sd_bus_message_enter_container(message, 'a', "(uuii)");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(message, 'r', "uuii")) > 0) {
        if (response->zone_count >= ZONE_MAX) return -E2BIG;
        struct capture_zone *zone = &response->zones[response->zone_count];
        r = sd_bus_message_read(message, "uuii", &zone->width, &zone->height,
                                &zone->x, &zone->y);
        if (r < 0 || zone->width == 0U || zone->height == 0U)
            return r < 0 ? r : -EBADMSG;
        response->zone_count++;
        r = sd_bus_message_exit_container(message);
        if (r < 0) return r;
    }
    if (r < 0) return r;
    r = sd_bus_message_exit_container(message);
    if (r < 0) return r;
    response->has_zones = true;
    return 0;
}

static int parse_failed_barriers(sd_bus_message *message,
                                 request_response *response) {
    int r = sd_bus_message_enter_container(message, 'a', "u");
    if (r < 0) return r;
    for (;;) {
        uint32_t id = 0;
        r = sd_bus_message_read(message, "u", &id);
        if (r == 0) break;
        if (r < 0) return r;
        if (response->failed_barrier_count >= ZONE_MAX) return -E2BIG;
        response->failed_barriers[response->failed_barrier_count++] = id;
    }
    r = sd_bus_message_exit_container(message);
    if (r < 0) return r;
    response->has_failed_barriers = true;
    return 0;
}

static int parse_dictionary(sd_bus_message *message, request_response *response,
                            result_shape shape) {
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

        if (shape == RESULT_SESSION && strcmp(key, "session_handle") == 0) {
            const char *path = NULL;
            if (strcmp(contents, "o") != 0) return -EBADMSG;
            r = sd_bus_message_read(message, "o", &path);
            if (r < 0 || !path || sd_bus_object_path_is_valid(path) <= 0 ||
                strlen(path) >= sizeof(response->session_path))
                return r < 0 ? r : -EBADMSG;
            memcpy(response->session_path, path, strlen(path) + 1U);
            response->has_session = true;
        } else if ((shape == RESULT_CAPABILITIES || shape == RESULT_SESSION) &&
                   strcmp(key, "capabilities") == 0) {
            if (strcmp(contents, "u") != 0) return -EBADMSG;
            r = sd_bus_message_read(message, "u", &response->capabilities);
            if (r < 0) return r;
            response->has_capabilities = true;
        } else if (shape == RESULT_ZONES && strcmp(key, "zones") == 0) {
            if (strcmp(contents, "a(uuii)") != 0) return -EBADMSG;
            r = parse_zones(message, response);
            if (r < 0) return r;
        } else if (shape == RESULT_ZONES && strcmp(key, "zone_set") == 0) {
            if (strcmp(contents, "u") != 0) return -EBADMSG;
            r = sd_bus_message_read(message, "u", &response->zone_set);
            if (r < 0) return r;
            response->has_zone_set = true;
        } else if (shape == RESULT_BARRIERS && strcmp(key, "failed_barriers") == 0) {
            if (strcmp(contents, "au") != 0) return -EBADMSG;
            r = parse_failed_barriers(message, response);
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

static const char *last_component(const char *path) {
    if (!path) return NULL;
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* D-Bus callbacks use a separate wrapper so the expected response shape is not
 * encoded in portal data or confused with an untrusted reply field. */
typedef struct {
    request_state state;
    result_shape shape;
} request_callback_state;

static int response_cb(sd_bus_message *message, void *userdata,
                       sd_bus_error *ret_error) {
    (void)ret_error;
    request_callback_state *callback = userdata;
    request_state *state = callback ? &callback->state : NULL;
    if (!state || state->response.done) return 0;
    const char *component = last_component(sd_bus_message_get_path(message));
    if (!component || strcmp(component, state->response.token) != 0) return 0;
    int r = 0;
    if (state->has_response_code) {
        r = sd_bus_message_read(message, "u", &state->response.response_code);
        if (r < 0) {
            state->response.malformed = true;
            state->response.done = true;
            return 0;
        }
    }
    if (parse_dictionary(message, &state->response, callback->shape) < 0)
        state->response.malformed = true;
    state->response.done = true;
    return 0;
}

static int wait_response(sd_bus *bus, request_callback_state *callback,
                         uint64_t timeout_usec) {
    uint64_t start = monotonic_usec();
    if (start == 0U) return -EIO;
    uint64_t deadline = start + timeout_usec;
    while (!callback->state.response.done) {
        int r = sd_bus_process(bus, NULL);
        if (r < 0) return r;
        if (r > 0) continue;
        uint64_t now = monotonic_usec();
        if (now == 0U || now >= deadline) return -ETIMEDOUT;
        r = sd_bus_wait(bus, deadline - now);
        if (r < 0) return r;
    }
    return callback->state.response.malformed ? -EBADMSG : 0;
}

static int append_barrier_array(sd_bus_message *message, const int32_t position[4]) {
    int r = sd_bus_message_open_container(message, 'a', "a{sv}");
    if (r < 0) return r;
    r = sd_bus_message_open_container(message, 'a', "{sv}");
    if (r < 0) return r;
    portal_option id = {.key = "barrier_id", .type = 'u', .value.number = BARRIER_ID};
    r = add_option(message, &id);
    if (r < 0) return r;
    r = sd_bus_message_open_container(message, 'e', "sv");
    if (r < 0) return r;
    r = sd_bus_message_append(message, "s", "position");
    if (r < 0) return r;
    r = sd_bus_message_open_container(message, 'v', "(iiii)");
    if (r < 0) return r;
    r = sd_bus_message_append(message, "(iiii)", position[0], position[1],
                              position[2], position[3]);
    if (r < 0) return r;
    r = sd_bus_message_close_container(message);
    if (r < 0) return r;
    r = sd_bus_message_close_container(message);
    if (r < 0) return r;
    r = sd_bus_message_close_container(message);
    if (r < 0) return r;
    return sd_bus_message_close_container(message);
}

static int call_request(continuity_input_capture_portal *portal,
                        const char *member, const char *session_path,
                        const char *parent_window,
                        const portal_option *options, size_t option_count,
                        const int32_t barrier_position[4], uint32_t zone_set,
                        result_shape shape, bool consent, bool has_response_code,
                        request_response *out) {
    if (!portal || !portal->bus || !member || !out) return -EINVAL;
    request_callback_state callback;
    memset(&callback, 0, sizeof(callback));
    callback.shape = shape;
    callback.state.has_response_code = has_response_code;
    if (has_response_code) {
        if (!token_from_options(options, option_count,
                                callback.state.response.token)) return -EINVAL;
    }

    sd_bus_slot *response_slot = NULL;
    int r = 0;
    if (has_response_code) {
        r = sd_bus_add_match(portal->bus, &response_slot, REQUEST_MATCH,
                             response_cb, &callback);
        if (r < 0) return r;
    }
    sd_bus_message *call = NULL;
    sd_bus_message *reply = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    r = sd_bus_message_new_method_call(portal->bus, &call, PORTAL_NAME,
                                       PORTAL_PATH, INPUT_CAPTURE_IFACE, member);
    if (r < 0) goto out;
    if (session_path) {
        r = sd_bus_message_append(call, "o", session_path);
        if (r < 0) goto out;
    }
    if (parent_window) {
        r = sd_bus_message_append(call, "s", parent_window);
        if (r < 0) goto out;
    }
    r = append_options(call, options, option_count);
    if (r < 0) goto out;
    if (barrier_position) {
        r = append_barrier_array(call, barrier_position);
        if (r < 0) goto out;
        r = sd_bus_message_append(call, "u", zone_set);
        if (r < 0) goto out;
    }
    r = sd_bus_call(portal->bus, call, CALL_TIMEOUT_USEC, &error, &reply);
    if (r < 0) goto out;
    if (!has_response_code) {
        if (shape == RESULT_SESSION) {
            r = parse_dictionary(reply, out, shape);
            if (r >= 0 && (!out->has_session || !out->has_capabilities)) r = -EBADMSG;
        } else {
            r = -EINVAL;
        }
        goto out;
    }
    const char *request_path = NULL;
    r = sd_bus_message_read(reply, "o", &request_path);
    if (r < 0 || !request_path || sd_bus_object_path_is_valid(request_path) <= 0 ||
        strcmp(last_component(request_path), callback.state.response.token) != 0) {
        r = r < 0 ? r : -EBADMSG;
        goto out;
    }
    r = wait_response(portal->bus, &callback,
                      consent ? CONSENT_TIMEOUT_USEC : CALL_TIMEOUT_USEC);
    if (r < 0) goto out;
    if (callback.state.response.response_code != 0U) {
        r = -ECANCELED;
        goto out;
    }
    if (shape == RESULT_SESSION &&
        (!callback.state.response.has_session || !callback.state.response.has_capabilities)) {
        r = -EBADMSG;
        goto out;
    }
    if (shape == RESULT_CAPABILITIES && !callback.state.response.has_capabilities) {
        r = -EBADMSG;
        goto out;
    }
    if (shape == RESULT_ZONES &&
        (!callback.state.response.has_zones || !callback.state.response.has_zone_set)) {
        r = -EBADMSG;
        goto out;
    }
    if (shape == RESULT_BARRIERS && !callback.state.response.has_failed_barriers) {
        r = -EBADMSG;
        goto out;
    }
    *out = callback.state.response;
    r = 0;
out:
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(call);
    sd_bus_slot_unref(response_slot);
    return r;
}

static int call_empty_options(continuity_input_capture_portal *portal,
                              const char *interface, const char *member,
                              const char *session_path) {
    sd_bus_message *call = NULL;
    sd_bus_message *reply = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    int r = sd_bus_message_new_method_call(portal->bus, &call, PORTAL_NAME,
                                           PORTAL_PATH, interface, member);
    if (r < 0) goto out;
    if (session_path) {
        r = sd_bus_message_append(call, "o", session_path);
        if (r < 0) goto out;
    }
    r = sd_bus_message_open_container(call, 'a', "{sv}");
    if (r < 0) goto out;
    r = sd_bus_message_close_container(call);
    if (r < 0) goto out;
    r = sd_bus_call(portal->bus, call, CALL_TIMEOUT_USEC, &error, &reply);
out:
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(call);
    return r;
}

static int connect_to_eis(continuity_input_capture_portal *portal) {
    sd_bus_message *reply = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *call = NULL;
    int r = sd_bus_message_new_method_call(portal->bus, &call, PORTAL_NAME,
                                           PORTAL_PATH, INPUT_CAPTURE_IFACE,
                                           "ConnectToEIS");
    if (r < 0) goto out;
    r = sd_bus_message_append(call, "o", portal->session_path);
    if (r < 0) goto out;
    r = sd_bus_message_open_container(call, 'a', "{sv}");
    if (r < 0) goto out;
    r = sd_bus_message_close_container(call);
    if (r < 0) goto out;
    r = sd_bus_call(portal->bus, call, CALL_TIMEOUT_USEC, &error, &reply);
    if (r < 0) goto out;
    int received_fd = -1;
    r = sd_bus_message_read(reply, "h", &received_fd);
    if (r < 0 || received_fd < 0) {
        r = r < 0 ? r : -EBADMSG;
        goto out;
    }
    portal->eis_fd = fcntl(received_fd, F_DUPFD_CLOEXEC, 3);
    if (portal->eis_fd < 0) r = -errno;
out:
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(call);
    return r;
}

static int compute_barrier(const struct capture_zone *zones, size_t count,
                           continuity_input_capture_edge edge,
                           int32_t position[4]) {
    if (!zones || count == 0U || !position) return -ENODATA;
    size_t selected = 0;
    int64_t selected_edge = 0;
    int64_t selected_span = -1;
    for (size_t i = 0; i < count; i++) {
        int64_t left = zones[i].x;
        int64_t top = zones[i].y;
        int64_t right = left + (int64_t)zones[i].width;
        int64_t bottom = top + (int64_t)zones[i].height;
        int64_t boundary = 0;
        int64_t span = 0;
        switch (edge) {
        case CONTINUITY_INPUT_CAPTURE_EDGE_LEFT:
            boundary = left;
            span = zones[i].height;
            break;
        case CONTINUITY_INPUT_CAPTURE_EDGE_RIGHT:
            boundary = right;
            span = zones[i].height;
            break;
        case CONTINUITY_INPUT_CAPTURE_EDGE_TOP:
            boundary = top;
            span = zones[i].width;
            break;
        case CONTINUITY_INPUT_CAPTURE_EDGE_BOTTOM:
            boundary = bottom;
            span = zones[i].width;
            break;
        default:
            return -EINVAL;
        }
        bool better = i == 0U;
        if (!better) {
            if (edge == CONTINUITY_INPUT_CAPTURE_EDGE_LEFT ||
                edge == CONTINUITY_INPUT_CAPTURE_EDGE_TOP)
                better = boundary < selected_edge ||
                         (boundary == selected_edge && span > selected_span);
            else
                better = boundary > selected_edge ||
                         (boundary == selected_edge && span > selected_span);
        }
        if (better) {
            selected = i;
            selected_edge = boundary;
            selected_span = span;
        }
        if (right < INT32_MIN || right > (int64_t)INT32_MAX + 1 ||
            bottom < INT32_MIN || bottom > (int64_t)INT32_MAX + 1 ||
            left < INT32_MIN || left > INT32_MAX ||
            top < INT32_MIN || top > INT32_MAX)
            return -ERANGE;
    }
    int64_t x = zones[selected].x;
    int64_t y = zones[selected].y;
    int64_t right_inclusive = x + (int64_t)zones[selected].width - 1;
    int64_t bottom_inclusive = y + (int64_t)zones[selected].height - 1;
    int64_t right_edge = x + (int64_t)zones[selected].width;
    int64_t bottom_edge = y + (int64_t)zones[selected].height;
    switch (edge) {
    case CONTINUITY_INPUT_CAPTURE_EDGE_LEFT:
        position[0] = (int32_t)x; position[1] = (int32_t)y;
        position[2] = (int32_t)x; position[3] = (int32_t)bottom_inclusive;
        break;
    case CONTINUITY_INPUT_CAPTURE_EDGE_RIGHT:
        if (right_edge > INT32_MAX) return -ERANGE;
        position[0] = (int32_t)right_edge; position[1] = (int32_t)y;
        position[2] = (int32_t)right_edge; position[3] = (int32_t)bottom_inclusive;
        break;
    case CONTINUITY_INPUT_CAPTURE_EDGE_TOP:
        position[0] = (int32_t)x; position[1] = (int32_t)y;
        position[2] = (int32_t)right_inclusive; position[3] = (int32_t)y;
        break;
    case CONTINUITY_INPUT_CAPTURE_EDGE_BOTTOM:
        if (bottom_edge > INT32_MAX) return -ERANGE;
        position[0] = (int32_t)x; position[1] = (int32_t)bottom_edge;
        position[2] = (int32_t)right_inclusive; position[3] = (int32_t)bottom_edge;
        break;
    default:
        return -EINVAL;
    }
    return 0;
}

static int get_zones(continuity_input_capture_portal *portal,
                     request_response *response) {
    char token[TOKEN_CAP];
    if (random_token(token) != 0) return -EIO;
    portal_option options[] = {{.key = "handle_token", .type = 's', .value.string = token}};
    memset(response, 0, sizeof(*response));
    return call_request(portal, "GetZones", portal->session_path, NULL,
                        options, 1U, NULL, 0U, RESULT_ZONES, false, true,
                        response);
}

static int set_pointer_barrier(continuity_input_capture_portal *portal,
                               const request_response *zones) {
    int32_t position[4];
    int r = compute_barrier(zones->zones, zones->zone_count, portal->edge, position);
    if (r < 0) return r;
    char token[TOKEN_CAP];
    if (random_token(token) != 0) return -EIO;
    portal_option options[] = {{.key = "handle_token", .type = 's', .value.string = token}};
    request_response response;
    memset(&response, 0, sizeof(response));
    r = call_request(portal, "SetPointerBarriers", portal->session_path, NULL,
                     options, 1U, position, zones->zone_set, RESULT_BARRIERS,
                     false, true, &response);
    if (r < 0) return r;
    for (size_t i = 0; i < response.failed_barrier_count; i++)
        if (response.failed_barriers[i] == BARRIER_ID) return -ENOTSUP;
    portal->zone_set = zones->zone_set;
    return 0;
}

static int add_session_matches(continuity_input_capture_portal *portal);

static int enable_session(continuity_input_capture_portal *portal) {
    int r = call_empty_options(portal, INPUT_CAPTURE_IFACE, "Enable",
                               portal->session_path);
    if (r >= 0) portal->enabled = true;
    return r;
}

static int configure_zones_and_barrier(continuity_input_capture_portal *portal) {
    request_response zones;
    int r = get_zones(portal, &zones);
    if (r < 0) return r;
    return set_pointer_barrier(portal, &zones);
}

static bool event_push(continuity_input_capture_portal *portal,
                       const continuity_input_capture_portal_event *event) {
    if (portal->event_count >= EVENT_QUEUE_CAP) {
        portal->failed = true;
        portal->event_count = 0;
        portal->event_head = 0;
        portal->active = false;
        return false;
    }
    size_t tail = (portal->event_head + portal->event_count) % EVENT_QUEUE_CAP;
    portal->events[tail] = *event;
    portal->event_count++;
    return true;
}

static int read_signal_options(sd_bus_message *message,
                               const char *expected_session,
                               continuity_input_capture_portal_event *event) {
    const char *session = NULL;
    int r = sd_bus_message_read(message, "o", &session);
    if (r < 0 || !session || !expected_session ||
        strcmp(session, expected_session) != 0) return r < 0 ? r : -EBADMSG;
    r = sd_bus_message_enter_container(message, 'a', "{sv}");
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
        if (strcmp(key, "activation_id") == 0) {
            if (strcmp(contents, "u") != 0) return -EBADMSG;
            r = sd_bus_message_read(message, "u", &event->activation_id);
            if (r < 0) return r;
            event->has_activation_id = true;
        } else if (strcmp(key, "barrier_id") == 0) {
            if (strcmp(contents, "u") != 0) return -EBADMSG;
            r = sd_bus_message_read(message, "u", &event->barrier_id);
            if (r < 0) return r;
            event->has_barrier_id = true;
        } else if (strcmp(key, "zone_set") == 0) {
            if (strcmp(contents, "u") != 0) return -EBADMSG;
            r = sd_bus_message_read(message, "u", &event->zone_set);
            if (r < 0) return r;
            event->has_zone_set = true;
        } else if (strcmp(key, "cursor_position") == 0) {
            if (strcmp(contents, "(dd)") != 0) return -EBADMSG;
            r = sd_bus_message_read(message, "(dd)", &event->cursor_x, &event->cursor_y);
            if (r < 0 || !isfinite(event->cursor_x) || !isfinite(event->cursor_y))
                return r < 0 ? r : -EBADMSG;
            event->has_cursor_position = true;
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

static int portal_signal_cb(sd_bus_message *message, void *userdata,
                            sd_bus_error *ret_error) {
    (void)ret_error;
    continuity_input_capture_portal *portal = userdata;
    if (!portal || portal->failed) return 0;
    const char *member = sd_bus_message_get_member(message);
    if (!member) {
        portal->failed = true;
        return 0;
    }
    continuity_input_capture_portal_event event;
    memset(&event, 0, sizeof(event));
    if (strcmp(member, "Activated") == 0 || strcmp(member, "Deactivated") == 0 ||
        strcmp(member, "Disabled") == 0 || strcmp(member, "ZonesChanged") == 0) {
        if (read_signal_options(message, portal->session_path, &event) < 0) {
            portal->failed = true;
            return 0;
        }
    }
    if (strcmp(member, "Activated") == 0) {
        event.type = CONTINUITY_INPUT_CAPTURE_PORTAL_ACTIVATED;
        portal->active = true;
        portal->has_activation_id = event.has_activation_id;
        portal->activation_id = event.activation_id;
    } else if (strcmp(member, "Deactivated") == 0) {
        event.type = CONTINUITY_INPUT_CAPTURE_PORTAL_DEACTIVATED;
        portal->active = false;
        portal->has_activation_id = false;
    } else if (strcmp(member, "Disabled") == 0) {
        event.type = CONTINUITY_INPUT_CAPTURE_PORTAL_DISABLED;
        portal->active = false;
        portal->has_activation_id = false;
        portal->enabled = false;
        portal->enable_pending = true;
    } else if (strcmp(member, "ZonesChanged") == 0) {
        event.type = CONTINUITY_INPUT_CAPTURE_PORTAL_ZONES_CHANGED;
        portal->active = false;
        portal->has_activation_id = false;
        portal->enabled = false;
        portal->zones_refresh_pending = true;
    } else if (strcmp(member, "Closed") == 0) {
        event.type = CONTINUITY_INPUT_CAPTURE_PORTAL_CLOSED;
        portal->active = false;
        portal->has_activation_id = false;
        portal->enabled = false;
        portal->closed = true;
        portal->failed = true;
    } else {
        return 0;
    }
    (void)event_push(portal, &event);
    return 0;
}

static int add_match(continuity_input_capture_portal *portal,
                     sd_bus_slot **slot, const char *interface,
                     const char *member, sd_bus_message_handler_t callback) {
    char match[PATH_CAP + 256U];
    int n = snprintf(match, sizeof(match),
                     "type='signal',sender='%s',path='%s',interface='%s',member='%s'",
                     PORTAL_NAME, portal->session_path, interface, member);
    if (n <= 0 || (size_t)n >= sizeof(match)) return -ENAMETOOLONG;
    return sd_bus_add_match(portal->bus, slot, match, callback, portal);
}

static int add_session_matches(continuity_input_capture_portal *portal) {
    int r = add_match(portal, &portal->activated_slot, INPUT_CAPTURE_IFACE,
                      "Activated", portal_signal_cb);
    if (r < 0) return r;
    r = add_match(portal, &portal->deactivated_slot, INPUT_CAPTURE_IFACE,
                  "Deactivated", portal_signal_cb);
    if (r < 0) return r;
    r = add_match(portal, &portal->disabled_slot, INPUT_CAPTURE_IFACE,
                  "Disabled", portal_signal_cb);
    if (r < 0) return r;
    r = add_match(portal, &portal->zones_slot, INPUT_CAPTURE_IFACE,
                  "ZonesChanged", portal_signal_cb);
    if (r < 0) return r;
    return add_match(portal, &portal->closed_slot, SESSION_IFACE,
                     "Closed", portal_signal_cb);
}

static int call_create_v2(continuity_input_capture_portal *portal,
                          request_response *response) {
    char token[TOKEN_CAP];
    if (random_token(token) != 0) return -EIO;
    portal_option options[] = {{.key = "session_handle_token", .type = 's',
                                .value.string = token}};
    sd_bus_message *call = NULL;
    sd_bus_message *reply = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    int r = sd_bus_message_new_method_call(portal->bus, &call, PORTAL_NAME,
                                           PORTAL_PATH, INPUT_CAPTURE_IFACE,
                                           "CreateSession2");
    if (r < 0) goto out;
    r = append_options(call, options, 1U);
    if (r < 0) goto out;
    r = sd_bus_call(portal->bus, call, CALL_TIMEOUT_USEC, &error, &reply);
    if (r < 0) goto out;
    memset(response, 0, sizeof(*response));
    r = parse_dictionary(reply, response, RESULT_SESSION);
    if (r >= 0 && !response->has_session) r = -EBADMSG;
    /* CreateSession2 returns a session_handle; capabilities are negotiated by
     * Start, not by session creation. */
out:
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(call);
    return r;
}

static int start_v2(continuity_input_capture_portal *portal,
                    request_response *response) {
    char token[TOKEN_CAP];
    if (random_token(token) != 0) return -EIO;
    portal_option options[] = {
        {.key = "handle_token", .type = 's', .value.string = token},
        {.key = "capabilities", .type = 'u', .value.number = CAP_REQUIRED},
        {.key = "persist_mode", .type = 'u', .value.number = 0U}
    };
    memset(response, 0, sizeof(*response));
    return call_request(portal, "Start", portal->session_path, "", options,
                        sizeof(options) / sizeof(options[0]), NULL, 0U,
                        RESULT_CAPABILITIES, true, true, response);
}

static int create_v1(continuity_input_capture_portal *portal,
                     request_response *response) {
    char request_token[TOKEN_CAP];
    char session_token[TOKEN_CAP];
    if (random_token(request_token) != 0 || random_token(session_token) != 0)
        return -EIO;
    portal_option options[] = {
        {.key = "handle_token", .type = 's', .value.string = request_token},
        {.key = "session_handle_token", .type = 's', .value.string = session_token},
        {.key = "capabilities", .type = 'u', .value.number = CAP_REQUIRED}
    };
    memset(response, 0, sizeof(*response));
    return call_request(portal, "CreateSession", NULL, "", options,
                        sizeof(options) / sizeof(options[0]), NULL, 0U,
                        RESULT_SESSION, true, true, response);
}

static int close_session(continuity_input_capture_portal *portal) {
    if (!portal || !portal->bus || !portal->session_path[0]) return 0;
    if (portal->enabled)
        (void)call_empty_options(portal, INPUT_CAPTURE_IFACE, "Disable",
                                 portal->session_path);
    portal->enabled = false;
    portal->active = false;
    sd_bus_message *reply = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(portal->bus, PORTAL_NAME, portal->session_path,
                               SESSION_IFACE, "Close", &error, &reply, "");
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    portal->session_path[0] = '\0';
    return r;
}

static continuity_input_capture_portal_result map_error(int r) {
    if (r == -ETIMEDOUT) return CONTINUITY_INPUT_CAPTURE_PORTAL_TIMEOUT;
    if (r == -ECANCELED) return CONTINUITY_INPUT_CAPTURE_PORTAL_DENIED;
    if (r == -ENOTSUP || r == -ENODATA || r == -ERANGE) return CONTINUITY_INPUT_CAPTURE_PORTAL_UNSUPPORTED;
    if (r == -EBADMSG || r == -E2BIG) return CONTINUITY_INPUT_CAPTURE_PORTAL_PROTOCOL;
    if (r == -ENOENT || r == -ENOSYS || r == -EOPNOTSUPP) return CONTINUITY_INPUT_CAPTURE_PORTAL_UNAVAILABLE;
    return CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE;
}

continuity_input_capture_portal *continuity_input_capture_portal_open(
    continuity_input_capture_edge edge,
    continuity_input_capture_portal_result *result) {
    if (result) *result = CONTINUITY_INPUT_CAPTURE_PORTAL_ARGUMENT;
    if (edge < CONTINUITY_INPUT_CAPTURE_EDGE_LEFT ||
        edge > CONTINUITY_INPUT_CAPTURE_EDGE_BOTTOM) return NULL;
    continuity_input_capture_portal *portal = calloc(1, sizeof(*portal));
    if (!portal) {
        if (result) *result = CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE;
        return NULL;
    }
    portal->eis_fd = -1;
    portal->edge = edge;
    int r = sd_bus_open_user(&portal->bus);
    if (r < 0) {
        if (result) *result = CONTINUITY_INPUT_CAPTURE_PORTAL_NO_SESSION_BUS;
        continuity_input_capture_portal_close(portal);
        return NULL;
    }
    sd_bus_error error = SD_BUS_ERROR_NULL;
    uint32_t version = 0;
    uint32_t supported = 0;
    r = sd_bus_get_property_trivial(portal->bus, PORTAL_NAME, PORTAL_PATH,
                                    INPUT_CAPTURE_IFACE, "version", &error,
                                    'u', &version);
    sd_bus_error_free(&error);
    error = SD_BUS_ERROR_NULL;
    if (r >= 0)
        r = sd_bus_get_property_trivial(portal->bus, PORTAL_NAME, PORTAL_PATH,
                                        INPUT_CAPTURE_IFACE,
                                        "SupportedCapabilities", &error,
                                        'u', &supported);
    sd_bus_error_free(&error);
    if (r < 0) {
        if (result) *result = CONTINUITY_INPUT_CAPTURE_PORTAL_UNAVAILABLE;
        continuity_input_capture_portal_close(portal);
        return NULL;
    }
    if (version < 1U || (supported & CAP_REQUIRED) != CAP_REQUIRED ||
        (version < 2U && version != 1U)) {
        if (result) *result = CONTINUITY_INPUT_CAPTURE_PORTAL_UNSUPPORTED;
        continuity_input_capture_portal_close(portal);
        return NULL;
    }

    request_response response;
    memset(&response, 0, sizeof(response));
    if (version >= 2U) {
        r = call_create_v2(portal, &response);
        if (r >= 0) {
            memcpy(portal->session_path, response.session_path,
                   strlen(response.session_path) + 1U);
            r = add_session_matches(portal);
        }
        if (r >= 0) {
            r = start_v2(portal, &response);
            if (r >= 0 && (response.capabilities & CAP_REQUIRED) != CAP_REQUIRED)
                r = -ENOTSUP;
        }
    } else {
        r = create_v1(portal, &response);
        if (r >= 0 && (response.capabilities & CAP_REQUIRED) != CAP_REQUIRED)
            r = -ENOTSUP;
        if (r >= 0) {
            memcpy(portal->session_path, response.session_path,
                   strlen(response.session_path) + 1U);
            r = add_session_matches(portal);
        }
    }
    if (r >= 0) r = configure_zones_and_barrier(portal);
    if (r >= 0) r = connect_to_eis(portal);
    /* ConnectToEIS must precede the first Enable call. */
    if (r >= 0) r = enable_session(portal);
    if (r < 0) {
        if (result) *result = map_error(r);
        continuity_input_capture_portal_close(portal);
        return NULL;
    }
    if (result) *result = CONTINUITY_INPUT_CAPTURE_PORTAL_OK;
    return portal;
}

int continuity_input_capture_portal_take_eis_fd(
    continuity_input_capture_portal *portal) {
    if (!portal || portal->eis_fd < 0) return -1;
    int fd = portal->eis_fd;
    portal->eis_fd = -1;
    return fd;
}

continuity_input_capture_portal_result continuity_input_capture_portal_dispatch(
    continuity_input_capture_portal *portal) {
    if (!portal || !portal->bus) return CONTINUITY_INPUT_CAPTURE_PORTAL_ARGUMENT;
    if (portal->failed) return CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE;
    for (;;) {
        int r = sd_bus_process(portal->bus, NULL);
        if (r < 0) {
            portal->failed = true;
            portal->active = false;
            return CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE;
        }
        if (r == 0) break;
    }
    if (!portal->failed && portal->zones_refresh_pending) {
        portal->zones_refresh_pending = false;
        portal->enable_pending = false;
        int r = configure_zones_and_barrier(portal);
        if (r >= 0) r = enable_session(portal);
        if (r < 0) {
            portal->failed = true;
            portal->enabled = false;
            portal->active = false;
        }
    } else if (!portal->failed && portal->enable_pending) {
        portal->enable_pending = false;
        int r = enable_session(portal);
        if (r < 0) {
            portal->failed = true;
            portal->enabled = false;
            portal->active = false;
        }
    }
    return portal->failed ? CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE :
           CONTINUITY_INPUT_CAPTURE_PORTAL_OK;
}

int continuity_input_capture_portal_bus_fd(
    const continuity_input_capture_portal *portal) {
    return portal && portal->bus && !portal->failed ? sd_bus_get_fd(portal->bus) : -1;
}

int continuity_input_capture_portal_bus_events(
    const continuity_input_capture_portal *portal) {
    return portal && portal->bus && !portal->failed ? sd_bus_get_events(portal->bus) : 0;
}

uint64_t continuity_input_capture_portal_bus_timeout(
    const continuity_input_capture_portal *portal) {
    uint64_t timeout = UINT64_MAX;
    if (!portal || !portal->bus || portal->failed ||
        sd_bus_get_timeout(portal->bus, &timeout) < 0) return UINT64_MAX;
    return timeout;
}

bool continuity_input_capture_portal_enabled(
    const continuity_input_capture_portal *portal) {
    return portal && portal->enabled && !portal->failed;
}

bool continuity_input_capture_portal_active(
    const continuity_input_capture_portal *portal) {
    return portal && portal->active && !portal->failed;
}

bool continuity_input_capture_portal_activation_id(
    const continuity_input_capture_portal *portal, uint32_t *activation_id_out) {
    if (!portal || !activation_id_out || !portal->active || portal->failed ||
        !portal->has_activation_id)
        return false;
    *activation_id_out = portal->activation_id;
    return true;
}

bool continuity_input_capture_portal_failed(
    const continuity_input_capture_portal *portal) {
    return !portal || portal->failed;
}

continuity_input_capture_portal_result continuity_input_capture_portal_refresh_zones(
    continuity_input_capture_portal *portal) {
    if (!portal || !portal->bus || !portal->session_path[0] || portal->failed)
        return CONTINUITY_INPUT_CAPTURE_PORTAL_ARGUMENT;
    portal->zones_refresh_pending = false;
    portal->enable_pending = false;
    int r = configure_zones_and_barrier(portal);
    if (r >= 0) r = enable_session(portal);
    if (r < 0) {
        portal->failed = true;
        portal->enabled = false;
        portal->active = false;
        return map_error(r);
    }
    return CONTINUITY_INPUT_CAPTURE_PORTAL_OK;
}

continuity_input_capture_portal_result continuity_input_capture_portal_disable(
    continuity_input_capture_portal *portal) {
    if (!portal || !portal->bus || !portal->session_path[0] || portal->failed)
        return CONTINUITY_INPUT_CAPTURE_PORTAL_ARGUMENT;
    int r = call_empty_options(portal, INPUT_CAPTURE_IFACE, "Disable",
                               portal->session_path);
    if (r < 0) {
        portal->failed = true;
        portal->active = false;
        return map_error(r);
    }
    portal->enabled = false;
    portal->active = false;
    return CONTINUITY_INPUT_CAPTURE_PORTAL_OK;
}

bool continuity_input_capture_portal_pop(
    continuity_input_capture_portal *portal,
    continuity_input_capture_portal_event *event) {
    if (!portal || !event || portal->event_count == 0U) return false;
    *event = portal->events[portal->event_head];
    memset(&portal->events[portal->event_head], 0,
           sizeof(portal->events[portal->event_head]));
    portal->event_head = (portal->event_head + 1U) % EVENT_QUEUE_CAP;
    portal->event_count--;
    return true;
}

void continuity_input_capture_portal_close(
    continuity_input_capture_portal *portal) {
    if (!portal) return;
    if (portal->bus && portal->session_path[0]) (void)close_session(portal);
    if (portal->eis_fd >= 0) close(portal->eis_fd);
    sd_bus_slot_unref(portal->closed_slot);
    sd_bus_slot_unref(portal->zones_slot);
    sd_bus_slot_unref(portal->disabled_slot);
    sd_bus_slot_unref(portal->deactivated_slot);
    sd_bus_slot_unref(portal->activated_slot);
    sd_bus_close_unref(portal->bus);
    free(portal);
}
