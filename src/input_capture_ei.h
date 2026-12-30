// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_INPUT_CAPTURE_EI_H
#define SYNAPSE_CONTINUITY_INPUT_CAPTURE_EI_H

#include "input_ei.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct continuity_input_ei_capture continuity_input_ei_capture;

typedef enum {
    CONTINUITY_INPUT_CAPTURE_STARTED = 0,
    CONTINUITY_INPUT_CAPTURE_STOPPED,
    CONTINUITY_INPUT_CAPTURE_INPUT
} continuity_input_capture_event_type;

typedef struct {
    continuity_input_capture_event_type type;
    uint32_t device_id;
    uint32_t sequence;
    uint32_t capabilities;
    uint64_t time_us;
    continuity_input_ei_event input;
} continuity_input_capture_event;

typedef enum {
    CONTINUITY_INPUT_CAPTURE_OK = 0,
    CONTINUITY_INPUT_CAPTURE_ARGUMENT,
    CONTINUITY_INPUT_CAPTURE_NOT_CONNECTED,
    CONTINUITY_INPUT_CAPTURE_NOT_READY,
    CONTINUITY_INPUT_CAPTURE_QUEUE_FULL,
    CONTINUITY_INPUT_CAPTURE_INVALID_EVENT,
    CONTINUITY_INPUT_CAPTURE_FAILURE
} continuity_input_capture_result;

/* Takes ownership of an InputCapture.ConnectToEIS descriptor. This is a
 * libei receiver: it only reports events from the active portal-controlled
 * capture and never injects input or creates a portal session. */
continuity_input_ei_capture *continuity_input_ei_capture_new(
    int portal_fd, continuity_input_capture_result *result);
void continuity_input_ei_capture_free(continuity_input_ei_capture *capture);

int continuity_input_ei_capture_fd(const continuity_input_ei_capture *capture);
bool continuity_input_ei_capture_connected(const continuity_input_ei_capture *capture);
bool continuity_input_ei_capture_ready(const continuity_input_ei_capture *capture);
bool continuity_input_ei_capture_active(const continuity_input_ei_capture *capture);
/* The portal activation ID must match every currently active EIS device. */
bool continuity_input_ei_capture_active_sequence_matches(
    const continuity_input_ei_capture *capture, uint32_t sequence);

/* Call when the EIS descriptor is readable; event processing is bounded by the
 * input queue. Any unrepresentable or overflowed event fails the capture closed. */
continuity_input_capture_result continuity_input_ei_capture_dispatch(
    continuity_input_ei_capture *capture);

/* Dequeue one normalized start/stop/input event. Returns false when empty. */
bool continuity_input_ei_capture_pop(
    continuity_input_ei_capture *capture,
    continuity_input_capture_event *event);

#endif
