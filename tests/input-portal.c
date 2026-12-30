// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_portal.h"

#include <systemd/sd-bus.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define PORTAL_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define REMOTE_DESKTOP_IFACE "org.freedesktop.portal.RemoteDesktop"
#define REQUEST_IFACE "org.freedesktop.portal.Request"
#define SESSION_IFACE "org.freedesktop.portal.Session"
#define SESSION_PATH "/org/freedesktop/portal/session/synapse_test"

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
    uint32_t response_devices;
    uint32_t selected_types;
    uint32_t persist_mode;
    unsigned create_count;
    unsigned select_count;
    unsigned start_count;
    unsigned connect_count;
    unsigned close_count;
    bool start_parent_empty;
    int peer_fd;
    int service_error;
} fake_portal;

static int add_string_variant(sd_bus_message *message, const char *key,
                              const char *value) {
    int r = sd_bus_message_open_container(message, 'e', "sv");
    if (r < 0) return r;
    r = sd_bus_message_append(message, "s", key);
    if (r < 0) return r;
    r = sd_bus_message_open_container(message, 'v', "s");
    if (r < 0) return r;
    r = sd_bus_message_append(message, "s", value);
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

static int emit_response(sd_bus *bus, const char *request_path,
                         uint32_t response_code, bool with_session,
                         bool with_devices, uint32_t devices) {
    sd_bus_message *signal = NULL;
    int r = sd_bus_message_new_signal(bus, &signal, request_path,
                                      REQUEST_IFACE, "Response");
    if (r < 0) return r;
    r = sd_bus_message_append(signal, "u", response_code);
    if (r < 0) goto out;
    r = sd_bus_message_open_container(signal, 'a', "{sv}");
    if (r < 0) goto out;
    if (with_session) {
        r = add_string_variant(signal, "session_handle", SESSION_PATH);
        if (r < 0) goto out;
    }
    if (with_devices) {
        r = add_uint_variant(signal, "devices", devices);
        if (r < 0) goto out;
    }
    r = sd_bus_message_close_container(signal);
    if (r < 0) goto out;
    r = sd_bus_send(bus, signal, NULL);
out:
    sd_bus_message_unref(signal);
    return r;
}

static int read_options(sd_bus_message *message, char token[64],
                        uint32_t *types, uint32_t *persist_mode) {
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
        } else if (strcmp(key, "types") == 0 && strcmp(contents, "u") == 0) {
            r = sd_bus_message_read(message, "u", types);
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

static int make_request_path(const char *token, char path[256]) {
    if (!token || token[0] == '\0') return -EINVAL;
    int n = snprintf(path, 256, "/org/freedesktop/portal/desktop/request/test/%s", token);
    return n > 0 && n < 256 ? 0 : -ENAMETOOLONG;
}

static int method_create_session(sd_bus_message *message, void *userdata,
                                 sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    char token[64];
    uint32_t types = 0;
    uint32_t persist = UINT32_MAX;
    int r = read_options(message, token, &types, &persist);
    if (r < 0) return r;
    char request_path[256];
    r = make_request_path(token, request_path);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->create_count++;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "o", request_path);
    if (r < 0) return r;
    return emit_response(sd_bus_message_get_bus(message), request_path, 0U,
                         true, false, 0U);
}

static int method_select_devices(sd_bus_message *message, void *userdata,
                                 sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *session = NULL;
    int r = sd_bus_message_read(message, "o", &session);
    if (r < 0 || !session || strcmp(session, SESSION_PATH) != 0)
        return r < 0 ? r : -EBADMSG;
    char token[64];
    uint32_t types = 0;
    uint32_t persist = UINT32_MAX;
    r = read_options(message, token, &types, &persist);
    if (r < 0) return r;
    char request_path[256];
    r = make_request_path(token, request_path);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->select_count++;
    fake->selected_types = types;
    fake->persist_mode = persist;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "o", request_path);
    if (r < 0) return r;
    return emit_response(sd_bus_message_get_bus(message), request_path, 0U,
                         false, false, 0U);
}

static int method_start(sd_bus_message *message, void *userdata,
                        sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *session = NULL;
    const char *parent = NULL;
    int r = sd_bus_message_read(message, "os", &session, &parent);
    if (r < 0 || !session || strcmp(session, SESSION_PATH) != 0 || !parent)
        return r < 0 ? r : -EBADMSG;
    char token[64];
    uint32_t types = 0;
    uint32_t persist = 0;
    r = read_options(message, token, &types, &persist);
    if (r < 0) return r;
    char request_path[256];
    r = make_request_path(token, request_path);
    if (r < 0) return r;
    pthread_mutex_lock(&fake->mutex);
    fake->start_count++;
    fake->start_parent_empty = parent[0] == '\0';
    bool deny = fake->deny_start;
    uint32_t devices = fake->response_devices;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "o", request_path);
    if (r < 0) return r;
    return emit_response(sd_bus_message_get_bus(message), request_path,
                         deny ? 1U : 0U, false, !deny, devices);
}

static int method_connect_to_eis(sd_bus_message *message, void *userdata,
                                 sd_bus_error *ret_error) {
    (void)ret_error;
    fake_portal *fake = userdata;
    const char *session = NULL;
    int r = sd_bus_message_read(message, "o", &session);
    if (r < 0 || !session || strcmp(session, SESSION_PATH) != 0)
        return r < 0 ? r : -EBADMSG;
    int pair[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
        return -errno;
    pthread_mutex_lock(&fake->mutex);
    if (fake->peer_fd >= 0) close(fake->peer_fd);
    fake->peer_fd = pair[1];
    fake->connect_count++;
    pthread_mutex_unlock(&fake->mutex);
    r = sd_bus_reply_method_return(message, "h", pair[0]);
    close(pair[0]);
    return r;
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
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "u", 2U);
}

