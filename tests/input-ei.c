// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_ei.h"
#include "input_session.h"
#include "input_wire.h"

#include <libeis.h>
#include <linux/input-event-codes.h>

#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/time.h>
#include <unistd.h>

static int failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

typedef struct {
    struct eis *context;
    struct eis_client *client;
    struct eis_seat *seat;
    struct eis_device *device;
    unsigned key_down;
    unsigned key_up;
    unsigned button_down;
    unsigned button_up;
    unsigned pointer_motion;
    unsigned scroll_delta;
    unsigned scroll_discrete;
    unsigned scroll_stop;
    unsigned scroll_cancel;
    unsigned start_emulating;
    unsigned stop_emulating;
    uint32_t last_key;
    uint32_t last_button;
    double last_dx;
    double last_dy;
    int32_t last_discrete_x;
    int32_t last_discrete_y;
    bool connected;
    bool configured;
} fixture;

static void configure_requested_device(fixture *f, struct eis_event *event) {
    if (f->configured) return;
    struct eis_seat *seat = eis_event_get_seat(event);
    if (!seat) return;
    struct eis_device *device = eis_seat_new_device(seat);
    if (!device) return;
    eis_device_configure_name(device, "Continuity test input");
    if (eis_event_seat_has_capability(event, EIS_DEVICE_CAP_KEYBOARD))
        eis_device_configure_capability(device, EIS_DEVICE_CAP_KEYBOARD);
    if (eis_event_seat_has_capability(event, EIS_DEVICE_CAP_POINTER))
        eis_device_configure_capability(device, EIS_DEVICE_CAP_POINTER);
    if (eis_event_seat_has_capability(event, EIS_DEVICE_CAP_BUTTON))
        eis_device_configure_capability(device, EIS_DEVICE_CAP_BUTTON);
    if (eis_event_seat_has_capability(event, EIS_DEVICE_CAP_SCROLL))
        eis_device_configure_capability(device, EIS_DEVICE_CAP_SCROLL);
    f->device = device;
    eis_device_add(device);
    eis_device_resume(device);
    f->configured = true;
}

static void drain_eis_events(fixture *f) {
    for (;;) {
        struct eis_event *event = eis_get_event(f->context);
        if (!event) return;
        enum eis_event_type type = eis_event_get_type(event);
        switch (type) {
        case EIS_EVENT_CLIENT_CONNECT:
            f->client = eis_client_ref(eis_event_get_client(event));
            if (f->client) {
                eis_client_connect(f->client);
                f->connected = true;
                f->seat = eis_client_new_seat(f->client, "seat0");
                if (f->seat) {
                    eis_seat_configure_capability(f->seat, EIS_DEVICE_CAP_KEYBOARD);
                    eis_seat_configure_capability(f->seat, EIS_DEVICE_CAP_POINTER);
                    eis_seat_configure_capability(f->seat, EIS_DEVICE_CAP_BUTTON);
                    eis_seat_configure_capability(f->seat, EIS_DEVICE_CAP_SCROLL);
                    eis_seat_add(f->seat);
                }
            }
            break;
        case EIS_EVENT_SEAT_BIND:
            configure_requested_device(f, event);
            break;
        case EIS_EVENT_DEVICE_START_EMULATING:
            f->start_emulating++;
            break;
        case EIS_EVENT_DEVICE_STOP_EMULATING:
            f->stop_emulating++;
            break;
        case EIS_EVENT_KEYBOARD_KEY:
            f->last_key = eis_event_keyboard_get_key(event);
            if (eis_event_keyboard_get_key_is_press(event)) f->key_down++;
            else f->key_up++;
            break;
        case EIS_EVENT_BUTTON_BUTTON:
            f->last_button = eis_event_button_get_button(event);
            if (eis_event_button_get_is_press(event)) f->button_down++;
            else f->button_up++;
            break;
        case EIS_EVENT_POINTER_MOTION:
            f->last_dx = eis_event_pointer_get_dx(event);
            f->last_dy = eis_event_pointer_get_dy(event);
            f->pointer_motion++;
            break;
        case EIS_EVENT_SCROLL_DELTA:
            f->last_dx = eis_event_scroll_get_dx(event);
            f->last_dy = eis_event_scroll_get_dy(event);
            f->scroll_delta++;
            break;
        case EIS_EVENT_SCROLL_DISCRETE:
            f->last_discrete_x = eis_event_scroll_get_discrete_dx(event);
            f->last_discrete_y = eis_event_scroll_get_discrete_dy(event);
            f->scroll_discrete++;
            break;
        case EIS_EVENT_SCROLL_STOP:
            f->scroll_stop++;
            break;
        case EIS_EVENT_SCROLL_CANCEL:
            f->scroll_cancel++;
            break;
        default:
            break;
        }
        eis_event_unref(event);
    }
}

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}

