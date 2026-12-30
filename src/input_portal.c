// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_portal.h"

#include <systemd/sd-bus.h>

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#define PORTAL_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define REMOTE_DESKTOP_IFACE "org.freedesktop.portal.RemoteDesktop"
#define PORTAL_REQUEST_IFACE "org.freedesktop.portal.Request"
#define PORTAL_SESSION_IFACE "org.freedesktop.portal.Session"
#define PORTAL_REQUEST_MATCH \
    "type='signal',sender='org.freedesktop.portal.Desktop'," \
    "interface='org.freedesktop.portal.Request',member='Response'"
#define PORTAL_CALL_TIMEOUT_USEC UINT64_C(5000000)
#define PORTAL_CONSENT_TIMEOUT_USEC UINT64_C(120000000)
#define PORTAL_PATH_CAP 256U
#define PORTAL_TOKEN_CAP 33U
#define PORTAL_DEVICE_KEYBOARD 1U
#define PORTAL_DEVICE_POINTER 2U

struct continuity_input_portal_session {
    sd_bus *bus;
    char session_path[PORTAL_PATH_CAP];
    int eis_fd;
    bool eis_fd_taken;
};

typedef struct {
    char token[PORTAL_TOKEN_CAP];
    bool done;
    bool malformed;
    uint32_t response_code;
    bool has_session_path;
    char session_path[PORTAL_PATH_CAP];
    bool has_devices;
    uint32_t devices;
} portal_response;

typedef enum {
    PORTAL_RESULT_NONE = 0,
    PORTAL_RESULT_SESSION_PATH,
    PORTAL_RESULT_DEVICE_TYPES
} portal_result_kind;

typedef struct {
    const char *key;
    char type;
    union {
        const char *string;
        uint32_t number;
    } value;
} portal_option;

static int random_token(char out[PORTAL_TOKEN_CAP]) {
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

static int copy_request_token(const portal_option *options, size_t count,
                              char token[PORTAL_TOKEN_CAP]) {
    if (!options || !token) return -EINVAL;
    for (size_t i = 0; i < count; i++) {
        if (options[i].key && strcmp(options[i].key, "handle_token") == 0 &&
            options[i].type == 's' && options[i].value.string) {
            size_t length = strlen(options[i].value.string);
            if (length == 0U || length >= PORTAL_TOKEN_CAP) return -EINVAL;
            memcpy(token, options[i].value.string, length + 1U);
            return 0;
        }
    }
    return -EINVAL;
}

static int append_option(sd_bus_message *message, const portal_option *option) {
    if (!message || !option || !option->key) return -EINVAL;
    const char *signature = (option->type == 's') ? "s" :
                            (option->type == 'u') ? "u" : NULL;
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
        r = append_option(message, &options[i]);
        if (r < 0) return r;
    }
    return sd_bus_message_close_container(message);
}

