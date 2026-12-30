// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"
#include "input_wire.h"

#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static unsigned failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

static continuity_input_wire_message base_message(continuity_input_wire_type type,
                                                   uint32_t sequence) {
    continuity_input_wire_message message;
    memset(&message, 0, sizeof(message));
    message.type = type;
    message.sequence = sequence;
    message.session_id[0] = 0xA5;
    message.session_id[15] = 0x5A;
    return message;
}

static int roundtrip(continuity_input_wire_message *message,
                     continuity_input_wire_message *decoded) {
    if (!decoded) return -1;
    memset(decoded, 0, sizeof(*decoded));
    uint8_t wire[CONTINUITY_INPUT_WIRE_MAX_FRAME];
    size_t length = 0;
    if (continuity_input_wire_encode(message, wire, sizeof(wire), &length) != 0) return -1;
    return continuity_input_wire_decode(wire, length, decoded);
}

static void test_session_id_generate(void) {
    uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE] = {0};
    CHECK(continuity_input_wire_session_id_generate(NULL) != 0);
    CHECK(continuity_input_wire_session_id_generate(session_id) == 0);
    uint8_t nonzero = 0;
    for (size_t i = 0; i < sizeof(session_id); i++) nonzero |= session_id[i];
    CHECK(nonzero != 0);
}

static void test_lifecycle(void) {
    continuity_input_wire_message message = base_message(CONTINUITY_INPUT_WIRE_HEARTBEAT, 2);
    continuity_input_wire_message decoded;
    CHECK(roundtrip(&message, &decoded) == 0);
    CHECK(decoded.type == message.type && decoded.sequence == message.sequence);
    CHECK(memcmp(decoded.session_id, message.session_id, sizeof(message.session_id)) == 0);

    message = base_message(CONTINUITY_INPUT_WIRE_STOP, 3);
    CHECK(roundtrip(&message, &decoded) == 0);
    CHECK(decoded.type == CONTINUITY_INPUT_WIRE_STOP && decoded.sequence == 3);
}

static void test_session_control(void) {
    const uint32_t durations[] = {
        (uint32_t)CONTINUITY_INPUT_LEASE_MIN_MS,
        60000U,
        (uint32_t)CONTINUITY_INPUT_LEASE_MAX_MS
    };
    continuity_input_wire_message decoded;
    for (size_t i = 0; i < sizeof(durations) / sizeof(durations[0]); i++) {
        continuity_input_wire_message open = base_message(CONTINUITY_INPUT_WIRE_OPEN, 1);
        open.lease_ms = durations[i];
        CHECK(roundtrip(&open, &decoded) == 0);
        CHECK(decoded.type == CONTINUITY_INPUT_WIRE_OPEN && decoded.sequence == 1);
        CHECK(decoded.lease_ms == open.lease_ms);
        CHECK(memcmp(decoded.session_id, open.session_id, sizeof(open.session_id)) == 0);

        continuity_input_wire_message ready = base_message(CONTINUITY_INPUT_WIRE_READY, 1);
        ready.lease_ms = durations[i];
        CHECK(roundtrip(&ready, &decoded) == 0);
        CHECK(decoded.type == CONTINUITY_INPUT_WIRE_READY && decoded.sequence == 1);
        CHECK(decoded.lease_ms == ready.lease_ms);
        CHECK(memcmp(decoded.session_id, ready.session_id, sizeof(ready.session_id)) == 0);
    }
}