static void pump(fixture *f, continuity_input_ei_sink *sink, unsigned milliseconds) {
    uint64_t end = monotonic_ms() + milliseconds;
    do {
        struct pollfd fds[2] = {
            {.fd = eis_get_fd(f->context), .events = POLLIN},
            {.fd = continuity_input_ei_sink_fd(sink), .events = POLLIN}
        };
        (void)poll(fds, 2, 10);
        if (fds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
            eis_dispatch(f->context);
            drain_eis_events(f);
        }
        if (fds[1].revents & (POLLIN | POLLERR | POLLHUP))
            (void)continuity_input_ei_sink_dispatch(sink);
        drain_eis_events(f);
    } while (monotonic_ms() < end);
}

static int tcp_loopback_pair(int *client_out, int *server_out) {
    if (!client_out || !server_out) return -1;
    *client_out = -1;
    *server_out = -1;
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) return -1;
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        listen(listener, 1) != 0) {
        close(listener);
        return -1;
    }
    socklen_t address_length = sizeof(address);
    if (getsockname(listener, (struct sockaddr *)&address, &address_length) != 0) {
        close(listener);
        return -1;
    }
    int client = socket(AF_INET, SOCK_STREAM, 0);
    if (client < 0) {
        close(listener);
        return -1;
    }
    if (connect(client, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(client);
        close(listener);
        return -1;
    }
    int server = accept(listener, NULL, NULL);
    close(listener);
    if (server < 0) {
        close(client);
        return -1;
    }
    struct timeval timeout = {.tv_sec = 2, .tv_usec = 0};
    if (setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0 ||
        setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        setsockopt(server, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0) {
        close(client);
        close(server);
        return -1;
    }
    *client_out = client;
    *server_out = server;
    return 0;
}

static continuity_input_ei_result apply_input_wire(
    int client_fd, int server_fd,
    continuity_input_ei_sink *sink, continuity_input_lease *lease,
    const char *peer_id,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE],
    uint64_t sequence, uint64_t now_ms,
    const continuity_input_ei_event *event,
    continuity_input_lease_result *policy_result) {
    if (!policy_result) return CONTINUITY_INPUT_EI_ARGUMENT;
    *policy_result = CONTINUITY_INPUT_RESULT_ARGUMENT;
    if (!sink || !lease || !peer_id || !session_id || !event ||
        sequence == 0 || sequence > UINT32_MAX) return CONTINUITY_INPUT_EI_ARGUMENT;

    continuity_input_wire_message outgoing;
    memset(&outgoing, 0, sizeof(outgoing));
    outgoing.type = CONTINUITY_INPUT_WIRE_EVENT;
    memcpy(outgoing.session_id, session_id, sizeof(outgoing.session_id));
    outgoing.sequence = (uint32_t)sequence;
    outgoing.event = *event;

    continuity_input_wire_message incoming;
    memset(&incoming, 0, sizeof(incoming));
    int rc = continuity_input_wire_send(client_fd, &outgoing);
    if (rc == 0) rc = continuity_input_wire_receive(server_fd, &incoming);
    if (rc != 0) return CONTINUITY_INPUT_EI_FAILURE;
    return continuity_input_ei_sink_apply(sink, lease, peer_id, incoming.session_id,
                                          incoming.sequence, now_ms, &incoming.event,
                                          policy_result);
}

