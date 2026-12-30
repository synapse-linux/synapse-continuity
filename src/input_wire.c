// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_wire.h"
#include "continuity_internal.h"

#include <errno.h>
#include <float.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <limits.h>
#include <poll.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define INPUT_WIRE_COMMON_SIZE (1U + CONTINUITY_INPUT_SESSION_ID_SIZE)
#define INPUT_WIRE_EVENT_OFFSET INPUT_WIRE_COMMON_SIZE
#define INPUT_WIRE_DOUBLE_MAX 4096.0

_Static_assert(CONTINUITY_INPUT_WIRE_FRAME_HEADER_SIZE == CONTINUITY_FRAME_HEADER,
               "input wire frame header size must match SC1");
_Static_assert(sizeof(double) == sizeof(uint64_t), "input wire requires binary64 doubles");
_Static_assert(DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024, "input wire requires IEEE-754 binary64");
_Static_assert(CONTINUITY_INPUT_LEASE_MAX_MS <= UINT32_MAX,
               "wire lease duration must fit in u32 milliseconds");

static bool sequence_valid(continuity_input_wire_type type, uint32_t sequence) {
    if (type == CONTINUITY_INPUT_WIRE_OPEN || type == CONTINUITY_INPUT_WIRE_READY)
        return sequence == 1U;
    return sequence >= 2U;
}

static bool session_id_valid(const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE]) {
    uint8_t nonzero = 0;
    if (!session_id) return false;
    for (size_t i = 0; i < CONTINUITY_INPUT_SESSION_ID_SIZE; i++)
        nonzero |= session_id[i];
    return nonzero != 0;
}

int continuity_input_wire_session_id_generate(
    uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE]) {
    if (!session_id) {
        errno = EINVAL;
        return -1;
    }
    for (unsigned attempt = 0; attempt < 4U; attempt++) {
        size_t offset = 0;
        while (offset < CONTINUITY_INPUT_SESSION_ID_SIZE) {
            ssize_t count = getrandom(session_id + offset,
                                      CONTINUITY_INPUT_SESSION_ID_SIZE - offset, 0);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) {
                if (count == 0) errno = EIO;
                memset(session_id, 0, CONTINUITY_INPUT_SESSION_ID_SIZE);
                return -1;
            }
            offset += (size_t)count;
        }
        if (session_id_valid(session_id)) return 0;
    }
    memset(session_id, 0, CONTINUITY_INPUT_SESSION_ID_SIZE);
    errno = EIO;
    return -1;
}

static void put_u32(uint8_t *out, uint32_t value) {
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

static uint32_t get_u32(const uint8_t *in) {
    return (uint32_t)in[0] | ((uint32_t)in[1] << 8) |
           ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
}

static void put_u64(uint8_t *out, uint64_t value) {
    for (unsigned i = 0; i < 8U; i++) out[i] = (uint8_t)(value >> (i * 8U));
}

static uint64_t get_u64(const uint8_t *in) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8U; i++) value |= (uint64_t)in[i] << (i * 8U);
    return value;
}

static void put_double(uint8_t *out, double value) {
    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    put_u64(out, bits);
}

