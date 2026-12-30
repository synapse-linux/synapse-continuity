// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_INPUT_WIRE_H
#define SYNAPSE_CONTINUITY_INPUT_WIRE_H

#include "input_capture_ei.h"

#include <stddef.h>
#include <stdint.h>

typedef enum {
    CONTINUITY_INPUT_WIRE_HEARTBEAT = 1,
    CONTINUITY_INPUT_WIRE_EVENT = 2,
    CONTINUITY_INPUT_WIRE_STOP = 3,
    CONTINUITY_INPUT_WIRE_OPEN = 4,
    CONTINUITY_INPUT_WIRE_READY = 5
} continuity_input_wire_type;

typedef struct {
    continuity_input_wire_type type;
    uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE];
    uint32_t sequence;
    uint32_t lease_ms;
    continuity_input_ei_event event;
} continuity_input_wire_message;

#define CONTINUITY_INPUT_WIRE_MAX_PAYLOAD 34U
#define CONTINUITY_INPUT_WIRE_FRAME_HEADER_SIZE 16U
#define CONTINUITY_INPUT_WIRE_MAX_FRAME \
    (CONTINUITY_INPUT_WIRE_FRAME_HEADER_SIZE + CONTINUITY_INPUT_WIRE_MAX_PAYLOAD)

/* Generate a fresh nonzero session tag. It is replay freshness only, not an
 * identity, secret, authentication token or trust credential. */
int continuity_input_wire_session_id_generate(
    uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE]);

/* Encodes one bounded open/ready control record, input event, heartbeat, or
 * stop as a generic SC1 frame with type EVENT and no descriptor flags. OPEN
 * and READY use sequence 1 and an explicit 1..300-second lease; data, heartbeat,
 * and STOP start at sequence 2. The session_id is a freshness tag, not a credential. */
int continuity_input_wire_encode(const continuity_input_wire_message *message,
                                 uint8_t *out, size_t capacity, size_t *length_out);
int continuity_input_wire_decode(const uint8_t *wire, size_t length,
                                 continuity_input_wire_message *message_out);

/* Map one normalized libei-capture event. STARTED is a local lifecycle marker
 * and returns 1 without producing a frame; INPUT and STOPPED return 0 with a
 * message. The caller supplies one session-wide sequence for each frame. */
int continuity_input_wire_from_capture(
    const continuity_input_capture_event *captured,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE],
    uint32_t sequence, continuity_input_wire_message *message_out);

/* Legacy blocking helpers are intended for bounded fixtures. Production session
 * paths use the absolute-deadline variants below. */
int continuity_input_wire_send(int fd, const continuity_input_wire_message *message);
int continuity_input_wire_receive(int fd, continuity_input_wire_message *message_out);
/* Deadline-aware nonblocking adapters. deadline_ms is an absolute
 * CLOCK_MONOTONIC deadline, shared across the whole frame (not reset per byte). */
int continuity_input_wire_send_until(int fd, const continuity_input_wire_message *message,
                                     uint64_t deadline_ms);
int continuity_input_wire_receive_until(int fd, continuity_input_wire_message *message_out,
                                        uint64_t deadline_ms);

#endif