static void test_input_events(void) {
    continuity_input_wire_message message = base_message(CONTINUITY_INPUT_WIRE_EVENT, 10);
    continuity_input_wire_message decoded;

    message.event.type = CONTINUITY_INPUT_EI_POINTER_MOTION;
    message.event.data.motion.dx = -123.5;
    message.event.data.motion.dy = 42.25;
    CHECK(roundtrip(&message, &decoded) == 0);
    CHECK(decoded.event.type == message.event.type);
    CHECK(decoded.event.data.motion.dx == -123.5 && decoded.event.data.motion.dy == 42.25);

    message.sequence++;
    message.event.type = CONTINUITY_INPUT_EI_KEY;
    message.event.data.key.code = KEY_A;
    message.event.data.key.pressed = true;
    CHECK(roundtrip(&message, &decoded) == 0);
    CHECK(decoded.event.type == message.event.type);
    CHECK(decoded.event.data.key.code == KEY_A && decoded.event.data.key.pressed);

    message.sequence++;
    message.event.type = CONTINUITY_INPUT_EI_BUTTON;
    message.event.data.button.code = BTN_LEFT;
    message.event.data.button.pressed = false;
    CHECK(roundtrip(&message, &decoded) == 0);
    CHECK(decoded.event.type == message.event.type);
    CHECK(decoded.event.data.button.code == BTN_LEFT && !decoded.event.data.button.pressed);

    message.sequence++;
    message.event.type = CONTINUITY_INPUT_EI_SCROLL_DELTA;
    message.event.data.scroll.dx = 0.5;
    message.event.data.scroll.dy = -1.25;
    CHECK(roundtrip(&message, &decoded) == 0);
    CHECK(decoded.event.type == message.event.type);
    CHECK(decoded.event.data.scroll.dx == 0.5 && decoded.event.data.scroll.dy == -1.25);

    message.sequence++;
    message.event.type = CONTINUITY_INPUT_EI_SCROLL_DISCRETE;
    message.event.data.discrete.dx = -4;
    message.event.data.discrete.dy = 6;
    CHECK(roundtrip(&message, &decoded) == 0);
    CHECK(decoded.event.type == message.event.type);
    CHECK(decoded.event.data.discrete.dx == -4 && decoded.event.data.discrete.dy == 6);

    message.sequence++;
    message.event.type = CONTINUITY_INPUT_EI_SCROLL_STOP;
    message.event.data.scroll_control.x = true;
    message.event.data.scroll_control.y = false;
    CHECK(roundtrip(&message, &decoded) == 0);
    CHECK(decoded.event.type == message.event.type);
    CHECK(decoded.event.data.scroll_control.x && !decoded.event.data.scroll_control.y);

    message.sequence++;
    message.event.type = CONTINUITY_INPUT_EI_SCROLL_CANCEL;
    message.event.data.scroll_control.x = false;
    message.event.data.scroll_control.y = true;
    CHECK(roundtrip(&message, &decoded) == 0);
    CHECK(decoded.event.type == message.event.type);
    CHECK(!decoded.event.data.scroll_control.x && decoded.event.data.scroll_control.y);
}

static void test_encode_refusals(void) {
    uint8_t wire[CONTINUITY_INPUT_WIRE_MAX_FRAME];
    size_t length = 99;
    continuity_input_wire_message message = base_message(CONTINUITY_INPUT_WIRE_HEARTBEAT, 2);
    CHECK(continuity_input_wire_encode(NULL, wire, sizeof(wire), &length) != 0);
    CHECK(continuity_input_wire_encode(&message, NULL, sizeof(wire), &length) != 0);
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), NULL) != 0);
    message.sequence = 0;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);

    message = base_message(CONTINUITY_INPUT_WIRE_HEARTBEAT, 2);
    memset(message.session_id, 0, sizeof(message.session_id));
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
    message = base_message((continuity_input_wire_type)99, 2);
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
    message = base_message(CONTINUITY_INPUT_WIRE_HEARTBEAT, 2);
    CHECK(continuity_input_wire_encode(&message, wire, 1, &length) != 0);

    message = base_message(CONTINUITY_INPUT_WIRE_OPEN, 1);
    message.lease_ms = (uint32_t)CONTINUITY_INPUT_LEASE_MIN_MS - 1U;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
    message.lease_ms = (uint32_t)CONTINUITY_INPUT_LEASE_MAX_MS + 1U;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
    message.lease_ms = (uint32_t)CONTINUITY_INPUT_LEASE_MIN_MS;
    message.sequence = 2;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
    message = base_message(CONTINUITY_INPUT_WIRE_READY, 2);
    message.lease_ms = 60000U;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);

    message = base_message(CONTINUITY_INPUT_WIRE_EVENT, 2);
    message.event.type = CONTINUITY_INPUT_EI_POINTER_MOTION;
    message.event.data.motion.dx = NAN;
    message.event.data.motion.dy = 1.0;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
    message.event.data.motion.dx = 0.0;
    message.event.data.motion.dy = 0.0;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
    message.event.data.motion.dx = 4096.01;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);

    message.event.type = CONTINUITY_INPUT_EI_KEY;
    message.event.data.key.code = KEY_RESERVED;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
    message.event.type = CONTINUITY_INPUT_EI_BUTTON;
    message.event.data.button.code = BTN_MISC - 1U;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);

    message.event.type = CONTINUITY_INPUT_EI_SCROLL_DISCRETE;
    message.event.data.discrete.dx = 0;
    message.event.data.discrete.dy = 0;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
    message.event.data.discrete.dx = 4097;
    message.event.data.discrete.dy = 0;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);

    message.event.type = CONTINUITY_INPUT_EI_SCROLL_STOP;
    message.event.data.scroll_control.x = false;
    message.event.data.scroll_control.y = false;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) != 0);
}

