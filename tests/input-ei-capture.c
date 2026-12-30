// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_capture_ei.h"
#include "input_wire.h"

#include <libeis.h>
#include <linux/input-event-codes.h>

#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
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
    bool connected;
    bool configured;
} fixture;

static int wire_roundtrip(const continuity_input_wire_message *message,
                          continuity_input_wire_message *decoded) {
    if (!message || !decoded) return -1;
    memset(decoded, 0, sizeof(*decoded));
    int fds[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return -1;
    int rc = continuity_input_wire_send(fds[0], message);
    if (rc == 0) rc = continuity_input_wire_receive(fds[1], decoded);
    close(fds[0]);
    close(fds[1]);
    return rc;
}

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}

static void configure_device(fixture *f, struct eis_event *event) {
    if (f->configured) return;
    struct eis_seat *seat = eis_event_get_seat(event);
    if (!seat) return;
    struct eis_device *device = eis_seat_new_device(seat);
    if (!device) return;
    eis_device_configure_name(device, "Continuity capture fixture");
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

static void drain_server(fixture *f) {
    for (;;) {
        struct eis_event *event = eis_get_event(f->context);
        if (!event) return;
        switch (eis_event_get_type(event)) {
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
            configure_device(f, event);
            break;
        default:
            break;
        }
        eis_event_unref(event);
    }
}

static void drain_capture(continuity_input_ei_capture *capture,
                          continuity_input_capture_event *events,
                          size_t capacity, size_t *count) {
    continuity_input_capture_event event;
    while (continuity_input_ei_capture_pop(capture, &event)) {
        if (*count < capacity) events[(*count)++] = event;
        else failures++;
    }
}

static void pump(fixture *f, continuity_input_ei_capture *capture,
                 continuity_input_capture_event *events, size_t capacity,
                 size_t *count, unsigned milliseconds) {
    uint64_t end = monotonic_ms() + milliseconds;
    do {
        struct pollfd fds[2] = {
            {.fd = eis_get_fd(f->context), .events = POLLIN},
            {.fd = continuity_input_ei_capture_fd(capture), .events = POLLIN}
        };
        (void)poll(fds, 2, 10);
        if (fds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
            eis_dispatch(f->context);
            drain_server(f);
        }
        if (fds[1].revents & (POLLIN | POLLERR | POLLHUP))
            (void)continuity_input_ei_capture_dispatch(capture);
        drain_server(f);
        drain_capture(capture, events, capacity, count);
    } while (monotonic_ms() < end);
}

static void test_capture_receiver(void) {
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

    continuity_input_capture_result result = CONTINUITY_INPUT_CAPTURE_FAILURE;
    continuity_input_ei_capture *capture = continuity_input_ei_capture_new(portal_fd, &result);
    CHECK(capture != NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_OK);
    if (!capture) {
        eis_unref(f.context);
        return;
    }

    continuity_input_capture_event events[32];
    memset(events, 0, sizeof(events));
    size_t count = 0;
    for (unsigned i = 0; i < 200 && !continuity_input_ei_capture_ready(capture); i++)
        pump(&f, capture, events, 32, &count, 10);
    CHECK(f.connected);
    CHECK(f.configured);
    CHECK(continuity_input_ei_capture_connected(capture));
    CHECK(continuity_input_ei_capture_ready(capture));
    CHECK(!continuity_input_ei_capture_active(capture));

    eis_device_start_emulating(f.device, 77U);
    eis_device_keyboard_key(f.device, KEY_A, true);
    eis_device_pointer_motion(f.device, 3.5, -2.25);
    eis_device_button_button(f.device, BTN_LEFT, true);
    eis_device_scroll_delta(f.device, 0.0, 30.0);
    eis_device_scroll_discrete(f.device, -120, 240);
    eis_device_scroll_stop(f.device, false, true);
    eis_device_scroll_cancel(f.device, true, false);
    eis_device_keyboard_key(f.device, KEY_A, false);
    eis_device_button_button(f.device, BTN_LEFT, false);
    eis_device_frame(f.device, eis_now(f.context));
    pump(&f, capture, events, 32, &count, 100);
    CHECK(continuity_input_ei_capture_active(capture));
    CHECK(continuity_input_ei_capture_active_sequence_matches(capture, 77U));
    CHECK(!continuity_input_ei_capture_active_sequence_matches(capture, 78U));

    unsigned started = 0, stopped = 0, key_down = 0, key_up = 0;
    unsigned motion = 0, button_down = 0, button_up = 0;
    unsigned scroll_delta = 0, scroll_discrete = 0, scroll_stop = 0, scroll_cancel = 0;
    uint32_t device_id = 0;
    uint8_t wire_session[CONTINUITY_INPUT_SESSION_ID_SIZE] = {0};
    wire_session[0] = 0xA5U;
    uint32_t wire_sequence = 1U;
    continuity_input_lease lease;
    continuity_input_lease_init(&lease);
    CHECK(continuity_input_lease_start(&lease, "peer-capture-fixture", wire_session,
                                      60000U, true, 1000U) == CONTINUITY_INPUT_RESULT_OK);
    continuity_input_wire_message open = {0};
    open.type = CONTINUITY_INPUT_WIRE_OPEN;
    memcpy(open.session_id, wire_session, sizeof(open.session_id));
    open.sequence = wire_sequence;
    open.lease_ms = 60000U;
    continuity_input_wire_message incoming = {0};
    CHECK(wire_roundtrip(&open, &incoming) == 0);
    CHECK(incoming.type == CONTINUITY_INPUT_WIRE_OPEN && incoming.sequence == 1U &&
          incoming.lease_ms == open.lease_ms);
    continuity_input_lease_effect open_effect = {0};
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-capture-fixture", wire_session,
                                               incoming.sequence, 1000U, &open_effect) ==
          CONTINUITY_INPUT_RESULT_OK);
    continuity_input_wire_message ready = {0};
    ready.type = CONTINUITY_INPUT_WIRE_READY;
    memcpy(ready.session_id, wire_session, sizeof(ready.session_id));
    ready.sequence = 1U;
    ready.lease_ms = open.lease_ms;
    CHECK(wire_roundtrip(&ready, &incoming) == 0);
    CHECK(incoming.type == CONTINUITY_INPUT_WIRE_READY && incoming.sequence == 1U &&
          incoming.lease_ms == open.lease_ms);
    uint64_t lease_now = 1000U;
    for (size_t i = 0; i < count; i++) {
        continuity_input_capture_event *event = &events[i];
        if (event->type == CONTINUITY_INPUT_CAPTURE_STARTED) {
            started++;
            CHECK(event->sequence == 77U);
            device_id = event->device_id;
            continuity_input_wire_message ignored;
            CHECK(continuity_input_wire_from_capture(event, wire_session, 1U, &ignored) == 1);
        } else if (event->type == CONTINUITY_INPUT_CAPTURE_STOPPED) {
            stopped++;
        } else {
            CHECK(event->type == CONTINUITY_INPUT_CAPTURE_INPUT);
            CHECK(event->sequence == 77U);
            CHECK(event->device_id == device_id);
            continuity_input_wire_message outgoing;
            continuity_input_wire_message incoming;
            memset(&outgoing, 0, sizeof(outgoing));
            memset(&incoming, 0, sizeof(incoming));
            wire_sequence++;
            int mapped = continuity_input_wire_from_capture(event, wire_session, wire_sequence,
                                                             &outgoing);
            CHECK(mapped == 0);
            if (mapped != 0) continue;
            CHECK(outgoing.type == CONTINUITY_INPUT_WIRE_EVENT);
            int transported = wire_roundtrip(&outgoing, &incoming);
            CHECK(transported == 0);
            if (transported != 0) continue;
            CHECK(incoming.sequence == wire_sequence);
            CHECK(incoming.type == CONTINUITY_INPUT_WIRE_EVENT);
            continuity_input_lease_effect effect = {0};
            CHECK(continuity_input_lease_accept_frame(&lease, "peer-capture-fixture",
                                                       wire_session, incoming.sequence,
                                                       ++lease_now, &effect) ==
                  CONTINUITY_INPUT_RESULT_OK);
            CHECK(!effect.clear_input);
            const continuity_input_ei_event *input = &incoming.event;
            switch (input->type) {
            case CONTINUITY_INPUT_EI_KEY:
                if (input->data.key.pressed) key_down++;
                else key_up++;
                CHECK(input->data.key.code == KEY_A);
                break;
            case CONTINUITY_INPUT_EI_POINTER_MOTION:
                motion++;
                CHECK(fabs(input->data.motion.dx - 3.5) < 0.001);
                CHECK(fabs(input->data.motion.dy + 2.25) < 0.001);
                break;
            case CONTINUITY_INPUT_EI_BUTTON:
                if (input->data.button.pressed) button_down++;
                else button_up++;
                CHECK(input->data.button.code == BTN_LEFT);
                break;
            case CONTINUITY_INPUT_EI_SCROLL_DELTA:
                scroll_delta++;
                CHECK(fabs(input->data.scroll.dy - 30.0) < 0.001);
                break;
            case CONTINUITY_INPUT_EI_SCROLL_DISCRETE:
                scroll_discrete++;
                CHECK(input->data.discrete.dx == -120);
                CHECK(input->data.discrete.dy == 240);
                break;
            case CONTINUITY_INPUT_EI_SCROLL_STOP:
                scroll_stop++;
                CHECK(!input->data.scroll_control.x);
                CHECK(input->data.scroll_control.y);
                break;
            case CONTINUITY_INPUT_EI_SCROLL_CANCEL:
                scroll_cancel++;
                CHECK(input->data.scroll_control.x);
                CHECK(!input->data.scroll_control.y);
                break;
            default:
                CHECK(false);
            }
        }
    }
    CHECK(started == 1U);
    CHECK(stopped == 0U);
    CHECK(key_down == 1U && key_up == 1U);
    CHECK(motion == 1U);
    CHECK(button_down == 1U && button_up == 1U);
    CHECK(scroll_delta == 1U && scroll_discrete == 1U);
    CHECK(scroll_stop == 1U && scroll_cancel == 1U);

    eis_device_stop_emulating(f.device);
    pump(&f, capture, events, 32, &count, 50);
    CHECK(!continuity_input_ei_capture_active(capture));
    CHECK(count > 0 && events[count - 1U].type == CONTINUITY_INPUT_CAPTURE_STOPPED);
    if (count > 0 && events[count - 1U].type == CONTINUITY_INPUT_CAPTURE_STOPPED) {
        continuity_input_wire_message outgoing;
        continuity_input_wire_message incoming;
        memset(&outgoing, 0, sizeof(outgoing));
        memset(&incoming, 0, sizeof(incoming));
        wire_sequence++;
        int mapped = continuity_input_wire_from_capture(&events[count - 1U], wire_session,
                                                         wire_sequence, &outgoing);
        CHECK(mapped == 0);
        if (mapped == 0) {
            CHECK(outgoing.type == CONTINUITY_INPUT_WIRE_STOP);
            int transported = wire_roundtrip(&outgoing, &incoming);
            CHECK(transported == 0);
            if (transported == 0) {
                CHECK(incoming.type == CONTINUITY_INPUT_WIRE_STOP &&
                      incoming.sequence == wire_sequence);
                continuity_input_lease_effect effect = {0};
                CHECK(continuity_input_lease_stop_peer(&lease, "peer-capture-fixture",
                                                       wire_session, &effect) ==
                      CONTINUITY_INPUT_RESULT_OK);
                CHECK(effect.clear_input && !lease.active);
            }
        }
    }

    continuity_input_ei_capture_free(capture);
    if (f.device) eis_device_unref(f.device);
    if (f.seat) eis_seat_unref(f.seat);
    if (f.client) eis_client_unref(f.client);
    eis_unref(f.context);
}

static void test_invalid_fd(void) {
    continuity_input_capture_result result = CONTINUITY_INPUT_CAPTURE_OK;
    CHECK(continuity_input_ei_capture_new(-1, &result) == NULL);
    CHECK(result == CONTINUITY_INPUT_CAPTURE_ARGUMENT);
}

int main(void) {
    test_invalid_fd();
    test_capture_receiver();
    if (failures) {
        fprintf(stderr, "input-ei-capture tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("input-ei-capture tests: PASS");
    return 0;
}