static double get_double(const uint8_t *in) {
    uint64_t bits = get_u64(in);
    double value = 0.0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static bool event_payload_size(const continuity_input_ei_event *event, size_t *size_out) {
    if (!event || !size_out) return false;
    switch (event->type) {
    case CONTINUITY_INPUT_EI_POINTER_MOTION:
        if (!isfinite(event->data.motion.dx) || !isfinite(event->data.motion.dy) ||
            fabs(event->data.motion.dx) > INPUT_WIRE_DOUBLE_MAX ||
            fabs(event->data.motion.dy) > INPUT_WIRE_DOUBLE_MAX ||
            (event->data.motion.dx == 0.0 && event->data.motion.dy == 0.0)) return false;
        *size_out = 16U;
        return true;
    case CONTINUITY_INPUT_EI_KEY:
        if (event->data.key.code == KEY_RESERVED || event->data.key.code > KEY_MAX) return false;
        *size_out = 5U;
        return true;
    case CONTINUITY_INPUT_EI_BUTTON:
        if (event->data.button.code < BTN_MISC || event->data.button.code > KEY_MAX) return false;
        *size_out = 5U;
        return true;
    case CONTINUITY_INPUT_EI_SCROLL_DELTA:
        if (!isfinite(event->data.scroll.dx) || !isfinite(event->data.scroll.dy) ||
            fabs(event->data.scroll.dx) > INPUT_WIRE_DOUBLE_MAX ||
            fabs(event->data.scroll.dy) > INPUT_WIRE_DOUBLE_MAX ||
            (event->data.scroll.dx == 0.0 && event->data.scroll.dy == 0.0)) return false;
        *size_out = 16U;
        return true;
    case CONTINUITY_INPUT_EI_SCROLL_DISCRETE:
        if (event->data.discrete.dx < -4096 || event->data.discrete.dx > 4096 ||
            event->data.discrete.dy < -4096 || event->data.discrete.dy > 4096 ||
            (event->data.discrete.dx == 0 && event->data.discrete.dy == 0)) return false;
        *size_out = 8U;
        return true;
    case CONTINUITY_INPUT_EI_SCROLL_STOP:
    case CONTINUITY_INPUT_EI_SCROLL_CANCEL:
        if (!event->data.scroll_control.x && !event->data.scroll_control.y) return false;
        *size_out = 1U;
        return true;
    default:
        return false;
    }
}

static void encode_event(const continuity_input_ei_event *event, uint8_t *out) {
    out[0] = (uint8_t)event->type;
    switch (event->type) {
    case CONTINUITY_INPUT_EI_POINTER_MOTION:
        put_double(out + 1, event->data.motion.dx);
        put_double(out + 9, event->data.motion.dy);
        break;
    case CONTINUITY_INPUT_EI_KEY:
        put_u32(out + 1, event->data.key.code);
        out[5] = event->data.key.pressed ? 1U : 0U;
        break;
    case CONTINUITY_INPUT_EI_BUTTON:
        put_u32(out + 1, event->data.button.code);
        out[5] = event->data.button.pressed ? 1U : 0U;
        break;
    case CONTINUITY_INPUT_EI_SCROLL_DELTA:
        put_double(out + 1, event->data.scroll.dx);
        put_double(out + 9, event->data.scroll.dy);
        break;
    case CONTINUITY_INPUT_EI_SCROLL_DISCRETE:
        put_u32(out + 1, (uint32_t)event->data.discrete.dx);
        put_u32(out + 5, (uint32_t)event->data.discrete.dy);
        break;
    case CONTINUITY_INPUT_EI_SCROLL_STOP:
    case CONTINUITY_INPUT_EI_SCROLL_CANCEL:
        out[1] = (uint8_t)((event->data.scroll_control.x ? 1U : 0U) |
                           (event->data.scroll_control.y ? 2U : 0U));
        break;
    default:
        break;
    }
}

static bool decode_event(const uint8_t *in, size_t length, continuity_input_ei_event *event) {
    if (!in || !event || length == 0) return false;
    memset(event, 0, sizeof(*event));
    event->type = (continuity_input_ei_event_type)in[0];
    size_t expected = 0;
    /* Validate the enum and numeric domains before reading type-specific data. */
    switch (event->type) {
    case CONTINUITY_INPUT_EI_POINTER_MOTION:
    case CONTINUITY_INPUT_EI_SCROLL_DELTA:
        expected = 16U;
        break;
    case CONTINUITY_INPUT_EI_KEY:
    case CONTINUITY_INPUT_EI_BUTTON:
        expected = 5U;
        break;
    case CONTINUITY_INPUT_EI_SCROLL_DISCRETE:
        expected = 8U;
        break;
    case CONTINUITY_INPUT_EI_SCROLL_STOP:
    case CONTINUITY_INPUT_EI_SCROLL_CANCEL:
        expected = 1U;
        break;
    default:
        return false;
    }
    if (length != 1U + expected) return false;

    switch (event->type) {
    case CONTINUITY_INPUT_EI_POINTER_MOTION:
        event->data.motion.dx = get_double(in + 1);
        event->data.motion.dy = get_double(in + 9);
        break;
    case CONTINUITY_INPUT_EI_KEY: {
        uint32_t code = get_u32(in + 1);
        if (in[5] > 1U) return false;
        event->data.key.code = code;
        event->data.key.pressed = in[5] != 0;
        break;
    }
    case CONTINUITY_INPUT_EI_BUTTON: {
        uint32_t code = get_u32(in + 1);
        if (in[5] > 1U) return false;
        event->data.button.code = code;
        event->data.button.pressed = in[5] != 0;
        break;
    }
    case CONTINUITY_INPUT_EI_SCROLL_DELTA:
        event->data.scroll.dx = get_double(in + 1);
        event->data.scroll.dy = get_double(in + 9);
        break;
    case CONTINUITY_INPUT_EI_SCROLL_DISCRETE: {
        uint32_t dx = get_u32(in + 1);
        uint32_t dy = get_u32(in + 5);
        memcpy(&event->data.discrete.dx, &dx, sizeof(dx));
        memcpy(&event->data.discrete.dy, &dy, sizeof(dy));
        break;
    }
    case CONTINUITY_INPUT_EI_SCROLL_STOP:
    case CONTINUITY_INPUT_EI_SCROLL_CANCEL:
        if ((in[1] & (uint8_t)~3U) != 0U) return false;
        event->data.scroll_control.x = (in[1] & 1U) != 0U;
        event->data.scroll_control.y = (in[1] & 2U) != 0U;
        break;
    default:
        return false;
    }
    size_t checked = 0;
    return event_payload_size(event, &checked) && checked == expected;
}

int continuity_input_wire_encode(const continuity_input_wire_message *message,
                                 uint8_t *out, size_t capacity, size_t *length_out) {
    if (!message || !out || !length_out) return -1;
    *length_out = 0;
    if (!sequence_valid(message->type, message->sequence) ||
        !session_id_valid(message->session_id)) return -1;

    uint8_t payload[CONTINUITY_INPUT_WIRE_MAX_PAYLOAD];
    memset(payload, 0, sizeof(payload));
    size_t length = INPUT_WIRE_COMMON_SIZE;
    payload[0] = (uint8_t)message->type;
    memcpy(payload + 1, message->session_id, CONTINUITY_INPUT_SESSION_ID_SIZE);
    if (message->type == CONTINUITY_INPUT_WIRE_EVENT) {
        size_t event_size = 0;
        if (!event_payload_size(&message->event, &event_size)) return -1;
        encode_event(&message->event, payload + INPUT_WIRE_EVENT_OFFSET);
        length += 1U + event_size;
    } else if (message->type == CONTINUITY_INPUT_WIRE_OPEN ||
               message->type == CONTINUITY_INPUT_WIRE_READY) {
        if (message->lease_ms < CONTINUITY_INPUT_LEASE_MIN_MS ||
            message->lease_ms > CONTINUITY_INPUT_LEASE_MAX_MS) return -1;
        put_u32(payload + INPUT_WIRE_COMMON_SIZE, message->lease_ms);
        length += sizeof(uint32_t);
    } else if (message->type != CONTINUITY_INPUT_WIRE_HEARTBEAT &&
               message->type != CONTINUITY_INPUT_WIRE_STOP) {
        return -1;
    }

    continuity_frame frame = {
        .type = CONTINUITY_MSG_EVENT,
        .flags = 0,
        .seq = message->sequence,
        .length = (uint32_t)length,
        .payload = payload,
    };
    return continuity_frame_encode(&frame, out, capacity, length_out);
}

int continuity_input_wire_decode(const uint8_t *wire, size_t length,
                                 continuity_input_wire_message *message_out) {
    if (!wire || !message_out || length < CONTINUITY_FRAME_HEADER ||
        length > CONTINUITY_INPUT_WIRE_MAX_FRAME) return -1;
    continuity_frame frame;
    if (continuity_frame_decode(wire, length, &frame) != 0 ||
        frame.type != CONTINUITY_MSG_EVENT || frame.flags != 0 || frame.seq == 0 ||
        (size_t)frame.length + CONTINUITY_FRAME_HEADER != length ||
        frame.length < INPUT_WIRE_COMMON_SIZE || frame.length > CONTINUITY_INPUT_WIRE_MAX_PAYLOAD)
        return -1;

    continuity_input_wire_message decoded;
    memset(&decoded, 0, sizeof(decoded));
    decoded.type = (continuity_input_wire_type)frame.payload[0];
    decoded.sequence = frame.seq;
    memcpy(decoded.session_id, frame.payload + 1, CONTINUITY_INPUT_SESSION_ID_SIZE);
    if (!sequence_valid(decoded.type, decoded.sequence) ||
        !session_id_valid(decoded.session_id)) return -1;

    size_t payload_length = frame.length - INPUT_WIRE_COMMON_SIZE;
    if (decoded.type == CONTINUITY_INPUT_WIRE_HEARTBEAT ||
        decoded.type == CONTINUITY_INPUT_WIRE_STOP) {
        if (payload_length != 0) return -1;
    } else if (decoded.type == CONTINUITY_INPUT_WIRE_OPEN ||
               decoded.type == CONTINUITY_INPUT_WIRE_READY) {
        if (payload_length != sizeof(uint32_t)) return -1;
        decoded.lease_ms = get_u32(frame.payload + INPUT_WIRE_COMMON_SIZE);
        if (decoded.lease_ms < CONTINUITY_INPUT_LEASE_MIN_MS ||
            decoded.lease_ms > CONTINUITY_INPUT_LEASE_MAX_MS) return -1;
    } else if (decoded.type == CONTINUITY_INPUT_WIRE_EVENT) {
        if (!decode_event(frame.payload + INPUT_WIRE_EVENT_OFFSET, payload_length,
                          &decoded.event)) return -1;
    } else {
        return -1;
    }
    *message_out = decoded;
    return 0;
}

int continuity_input_wire_from_capture(
    const continuity_input_capture_event *captured,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE],
    uint32_t sequence, continuity_input_wire_message *message_out) {
    if (!captured || !session_id || !message_out) return -1;
    if (captured->type == CONTINUITY_INPUT_CAPTURE_STARTED) return 1;
    if (sequence < 2U || !session_id_valid(session_id)) return -1;

    continuity_input_wire_message message;
    memset(&message, 0, sizeof(message));
    memcpy(message.session_id, session_id, sizeof(message.session_id));
    message.sequence = sequence;
    if (captured->type == CONTINUITY_INPUT_CAPTURE_STOPPED) {
        message.type = CONTINUITY_INPUT_WIRE_STOP;
    } else if (captured->type == CONTINUITY_INPUT_CAPTURE_INPUT) {
        size_t event_size = 0;
        if (!event_payload_size(&captured->input, &event_size)) return -1;
        (void)event_size;
        message.type = CONTINUITY_INPUT_WIRE_EVENT;
        message.event = captured->input;
    } else {
        return -1;
    }
    *message_out = message;
    return 0;
}