static void test_socket_transport(void) {
    int fds[2] = {-1, -1};
    continuity_input_wire_message message = base_message(CONTINUITY_INPUT_WIRE_EVENT, 71);
    continuity_input_wire_message decoded;
    message.event.type = CONTINUITY_INPUT_EI_POINTER_MOTION;
    message.event.data.motion.dx = 3.0;
    message.event.data.motion.dy = -2.5;

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
    if (fds[0] >= 0 && fds[1] >= 0) {
        CHECK(continuity_input_wire_send(fds[0], &message) == 0);
        CHECK(continuity_input_wire_receive(fds[1], &decoded) == 0);
        CHECK(decoded.sequence == 71 && decoded.event.type == CONTINUITY_INPUT_EI_POINTER_MOTION);
        CHECK(decoded.event.data.motion.dx == 3.0 && decoded.event.data.motion.dy == -2.5);
        close(fds[0]);
        close(fds[1]);
    }

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
    if (fds[0] >= 0 && fds[1] >= 0) {
        uint8_t wire[CONTINUITY_INPUT_WIRE_MAX_FRAME];
        size_t length = 0;
        CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
        if (length > 8U) {
            CHECK(write(fds[0], wire, 3U) == 3);
            CHECK(write(fds[0], wire + 3U, 5U) == 5);
            CHECK(write(fds[0], wire + 8U, length - 8U) == (ssize_t)(length - 8U));
            CHECK(continuity_input_wire_receive(fds[1], &decoded) == 0);
            CHECK(decoded.sequence == message.sequence);
        }
        close(fds[0]);
        close(fds[1]);
    }

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
    if (fds[0] >= 0 && fds[1] >= 0) {
        uint8_t wire[CONTINUITY_INPUT_WIRE_MAX_FRAME];
        size_t length = 0;
        CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
        CHECK(write(fds[0], wire, CONTINUITY_FRAME_HEADER + 1U) ==
              (ssize_t)(CONTINUITY_FRAME_HEADER + 1U));
        CHECK(shutdown(fds[0], SHUT_WR) == 0);
        CHECK(continuity_input_wire_receive(fds[1], &decoded) != 0);
        close(fds[0]);
        close(fds[1]);
    }

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
    if (fds[0] >= 0 && fds[1] >= 0) {
        close(fds[1]);
        CHECK(continuity_input_wire_send(fds[0], &message) != 0);
        close(fds[0]);
    }
}

static void test_decode_refusals(void) {
    uint8_t wire[CONTINUITY_INPUT_WIRE_MAX_FRAME];
    size_t length = 0;
    continuity_input_wire_message message = base_message(CONTINUITY_INPUT_WIRE_EVENT, 7);
    continuity_input_wire_message decoded;
    message.event.type = CONTINUITY_INPUT_EI_KEY;
    message.event.data.key.code = KEY_A;
    message.event.data.key.pressed = true;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
    CHECK(continuity_input_wire_decode(NULL, length, &decoded) != 0);
    CHECK(continuity_input_wire_decode(wire, length, NULL) != 0);
    CHECK(continuity_input_wire_decode(wire, length - 1U, &decoded) != 0);
    wire[length] = 0;
    CHECK(continuity_input_wire_decode(wire, length + 1U, &decoded) != 0);
    wire[length] = 0;

    uint8_t saved = wire[0];
    wire[0] ^= 1U;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);
    wire[0] = saved;
    saved = wire[4];
    wire[4]++;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);
    wire[4] = saved;
    saved = wire[5];
    wire[5] = CONTINUITY_MSG_REQUEST;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);
    wire[5] = saved;
    wire[6] = 1;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);
    wire[6] = 0;
    wire[8] = wire[9] = wire[10] = wire[11] = 0;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);

    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
    wire[16] = 99;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
    memset(wire + CONTINUITY_FRAME_HEADER + 1, 0, CONTINUITY_INPUT_SESSION_ID_SIZE);
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);

    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
    wire[CONTINUITY_FRAME_HEADER + 17] = 99;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);

    message.event.type = CONTINUITY_INPUT_EI_KEY;
    message.event.data.key.code = KEY_A;
    message.event.data.key.pressed = true;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
    wire[CONTINUITY_FRAME_HEADER + 17 + 5] = 2;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);

    message.event.type = CONTINUITY_INPUT_EI_SCROLL_STOP;
    message.event.data.scroll_control.x = true;
    message.event.data.scroll_control.y = false;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
    wire[CONTINUITY_FRAME_HEADER + 17 + 1] = 4;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);

    message = base_message(CONTINUITY_INPUT_WIRE_OPEN, 1);
    message.lease_ms = 60000U;
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
    wire[8] = 2;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);
    CHECK(continuity_input_wire_encode(&message, wire, sizeof(wire), &length) == 0);
    wire[CONTINUITY_FRAME_HEADER + 17] = 0xE7U;
    wire[CONTINUITY_FRAME_HEADER + 18] = 0x03U;
    CHECK(continuity_input_wire_decode(wire, length, &decoded) != 0);
}

int main(void) {
    test_session_id_generate();
    test_lifecycle();
    test_session_control();
    test_input_events();
    test_encode_refusals();
    test_decode_refusals();
    test_socket_transport();
    if (failures) {
        fprintf(stderr, "input wire tests: %u failure(s)\n", failures);
        return EXIT_FAILURE;
    }
    puts("input wire tests: PASS");
    return EXIT_SUCCESS;
}