static int get_available_types(sd_bus *bus, const char *path, const char *interface,
                               const char *property, sd_bus_message *reply,
                               void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "u", 3U);
}

static const sd_bus_vtable portal_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("CreateSession", "a{sv}", "o", method_create_session, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SelectDevices", "oa{sv}", "o", method_select_devices, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Start", "osa{sv}", "o", method_start, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ConnectToEIS", "oa{sv}", "h", method_connect_to_eis, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("version", "u", get_version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AvailableDeviceTypes", "u", get_available_types, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

static const sd_bus_vtable session_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", method_close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static void *portal_service_thread(void *userdata) {
    fake_portal *fake = userdata;
    sd_bus *bus = NULL;
    sd_bus_slot *portal_slot = NULL;
    sd_bus_slot *session_slot = NULL;
    int r = sd_bus_open_user(&bus);
    if (r < 0) goto failed;
    r = sd_bus_request_name(bus, PORTAL_NAME, 0);
    if (r < 0) goto failed;
    r = sd_bus_add_object_vtable(bus, &portal_slot, PORTAL_PATH,
                                 REMOTE_DESKTOP_IFACE, portal_vtable, fake);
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

static bool wait_until_ready(fake_portal *fake, unsigned timeout_ms) {
    struct timespec deadline;
    if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) return false;
    deadline.tv_sec += (time_t)(timeout_ms / 1000U);
    deadline.tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&fake->mutex);
    while (!fake->ready) {
        int r = pthread_cond_timedwait(&fake->condition, &fake->mutex, &deadline);
        if (r == ETIMEDOUT) break;
    }
    bool ready = fake->ready && fake->service_error == 0;
    pthread_mutex_unlock(&fake->mutex);
    return ready;
}

static bool wait_for_close(fake_portal *fake, unsigned expected) {
    struct timespec deadline;
    if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) return false;
    deadline.tv_sec += 5;
    pthread_mutex_lock(&fake->mutex);
    while (fake->close_count < expected) {
        int r = pthread_cond_timedwait(&fake->condition, &fake->mutex, &deadline);
        if (r == ETIMEDOUT) break;
    }
    bool closed = fake->close_count >= expected;
    pthread_mutex_unlock(&fake->mutex);
    return closed;
}

static void test_portal_success_and_denial(fake_portal *fake) {
    continuity_input_portal_result result = CONTINUITY_INPUT_PORTAL_FAILURE;
    continuity_input_portal_session *session = continuity_input_portal_open(&result);
    CHECK(session != NULL);
    CHECK(result == CONTINUITY_INPUT_PORTAL_OK);
    if (!session) {
        pthread_mutex_lock(&fake->mutex);
        fprintf(stderr, "portal open failed result=%d create=%u select=%u start=%u connect=%u\n",
                (int)result, fake->create_count, fake->select_count,
                fake->start_count, fake->connect_count);
        pthread_mutex_unlock(&fake->mutex);
        return;
    }

    int fd = continuity_input_portal_take_eis_fd(session);
    CHECK(fd >= 0);
    CHECK(continuity_input_portal_take_eis_fd(session) == -1);
    int peer_fd;
    pthread_mutex_lock(&fake->mutex);
    peer_fd = fake->peer_fd;
    pthread_mutex_unlock(&fake->mutex);
    CHECK(peer_fd >= 0);
    if (fd >= 0 && peer_fd >= 0) {
        const char byte = 'x';
        char received = 0;
        CHECK(write(fd, &byte, 1U) == 1);
        CHECK(read(peer_fd, &received, 1U) == 1);
        CHECK(received == byte);
    }
    if (fd >= 0) close(fd);
    continuity_input_portal_close(session);
    CHECK(wait_for_close(fake, 1U));

    pthread_mutex_lock(&fake->mutex);
    CHECK(fake->create_count == 1U);
    CHECK(fake->select_count == 1U);
    CHECK(fake->start_count == 1U);
    CHECK(fake->connect_count == 1U);
    CHECK(fake->selected_types == 3U);
    CHECK(fake->persist_mode == 0U);
    CHECK(fake->start_parent_empty);
    fake->deny_start = true;
    pthread_mutex_unlock(&fake->mutex);

    result = CONTINUITY_INPUT_PORTAL_OK;
    session = continuity_input_portal_open(&result);
    CHECK(session == NULL);
    CHECK(result == CONTINUITY_INPUT_PORTAL_DENIED);
    CHECK(wait_for_close(fake, 2U));
    pthread_mutex_lock(&fake->mutex);
    CHECK(fake->connect_count == 1U);
    pthread_mutex_unlock(&fake->mutex);
}

int main(void) {
    fake_portal fake;
    memset(&fake, 0, sizeof(fake));
    fake.peer_fd = -1;
    fake.response_devices = 3U;
    CHECK(pthread_mutex_init(&fake.mutex, NULL) == 0);
    CHECK(pthread_cond_init(&fake.condition, NULL) == 0);
    atomic_init(&fake.stop, false);

    pthread_t service;
    int thread_result = pthread_create(&service, NULL, portal_service_thread, &fake);
    CHECK(thread_result == 0);
    if (thread_result == 0) {
        bool ready = wait_until_ready(&fake, 5000U);
        CHECK(ready);
        if (ready) test_portal_success_and_denial(&fake);
        atomic_store(&fake.stop, true);
        pthread_join(service, NULL);
    }
    if (fake.peer_fd >= 0) close(fake.peer_fd);
    pthread_cond_destroy(&fake.condition);
    pthread_mutex_destroy(&fake.mutex);

    if (failures) {
        fprintf(stderr, "input-portal tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("input-portal tests: PASS");
    return 0;
}