static int socket_write_all(int fd, const uint8_t *buf, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t written = send(fd, buf + offset, length - offset, MSG_NOSIGNAL);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return -1;
        offset += (size_t)written;
    }
    return 0;
}

static int socket_read_all(int fd, uint8_t *buf, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t received = recv(fd, buf + offset, length - offset, 0);
        if (received < 0 && errno == EINTR) continue;
        if (received <= 0) return -1;
        offset += (size_t)received;
    }
    return 0;
}

static uint64_t monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

static int wait_fd_until(int fd, short events, uint64_t deadline_ms) {
    for (;;) {
        uint64_t now = monotonic_ms();
        if (now == 0 || now >= deadline_ms) return -1;
        uint64_t remaining = deadline_ms - now;
        int timeout = remaining > (uint64_t)INT_MAX ? INT_MAX : (int)remaining;
        struct pollfd pfd = {.fd = fd, .events = events, .revents = 0};
        int ready = poll(&pfd, 1, timeout);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0 || (pfd.revents & POLLNVAL)) return -1;
        if (pfd.revents & events) return 0;
        if (pfd.revents & (POLLERR | POLLHUP)) return -1;
    }
}

static int socket_write_all_until(int fd, const uint8_t *buf, size_t length,
                                  uint64_t deadline_ms) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t written = send(fd, buf + offset, length - offset,
                               MSG_NOSIGNAL | MSG_DONTWAIT);
        if (written > 0) {
            offset += (size_t)written;
            continue;
        }
        if (written < 0 && errno == EINTR) continue;
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (wait_fd_until(fd, POLLOUT, deadline_ms) == 0) continue;
        }
        return -1;
    }
    return 0;
}