static const char *last_path_component(const char *path) {
    if (!path) return NULL;
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int parse_response_dictionary(sd_bus_message *message,
                                     portal_response *response,
                                     portal_result_kind result_kind) {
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

        if (result_kind == PORTAL_RESULT_SESSION_PATH &&
            strcmp(key, "session_handle") == 0) {
            const char *path = NULL;
            if (strcmp(contents, "s") == 0 || strcmp(contents, "o") == 0) {
                r = sd_bus_message_read(message, contents, &path);
                if (r < 0 || !path || sd_bus_object_path_is_valid(path) <= 0 ||
                    strlen(path) >= sizeof(response->session_path))
                    return r < 0 ? r : -EBADMSG;
                memcpy(response->session_path, path, strlen(path) + 1U);
                response->has_session_path = true;
            } else {
                return -EBADMSG;
            }
        } else if (result_kind == PORTAL_RESULT_DEVICE_TYPES &&
                   strcmp(key, "devices") == 0) {
            if (strcmp(contents, "u") != 0) return -EBADMSG;
            r = sd_bus_message_read(message, "u", &response->devices);
            if (r < 0) return r;
            response->has_devices = true;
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

/* The callback needs the expected result shape in addition to its token. */
typedef struct {
    portal_response response;
    portal_result_kind result_kind;
} portal_request_state;

static int on_portal_response_kind(sd_bus_message *message, void *userdata,
                                   sd_bus_error *ret_error) {
    (void)ret_error;
    portal_request_state *state = userdata;
    if (!state || state->response.done) return 0;
    const char *path = sd_bus_message_get_path(message);
    const char *component = last_path_component(path);
    if (!component || strcmp(component, state->response.token) != 0) return 0;

    int r = sd_bus_message_read(message, "u", &state->response.response_code);
    if (r < 0) {
        state->response.malformed = true;
    } else {
        r = parse_response_dictionary(message, &state->response,
                                      state->result_kind);
        if (r < 0) state->response.malformed = true;
    }
    state->response.done = true;
    return 0;
}

static uint64_t monotonic_usec(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000) +
           (uint64_t)ts.tv_nsec / UINT64_C(1000);
}

static int wait_for_response(sd_bus *bus, portal_request_state *state,
                             uint64_t timeout_usec) {
    uint64_t start = monotonic_usec();
    if (start == 0) return -EIO;
    uint64_t deadline = start + timeout_usec;
    while (!state->response.done) {
        int r = sd_bus_process(bus, NULL);
        if (r < 0) return r;
        if (r > 0) continue;
        uint64_t now = monotonic_usec();
        if (now == 0 || now >= deadline) return -ETIMEDOUT;
        r = sd_bus_wait(bus, deadline - now);
        if (r < 0) return r;
    }
    return state->response.malformed ? -EBADMSG : 0;
}

static int call_request(continuity_input_portal_session *session,
                        const char *member, const char *session_path,
                        const portal_option *options, size_t option_count,
                        portal_result_kind result_kind, bool wait_for_user,
                        portal_response *result) {
    if (!session || !session->bus || !member || !result) return -EINVAL;
    portal_request_state state;
    memset(&state, 0, sizeof(state));
    state.result_kind = result_kind;
    if (copy_request_token(options, option_count, state.response.token) < 0)
        return -EINVAL;

    sd_bus_slot *slot = NULL;
    int r = sd_bus_add_match(session->bus, &slot, PORTAL_REQUEST_MATCH,
                             on_portal_response_kind, &state);
    if (r < 0) return r;

    sd_bus_message *call = NULL;
    sd_bus_message *reply = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    r = sd_bus_message_new_method_call(session->bus, &call, PORTAL_NAME,
                                       PORTAL_PATH, REMOTE_DESKTOP_IFACE, member);
    if (r < 0) goto out;
    if (session_path) {
        r = sd_bus_message_append(call, "o", session_path);
        if (r < 0) goto out;
    }
    if (strcmp(member, "Start") == 0) {
        r = sd_bus_message_append(call, "s", "");
        if (r < 0) goto out;
    }
    r = append_options(call, options, option_count);
    if (r < 0) goto out;
    r = sd_bus_call(session->bus, call, PORTAL_CALL_TIMEOUT_USEC, &error, &reply);
    if (r < 0) goto out;

    const char *request_path = NULL;
    r = sd_bus_message_read(reply, "o", &request_path);
    if (r < 0 || !request_path || sd_bus_object_path_is_valid(request_path) <= 0 ||
        strcmp(last_path_component(request_path), state.response.token) != 0) {
        r = r < 0 ? r : -EBADMSG;
        goto out;
    }
    r = wait_for_response(session->bus, &state,
                          wait_for_user ? PORTAL_CONSENT_TIMEOUT_USEC : PORTAL_CALL_TIMEOUT_USEC);
    if (r < 0) goto out;
    if (state.response.response_code != 0U) {
        r = -ECANCELED;
        goto out;
    }
    if (result_kind == PORTAL_RESULT_SESSION_PATH && !state.response.has_session_path) {
        r = -EBADMSG;
        goto out;
    }
    if (result_kind == PORTAL_RESULT_DEVICE_TYPES && !state.response.has_devices) {
        r = -EBADMSG;
        goto out;
    }
    *result = state.response;
    r = 0;
out:
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(call);
    sd_bus_slot_unref(slot);
    return r;
}

static int append_empty_options_method(sd_bus *bus, const char *path,
                                       const char *interface, const char *member,
                                       const char *session_path,
                                       sd_bus_message **reply) {
    sd_bus_message *call = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    int r = sd_bus_message_new_method_call(bus, &call, PORTAL_NAME, path,
                                           interface, member);
    if (r < 0) goto out;
    if (session_path) {
        r = sd_bus_message_append(call, "o", session_path);
        if (r < 0) goto out;
    }
    r = sd_bus_message_open_container(call, 'a', "{sv}");
    if (r < 0) goto out;
    r = sd_bus_message_close_container(call);
    if (r < 0) goto out;
    r = sd_bus_call(bus, call, PORTAL_CALL_TIMEOUT_USEC, &error, reply);
out:
    sd_bus_error_free(&error);
    sd_bus_message_unref(call);
    return r;
}

static int connect_to_eis(continuity_input_portal_session *session) {
    sd_bus_message *reply = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    int r = append_empty_options_method(session->bus, PORTAL_PATH,
                                        REMOTE_DESKTOP_IFACE, "ConnectToEIS",
                                        session->session_path, &reply);
    if (r < 0) goto out;
    int received_fd = -1;
    r = sd_bus_message_read(reply, "h", &received_fd);
    if (r < 0 || received_fd < 0) {
        r = r < 0 ? r : -EBADMSG;
        goto out;
    }
    session->eis_fd = fcntl(received_fd, F_DUPFD_CLOEXEC, 3);
    if (session->eis_fd < 0) {
        r = -errno;
        goto out;
    }
    r = 0;
out:
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    return r;
}

static void close_portal_handle(continuity_input_portal_session *session) {
    if (!session || !session->bus || !session->session_path[0]) return;
    sd_bus_message *reply = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    (void)sd_bus_call_method(session->bus, PORTAL_NAME, session->session_path,
                             PORTAL_SESSION_IFACE, "Close", &error, &reply, "");
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    session->session_path[0] = '\0';
}

continuity_input_portal_session *continuity_input_portal_open(
    continuity_input_portal_result *result) {
    if (result) *result = CONTINUITY_INPUT_PORTAL_ARGUMENT;
    continuity_input_portal_session *session = calloc(1, sizeof(*session));
    if (!session) {
        if (result) *result = CONTINUITY_INPUT_PORTAL_FAILURE;
        return NULL;
    }
    session->eis_fd = -1;
    int r = sd_bus_open_user(&session->bus);
    if (r < 0) {
        if (result) *result = CONTINUITY_INPUT_PORTAL_NO_SESSION_BUS;
        continuity_input_portal_close(session);
        return NULL;
    }

    sd_bus_error error = SD_BUS_ERROR_NULL;
    uint32_t version = 0;
    uint32_t available = 0;
    r = sd_bus_get_property_trivial(session->bus, PORTAL_NAME, PORTAL_PATH,
                                    REMOTE_DESKTOP_IFACE, "version", &error,
                                    'u', &version);
    sd_bus_error_free(&error);
    error = SD_BUS_ERROR_NULL;
    if (r < 0) {
        if (result) *result = CONTINUITY_INPUT_PORTAL_UNAVAILABLE;
        continuity_input_portal_close(session);
        return NULL;
    }
    if (version < 2U) {
        if (result) *result = CONTINUITY_INPUT_PORTAL_UNSUPPORTED;
        continuity_input_portal_close(session);
        return NULL;
    }
    r = sd_bus_get_property_trivial(session->bus, PORTAL_NAME, PORTAL_PATH,
                                    REMOTE_DESKTOP_IFACE, "AvailableDeviceTypes",
                                    &error, 'u', &available);
    sd_bus_error_free(&error);
    if (r < 0) {
        if (result) *result = CONTINUITY_INPUT_PORTAL_UNAVAILABLE;
        continuity_input_portal_close(session);
        return NULL;
    }
    if ((available & (PORTAL_DEVICE_KEYBOARD | PORTAL_DEVICE_POINTER)) !=
        (PORTAL_DEVICE_KEYBOARD | PORTAL_DEVICE_POINTER)) {
        if (result) *result = CONTINUITY_INPUT_PORTAL_UNSUPPORTED;
        continuity_input_portal_close(session);
        return NULL;
    }

    char session_token[PORTAL_TOKEN_CAP];
    char create_token[PORTAL_TOKEN_CAP];
    if (random_token(session_token) != 0 || random_token(create_token) != 0) {
        if (result) *result = CONTINUITY_INPUT_PORTAL_FAILURE;
        continuity_input_portal_close(session);
        return NULL;
    }
    portal_option create_options[] = {
        {.key = "handle_token", .type = 's', .value.string = create_token},
        {.key = "session_handle_token", .type = 's', .value.string = session_token}
    };
    portal_response response;
    memset(&response, 0, sizeof(response));
    r = call_request(session, "CreateSession", NULL, create_options,
                     sizeof(create_options) / sizeof(create_options[0]),
                     PORTAL_RESULT_SESSION_PATH, false, &response);
    if (r < 0) goto request_failure;
    memcpy(session->session_path, response.session_path,
           strlen(response.session_path) + 1U);

    char select_token[PORTAL_TOKEN_CAP];
    if (random_token(select_token) != 0) {
        r = -EIO;
        goto request_failure;
    }
    portal_option select_options[] = {
        {.key = "handle_token", .type = 's', .value.string = select_token},
        {.key = "types", .type = 'u', .value.number = PORTAL_DEVICE_KEYBOARD | PORTAL_DEVICE_POINTER},
        {.key = "persist_mode", .type = 'u', .value.number = 0U}
    };
    memset(&response, 0, sizeof(response));
    r = call_request(session, "SelectDevices", session->session_path,
                     select_options, sizeof(select_options) / sizeof(select_options[0]),
                     PORTAL_RESULT_NONE, false, &response);
    if (r < 0) goto request_failure;

    char start_token[PORTAL_TOKEN_CAP];
    if (random_token(start_token) != 0) {
        r = -EIO;
        goto request_failure;
    }
    portal_option start_options[] = {
        {.key = "handle_token", .type = 's', .value.string = start_token}
    };
    memset(&response, 0, sizeof(response));
    r = call_request(session, "Start", session->session_path,
                     start_options, sizeof(start_options) / sizeof(start_options[0]),
                     PORTAL_RESULT_DEVICE_TYPES, true, &response);
    if (r < 0) goto request_failure;
    if ((response.devices & (PORTAL_DEVICE_KEYBOARD | PORTAL_DEVICE_POINTER)) !=
        (PORTAL_DEVICE_KEYBOARD | PORTAL_DEVICE_POINTER)) {
        r = -ENOTSUP;
        goto request_failure;
    }

    r = connect_to_eis(session);
    if (r < 0) goto request_failure;
    if (result) *result = CONTINUITY_INPUT_PORTAL_OK;
    return session;

request_failure:
    if (result) {
        if (r == -ETIMEDOUT) *result = CONTINUITY_INPUT_PORTAL_TIMEOUT;
        else if (r == -ECANCELED) *result = CONTINUITY_INPUT_PORTAL_DENIED;
        else if (r == -ENOTSUP) *result = CONTINUITY_INPUT_PORTAL_UNSUPPORTED;
        else if (r == -EBADMSG) *result = CONTINUITY_INPUT_PORTAL_PROTOCOL;
        else *result = CONTINUITY_INPUT_PORTAL_FAILURE;
    }
    continuity_input_portal_close(session);
    return NULL;
}

int continuity_input_portal_take_eis_fd(continuity_input_portal_session *session) {
    if (!session || session->eis_fd < 0 || session->eis_fd_taken) return -1;
    int fd = session->eis_fd;
    session->eis_fd = -1;
    session->eis_fd_taken = true;
    return fd;
}

void continuity_input_portal_close(continuity_input_portal_session *session) {
    if (!session) return;
    close_portal_handle(session);
    if (session->eis_fd >= 0) close(session->eis_fd);
    sd_bus_close_unref(session->bus);
    free(session);
}