static continuity_input_lease_result begin_input_wire_session(
    int client_fd, int server_fd, continuity_input_ei_sink *sink,
    continuity_input_lease *lease, const char *peer_id,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE],
    uint32_t lease_ms, bool local_consent, uint64_t now_ms) {
    if (!sink || !lease || !peer_id || !session_id || !continuity_input_ei_sink_ready(sink))
        return CONTINUITY_INPUT_RESULT_ARGUMENT;

    continuity_input_wire_message open = {0};
    open.type = CONTINUITY_INPUT_WIRE_OPEN;
    memcpy(open.session_id, session_id, sizeof(open.session_id));
    open.sequence = 1U;
    open.lease_ms = lease_ms;
    continuity_input_wire_message received = {0};
    if (continuity_input_wire_send(client_fd, &open) != 0 ||
        continuity_input_wire_receive(server_fd, &received) != 0 ||
        received.type != CONTINUITY_INPUT_WIRE_OPEN || received.sequence != 1U ||
        received.lease_ms != lease_ms ||
        memcmp(received.session_id, session_id, sizeof(received.session_id)) != 0)
        return CONTINUITY_INPUT_RESULT_ARGUMENT;

    continuity_input_lease_result policy = continuity_input_lease_start(
        lease, peer_id, received.session_id, received.lease_ms, local_consent, now_ms);
    if (policy != CONTINUITY_INPUT_RESULT_OK) return policy;
    continuity_input_lease_effect effect = {0};
    policy = continuity_input_lease_accept_frame(lease, peer_id, received.session_id,
                                                  received.sequence, now_ms, &effect);
    if (policy != CONTINUITY_INPUT_RESULT_OK) {
        (void)continuity_input_ei_sink_revoke_local(sink, lease);
        return policy;
    }

    continuity_input_wire_message ready = {0};
    ready.type = CONTINUITY_INPUT_WIRE_READY;
    memcpy(ready.session_id, received.session_id, sizeof(ready.session_id));
    ready.sequence = 1U;
    ready.lease_ms = received.lease_ms;
    memset(&received, 0, sizeof(received));
    if (continuity_input_wire_send(server_fd, &ready) != 0 ||
        continuity_input_wire_receive(client_fd, &received) != 0 ||
        received.type != CONTINUITY_INPUT_WIRE_READY || received.sequence != 1U ||
        received.lease_ms != lease_ms ||
        memcmp(received.session_id, ready.session_id, sizeof(received.session_id)) != 0) {
        (void)continuity_input_ei_sink_revoke_local(sink, lease);
        return CONTINUITY_INPUT_RESULT_ARGUMENT;
    }
    return CONTINUITY_INPUT_RESULT_OK;
}