static int socket_read_all_until(int fd, uint8_t *buf, size_t length,
                                 uint64_t deadline_ms) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t received = recv(fd, buf + offset, length - offset, MSG_DONTWAIT);
        if (received > 0) {
            offset += (size_t)received;
            continue;
        }
        if (received == 0) return -1;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (wait_fd_until(fd, POLLIN, deadline_ms) == 0) continue;
        }
        return -1;
    }
    return 0;
}

int continuity_input_wire_send(int fd, const continuity_input_wire_message *message) {
    if (fd < 0 || !message) return -1;
    uint8_t wire[CONTINUITY_INPUT_WIRE_MAX_FRAME];
    size_t length = 0;
    if (continuity_input_wire_encode(message, wire, sizeof(wire), &length) != 0) return -1;
    return socket_write_all(fd, wire, length);
}

int continuity_input_wire_receive(int fd, continuity_input_wire_message *message_out) {
    if (fd < 0 || !message_out) return -1;
    uint8_t wire[CONTINUITY_INPUT_WIRE_MAX_FRAME];
    if (socket_read_all(fd, wire, CONTINUITY_FRAME_HEADER) != 0) return -1;
    if (memcmp(wire, CONTINUITY_IPC_MAGIC, 4) != 0 || wire[4] != CONTINUITY_IPC_VERSION ||
        wire[5] != CONTINUITY_MSG_EVENT || wire[6] != 0 || wire[7] != 0) return -1;
    uint32_t payload_length = get_u32(wire + 12);
    if (payload_length > CONTINUITY_INPUT_WIRE_MAX_PAYLOAD) return -1;
    if (socket_read_all(fd, wire + CONTINUITY_FRAME_HEADER, payload_length) != 0) return -1;
    return continuity_input_wire_decode(wire, CONTINUITY_FRAME_HEADER + payload_length,
                                        message_out);
}

int continuity_input_wire_send_until(int fd, const continuity_input_wire_message *message,
                                     uint64_t deadline_ms) {
    if (fd < 0 || !message || deadline_ms == 0) return -1;
    uint8_t wire[CONTINUITY_INPUT_WIRE_MAX_FRAME];
    size_t length = 0;
    if (continuity_input_wire_encode(message, wire, sizeof(wire), &length) != 0) return -1;
    return socket_write_all_until(fd, wire, length, deadline_ms);
}

int continuity_input_wire_receive_until(int fd, continuity_input_wire_message *message_out,
                                        uint64_t deadline_ms) {
    if (fd < 0 || !message_out || deadline_ms == 0) return -1;
    uint8_t wire[CONTINUITY_INPUT_WIRE_MAX_FRAME];
    if (socket_read_all_until(fd, wire, CONTINUITY_FRAME_HEADER, deadline_ms) != 0) return -1;
    if (memcmp(wire, CONTINUITY_IPC_MAGIC, 4) != 0 || wire[4] != CONTINUITY_IPC_VERSION ||
        wire[5] != CONTINUITY_MSG_EVENT || wire[6] != 0 || wire[7] != 0) return -1;
    uint32_t payload_length = get_u32(wire + 12);
    if (payload_length > CONTINUITY_INPUT_WIRE_MAX_PAYLOAD) return -1;
    if (socket_read_all_until(fd, wire + CONTINUITY_FRAME_HEADER, payload_length,
                              deadline_ms) != 0) return -1;
    return continuity_input_wire_decode(wire, CONTINUITY_FRAME_HEADER + payload_length,
                                        message_out);
}