static void test_sink_and_lease(void) {
    fixture f;
    memset(&f, 0, sizeof(f));
    f.context = eis_new(NULL);
    CHECK(f.context != NULL);
    if (!f.context) return;
    CHECK(eis_setup_backend_fd(f.context) == 0);
    int portal_fd = eis_backend_fd_add_client(f.context);
    CHECK(portal_fd >= 0);
    if (portal_fd < 0) {
        eis_unref(f.context);
        return;
    }

    continuity_input_ei_result ei_result = CONTINUITY_INPUT_EI_FAILURE;
    continuity_input_ei_sink *sink = continuity_input_ei_sink_new(portal_fd, &ei_result);
    CHECK(sink != NULL);
    CHECK(ei_result == CONTINUITY_INPUT_EI_OK);
    if (!sink) {
        eis_unref(f.context);
        return;
    }

    for (unsigned i = 0; i < 200 && !continuity_input_ei_sink_ready(sink); i++)
        pump(&f, sink, 10);
    CHECK(f.connected);
    CHECK(continuity_input_ei_sink_connected(sink));
    CHECK(continuity_input_ei_sink_ready(sink));
    CHECK(f.configured);

    int wire_client = -1;
    int wire_server = -1;
    CHECK(tcp_loopback_pair(&wire_client, &wire_server) == 0);
    if (wire_client < 0 || wire_server < 0) {
        if (wire_client >= 0) close(wire_client);
        if (wire_server >= 0) close(wire_server);
        continuity_input_ei_sink_free(sink);
        if (f.device) eis_device_unref(f.device);
        if (f.seat) eis_seat_unref(f.seat);
        if (f.client) eis_client_unref(f.client);
        eis_unref(f.context);
        return;
    }

    continuity_input_lease lease;
    continuity_input_lease_init(&lease);
    const uint8_t session[CONTINUITY_INPUT_SESSION_ID_SIZE] = {1};
    continuity_input_lease_result policy;
    continuity_input_ei_event event;
    memset(&event, 0, sizeof(event));
    event.type = CONTINUITY_INPUT_EI_KEY;
    event.data.key.code = KEY_A;
    event.data.key.pressed = true;

    CHECK(begin_input_wire_session(wire_client, wire_server, sink, &lease, "peer-a",
                                   session, 60000U, false, 1000U) ==
          CONTINUITY_INPUT_RESULT_CONSENT_REQUIRED);
    CHECK(!lease.active && f.key_down == 0);
    close(wire_client);
    close(wire_server);
    wire_client = -1;
    wire_server = -1;
    CHECK(tcp_loopback_pair(&wire_client, &wire_server) == 0);
    if (wire_client < 0 || wire_server < 0) {
        if (wire_client >= 0) close(wire_client);
        if (wire_server >= 0) close(wire_server);
        continuity_input_ei_sink_free(sink);
        if (f.device) eis_device_unref(f.device);
        if (f.seat) eis_seat_unref(f.seat);
        if (f.client) eis_client_unref(f.client);
        eis_unref(f.context);
        return;
    }
    CHECK(begin_input_wire_session(wire_client, wire_server, sink, &lease, "peer-a",
                                   session, 60000U, true, 1000U) ==
          CONTINUITY_INPUT_RESULT_OK);
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-b", session,
                           2, 1001, &event, &policy) == CONTINUITY_INPUT_EI_POLICY_REFUSED);
    CHECK(policy == CONTINUITY_INPUT_RESULT_WRONG_PEER);
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", session,
                           2, 1001, &event, &policy) == CONTINUITY_INPUT_EI_OK);
    pump(&f, sink, 50);
    CHECK(f.key_down == 1 && f.last_key == KEY_A);

    event.data.key.pressed = true;
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", session,
                           3, 1002, &event, &policy) == CONTINUITY_INPUT_EI_INVALID_STATE);
    CHECK(policy == CONTINUITY_INPUT_RESULT_OK);
    CHECK(f.key_down == 1);

    event.data.key.pressed = false;
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", session,
                           3, 1002, &event, &policy) == CONTINUITY_INPUT_EI_OK);
    pump(&f, sink, 50);
    CHECK(f.key_up == 1 && f.last_key == KEY_A);

    memset(&event, 0, sizeof(event));
    event.type = CONTINUITY_INPUT_EI_POINTER_MOTION;
    event.data.motion.dx = 3.5;
    event.data.motion.dy = -2.25;
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", session,
                           4, 1003, &event, &policy) == CONTINUITY_INPUT_EI_OK);
    pump(&f, sink, 50);
    CHECK(f.pointer_motion == 1);
    CHECK(fabs(f.last_dx - 3.5) < 0.001 && fabs(f.last_dy + 2.25) < 0.001);

    memset(&event, 0, sizeof(event));
    event.type = CONTINUITY_INPUT_EI_BUTTON;
    event.data.button.code = BTN_LEFT;
    event.data.button.pressed = true;
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", session,
                           5, 1004, &event, &policy) == CONTINUITY_INPUT_EI_OK);
    pump(&f, sink, 50);
    CHECK(f.button_down == 1 && f.last_button == BTN_LEFT);

    memset(&event, 0, sizeof(event));
    event.type = CONTINUITY_INPUT_EI_SCROLL_DELTA;
    event.data.scroll.dx = 0.0;
    event.data.scroll.dy = 40.0;
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", session,
                           6, 1005, &event, &policy) == CONTINUITY_INPUT_EI_OK);
    pump(&f, sink, 50);
    CHECK(f.scroll_delta == 1 && fabs(f.last_dy - 40.0) < 0.001);

    memset(&event, 0, sizeof(event));
    event.type = CONTINUITY_INPUT_EI_SCROLL_DISCRETE;
    event.data.discrete.dx = -120;
    event.data.discrete.dy = 240;
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", session,
                           7, 1006, &event, &policy) == CONTINUITY_INPUT_EI_OK);
    pump(&f, sink, 50);
    CHECK(f.scroll_discrete == 1 && f.last_discrete_x == -120 && f.last_discrete_y == 240);

    memset(&event, 0, sizeof(event));
    event.type = CONTINUITY_INPUT_EI_SCROLL_STOP;
    event.data.scroll_control.y = true;
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", session,
                           8, 1007, &event, &policy) == CONTINUITY_INPUT_EI_OK);
    pump(&f, sink, 50);
    CHECK(f.scroll_stop == 1);

    memset(&event, 0, sizeof(event));
    event.type = CONTINUITY_INPUT_EI_SCROLL_CANCEL;
    event.data.scroll_control.x = true;
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", session,
                           9, 1008, &event, &policy) == CONTINUITY_INPUT_EI_OK);
    pump(&f, sink, 50);
    CHECK(f.scroll_cancel == 1);

    /* The watchdog expiry must release a held button before ending emulation. */
    CHECK(continuity_input_ei_sink_tick(sink, &lease, 61000) ==
          CONTINUITY_INPUT_RESULT_EXPIRED);
    pump(&f, sink, 50);
    CHECK(f.button_up == 1 && f.last_button == BTN_LEFT);
    CHECK(f.stop_emulating >= 1);
    CHECK(continuity_input_ei_sink_ready(sink));

    /* A new session uses a fresh TCP connection and repeats OPEN/READY. The
     * resumed EIS device can then begin a new emulation transaction. */
    const uint8_t next_session[CONTINUITY_INPUT_SESSION_ID_SIZE] = {2};
    close(wire_client);
    close(wire_server);
    wire_client = -1;
    wire_server = -1;
    CHECK(tcp_loopback_pair(&wire_client, &wire_server) == 0);
    if (wire_client < 0 || wire_server < 0) {
        if (wire_client >= 0) close(wire_client);
        if (wire_server >= 0) close(wire_server);
        continuity_input_ei_sink_free(sink);
        if (f.device) eis_device_unref(f.device);
        if (f.seat) eis_seat_unref(f.seat);
        if (f.client) eis_client_unref(f.client);
        eis_unref(f.context);
        return;
    }
    CHECK(begin_input_wire_session(wire_client, wire_server, sink, &lease, "peer-a",
                                   next_session, 60000U, true, 62000U) ==
          CONTINUITY_INPUT_RESULT_OK);
    memset(&event, 0, sizeof(event));
    event.type = CONTINUITY_INPUT_EI_POINTER_MOTION;
    event.data.motion.dx = 1.0;
    event.data.motion.dy = 1.0;
    CHECK(apply_input_wire(wire_client, wire_server, sink, &lease, "peer-a", next_session,
                           2, 62001, &event, &policy) == CONTINUITY_INPUT_EI_OK);
    pump(&f, sink, 50);
    CHECK(f.pointer_motion == 2 && f.start_emulating >= 2);
    CHECK(continuity_input_ei_sink_revoke_local(sink, &lease) == CONTINUITY_INPUT_RESULT_OK);
    pump(&f, sink, 30);
    CHECK(f.stop_emulating >= 2);

    /* Exercise the session owner itself on a fresh TCP stream. A network OPEN
     * cannot substitute for the caller's local consent or chosen lease. */
    close(wire_client);
    close(wire_server);
    wire_client = -1;
    wire_server = -1;
    CHECK(tcp_loopback_pair(&wire_client, &wire_server) == 0);
    if (wire_client < 0 || wire_server < 0) {
        if (wire_client >= 0) close(wire_client);
        if (wire_server >= 0) close(wire_server);
        continuity_input_ei_sink_free(sink);
        if (f.device) eis_device_unref(f.device);
        if (f.seat) eis_seat_unref(f.seat);
        if (f.client) eis_client_unref(f.client);
        eis_unref(f.context);
        return;
    }
    continuity_input_session_result session_result = CONTINUITY_INPUT_SESSION_OK;
    CHECK(continuity_input_session_accept(wire_server, sink, "peer-a", "peer-b",
                                           60000U, true, &session_result) == NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_PROTOCOL);
    CHECK(continuity_input_session_accept(wire_server, sink, "peer-a", "peer-a",
                                           60000U, false, &session_result) == NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_CONSENT_REQUIRED);
    close(wire_client);
    close(wire_server);
    wire_client = -1;
    wire_server = -1;

    CHECK(tcp_loopback_pair(&wire_client, &wire_server) == 0);
    if (wire_client < 0 || wire_server < 0) {
        if (wire_client >= 0) close(wire_client);
        if (wire_server >= 0) close(wire_server);
        continuity_input_ei_sink_free(sink);
        if (f.device) eis_device_unref(f.device);
        if (f.seat) eis_seat_unref(f.seat);
        if (f.client) eis_client_unref(f.client);
        eis_unref(f.context);
        return;
    }
    continuity_input_wire_message open = {0};
    open.type = CONTINUITY_INPUT_WIRE_OPEN;
    open.session_id[0] = 0xA7U;
    open.sequence = 1U;
    open.lease_ms = 60000U;
    CHECK(continuity_input_wire_send(wire_client, &open) == 0);
    CHECK(continuity_input_session_accept(wire_server, sink, "peer-a", "peer-a",
                                           30000U, true, &session_result) == NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_BAD_LEASE);
    close(wire_client);
    close(wire_server);
    wire_client = -1;
    wire_server = -1;

    CHECK(tcp_loopback_pair(&wire_client, &wire_server) == 0);
    if (wire_client < 0 || wire_server < 0) {
        if (wire_client >= 0) close(wire_client);
        if (wire_server >= 0) close(wire_server);
        continuity_input_ei_sink_free(sink);
        if (f.device) eis_device_unref(f.device);
        if (f.seat) eis_seat_unref(f.seat);
        if (f.client) eis_client_unref(f.client);
        eis_unref(f.context);
        return;
    }
    CHECK(continuity_input_source_open(wire_client, "peer-a", "peer-b", 60000U,
                                       true, true, &session_result) == NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_PROTOCOL);
    CHECK(continuity_input_source_open(wire_client, "peer-a", "peer-a", 60000U,
                                       false, true, &session_result) == NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_NOT_READY);
    CHECK(continuity_input_source_open(wire_client, "peer-a", "peer-a", 60000U,
                                       true, false, &session_result) == NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_CONSENT_REQUIRED);
    continuity_input_capture_event captured = {0};
    captured.type = CONTINUITY_INPUT_CAPTURE_INPUT;
    captured.input.type = CONTINUITY_INPUT_EI_KEY;
    captured.input.data.key.code = KEY_B;
    captured.input.data.key.pressed = true;
    continuity_input_source *source = continuity_input_source_open(
        wire_client, "peer-a", "peer-a", 60000U, true, true, &session_result);
    CHECK(source != NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_OK);
    CHECK(continuity_input_source_send_capture(source, &captured) ==
          CONTINUITY_INPUT_SESSION_NOT_READY);
    continuity_input_session *live_session = continuity_input_session_accept(
        wire_server, sink, "peer-a", "peer-a", 60000U, true, &session_result);
    CHECK(live_session != NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_OK);
    CHECK(continuity_input_source_wait_ready(source) == CONTINUITY_INPUT_SESSION_OK);
    CHECK(continuity_input_session_lease_ms(live_session) == 60000U);
    CHECK(continuity_input_source_send_capture(source, &captured) ==
          CONTINUITY_INPUT_SESSION_OK);
    CHECK(continuity_input_session_receive(live_session) == CONTINUITY_INPUT_SESSION_OK);
    pump(&f, sink, 30);
    CHECK(f.last_key == KEY_B);
    CHECK(continuity_input_source_send_heartbeat(source) ==
          CONTINUITY_INPUT_SESSION_OK);
    CHECK(continuity_input_session_receive(live_session) == CONTINUITY_INPUT_SESSION_OK);
    captured.type = CONTINUITY_INPUT_CAPTURE_STOPPED;
    CHECK(continuity_input_source_send_capture(source, &captured) ==
          CONTINUITY_INPUT_SESSION_OK);
    CHECK(continuity_input_session_receive(live_session) == CONTINUITY_INPUT_SESSION_STOPPED);
    pump(&f, sink, 30);
    CHECK(f.last_key == KEY_B && f.key_up >= 2U);
    continuity_input_source_free(source);
    continuity_input_session_free(live_session);
    close(wire_client);
    close(wire_server);
    wire_client = -1;
    wire_server = -1;

    /* Missing heartbeats expire the session and neutralize a held key even
     * while the input portal remains connected. */
    CHECK(tcp_loopback_pair(&wire_client, &wire_server) == 0);
    if (wire_client < 0 || wire_server < 0) {
        if (wire_client >= 0) close(wire_client);
        if (wire_server >= 0) close(wire_server);
        continuity_input_ei_sink_free(sink);
        if (f.device) eis_device_unref(f.device);
        if (f.seat) eis_seat_unref(f.seat);
        if (f.client) eis_client_unref(f.client);
        eis_unref(f.context);
        return;
    }
    source = continuity_input_source_open(wire_client, "peer-a", "peer-a",
                                         60000U, true, true, &session_result);
    CHECK(source != NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_OK);
    live_session = continuity_input_session_accept(
        wire_server, sink, "peer-a", "peer-a", 60000U, true, &session_result);
    CHECK(live_session != NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_OK);
    CHECK(continuity_input_source_wait_ready(source) == CONTINUITY_INPUT_SESSION_OK);

    memset(&captured, 0, sizeof(captured));
    captured.type = CONTINUITY_INPUT_CAPTURE_INPUT;
    captured.input.type = CONTINUITY_INPUT_EI_KEY;
    captured.input.data.key.code = KEY_C;
    captured.input.data.key.pressed = true;
    CHECK(continuity_input_source_send_capture(source, &captured) ==
          CONTINUITY_INPUT_SESSION_OK);
    CHECK(continuity_input_session_receive(live_session) == CONTINUITY_INPUT_SESSION_OK);
    pump(&f, sink, 30);
    CHECK(f.last_key == KEY_C);
    /* A peer that starts a frame and then stalls cannot reset the absolute
     * receive deadline one byte at a time. */
    const uint8_t partial_header = (uint8_t)'S';
    CHECK(write(wire_client, &partial_header, sizeof(partial_header)) ==
          (ssize_t)sizeof(partial_header));
    CHECK(continuity_input_session_receive(live_session) == CONTINUITY_INPUT_SESSION_EXPIRED);
    pump(&f, sink, 30);
    CHECK(f.last_key == KEY_C && f.key_up >= 3U);
    continuity_input_session_free(live_session);

    close(wire_server);
    continuity_input_source_free(source);
    close(wire_client);

    /* A backend protocol failure must still release a held key while the EIS
     * connection remains live. A second seat makes the sink fail after key D
     * is held; the session abort path must neutralize before returning. */
    wire_client = -1;
    wire_server = -1;
    CHECK(tcp_loopback_pair(&wire_client, &wire_server) == 0);
    if (wire_client >= 0 && wire_server >= 0) {
        source = continuity_input_source_open(wire_client, "peer-a", "peer-a",
                                              60000U, true, true, &session_result);
        CHECK(source != NULL);
        CHECK(session_result == CONTINUITY_INPUT_SESSION_OK);
        live_session = continuity_input_session_accept(
            wire_server, sink, "peer-a", "peer-a", 60000U, true, &session_result);
        CHECK(live_session != NULL);
        CHECK(session_result == CONTINUITY_INPUT_SESSION_OK);
        if (source && live_session) {
            CHECK(continuity_input_source_wait_ready(source) ==
                  CONTINUITY_INPUT_SESSION_OK);
            memset(&captured, 0, sizeof(captured));
            captured.type = CONTINUITY_INPUT_CAPTURE_INPUT;
            captured.input.type = CONTINUITY_INPUT_EI_KEY;
            captured.input.data.key.code = KEY_D;
            captured.input.data.key.pressed = true;
            unsigned key_ups_before_failure = f.key_up;
            unsigned stops_before_failure = f.stop_emulating;
            CHECK(continuity_input_source_send_capture(source, &captured) ==
                  CONTINUITY_INPUT_SESSION_OK);
            CHECK(continuity_input_session_receive(live_session) ==
                  CONTINUITY_INPUT_SESSION_OK);
            pump(&f, sink, 30);
            CHECK(f.last_key == KEY_D);

            struct eis_seat *second_seat = eis_client_new_seat(f.client, "seat1");
            CHECK(second_seat != NULL);
            if (second_seat) {
                eis_seat_configure_capability(second_seat, EIS_DEVICE_CAP_KEYBOARD);
                eis_seat_configure_capability(second_seat, EIS_DEVICE_CAP_POINTER);
                eis_seat_configure_capability(second_seat, EIS_DEVICE_CAP_BUTTON);
                eis_seat_configure_capability(second_seat, EIS_DEVICE_CAP_SCROLL);
                eis_seat_add(second_seat);
                (void)eis_dispatch(f.context);
                continuity_input_session_result dispatch_result =
                    CONTINUITY_INPUT_SESSION_OK;
                bool sink_failed = false;
                for (unsigned i = 0; i < 200U; i++) {
                    struct pollfd pfd = {
                        .fd = continuity_input_ei_sink_fd(sink),
                        .events = POLLIN,
                        .revents = 0
                    };
                    int ready = poll(&pfd, 1, 10);
                    if (ready > 0 && (pfd.revents & (POLLIN | POLLERR | POLLHUP))) {
                        dispatch_result =
                            continuity_input_session_dispatch_eis(live_session);
                        sink_failed = true;
                        break;
                    }
                }
                CHECK(sink_failed);
                CHECK(dispatch_result == CONTINUITY_INPUT_SESSION_BACKEND);
                CHECK(continuity_input_ei_sink_fd(sink) == -1);
                pump(&f, sink, 50);
                CHECK(f.key_up == key_ups_before_failure + 1U);
                CHECK(f.last_key == KEY_D);
                CHECK(f.stop_emulating == stops_before_failure + 1U);
                eis_seat_unref(second_seat);
            }
        }
        continuity_input_session_free(live_session);
        continuity_input_source_free(source);
    }
    if (wire_server >= 0) close(wire_server);
    if (wire_client >= 0) close(wire_client);
    continuity_input_ei_sink_free(sink);
    if (f.device) eis_device_unref(f.device);
    if (f.seat) eis_seat_unref(f.seat);
    if (f.client) eis_client_unref(f.client);
    eis_unref(f.context);
}

static void test_invalid_fd(void) {
    continuity_input_ei_result result = CONTINUITY_INPUT_EI_OK;
    CHECK(continuity_input_ei_sink_new(-1, &result) == NULL);
    CHECK(result == CONTINUITY_INPUT_EI_ARGUMENT);
}

int main(void) {
    test_invalid_fd();
    test_sink_and_lease();
    if (failures) {
        fprintf(stderr, "input-ei tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("input-ei tests: PASS");
    return 0;
}
