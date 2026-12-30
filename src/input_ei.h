// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_INPUT_EI_H
#define SYNAPSE_CONTINUITY_INPUT_EI_H

#include "input_lease.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct continuity_input_ei_sink continuity_input_ei_sink;

typedef enum {
    CONTINUITY_INPUT_EI_POINTER_MOTION = 0,
    CONTINUITY_INPUT_EI_KEY,
    CONTINUITY_INPUT_EI_BUTTON,
    CONTINUITY_INPUT_EI_SCROLL_DELTA,
    CONTINUITY_INPUT_EI_SCROLL_DISCRETE,
    CONTINUITY_INPUT_EI_SCROLL_STOP,
    CONTINUITY_INPUT_EI_SCROLL_CANCEL
} continuity_input_ei_event_type;

typedef struct {
    continuity_input_ei_event_type type;
    union {
        struct { double dx, dy; } motion;
        struct { uint32_t code; bool pressed; } key;
        struct { uint32_t code; bool pressed; } button;
        struct { double dx, dy; } scroll;
        struct { int32_t dx, dy; } discrete;
        struct { bool x, y; } scroll_control;
    } data;
} continuity_input_ei_event;

typedef enum {
    CONTINUITY_INPUT_EI_OK = 0,
    CONTINUITY_INPUT_EI_ARGUMENT,
    CONTINUITY_INPUT_EI_NOT_CONNECTED,
    CONTINUITY_INPUT_EI_NOT_READY,
    CONTINUITY_INPUT_EI_NO_DEVICE,
    CONTINUITY_INPUT_EI_AMBIGUOUS_DEVICE,
    CONTINUITY_INPUT_EI_INVALID_EVENT,
    CONTINUITY_INPUT_EI_INVALID_STATE,
    CONTINUITY_INPUT_EI_POLICY_REFUSED,
    CONTINUITY_INPUT_EI_FAILURE
} continuity_input_ei_result;

/* Takes ownership of portal_fd, including when initialization fails after
 * validating the descriptor. The caller must obtain it from a user-approved
 * RemoteDesktop.ConnectToEIS session; this function never opens a portal or
 * grants input authority itself. */
continuity_input_ei_sink *continuity_input_ei_sink_new(
    int portal_fd, continuity_input_ei_result *result);
void continuity_input_ei_sink_free(continuity_input_ei_sink *sink);

int continuity_input_ei_sink_fd(const continuity_input_ei_sink *sink);
bool continuity_input_ei_sink_connected(const continuity_input_ei_sink *sink);
/* True when a single resumed device provides each required input capability.
 * It does not mean that a lease is active or that emulation is in progress. */
bool continuity_input_ei_sink_ready(const continuity_input_ei_sink *sink);

/* Call when sink_fd is readable, or after queuing output, to advance the
 * libei protocol. Returns FAILURE after disconnect or dispatch failure. */
continuity_input_ei_result continuity_input_ei_sink_dispatch(
    continuity_input_ei_sink *sink);

/* Admit and inject one already-decoded, bounded event. Lease policy runs before
 * any event is sent. A stop/expiry neutralization effect releases held keys and
 * buttons before this function returns. */
continuity_input_ei_result continuity_input_ei_sink_apply(
    continuity_input_ei_sink *sink, continuity_input_lease *lease,
    const char *peer_id,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE],
    uint64_t sequence, uint64_t now_ms,
    const continuity_input_ei_event *event,
    continuity_input_lease_result *policy_result);

continuity_input_lease_result continuity_input_ei_sink_tick(
    continuity_input_ei_sink *sink, continuity_input_lease *lease,
    uint64_t now_ms);
continuity_input_lease_result continuity_input_ei_sink_stop_peer(
    continuity_input_ei_sink *sink, continuity_input_lease *lease,
    const char *peer_id,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE]);
continuity_input_lease_result continuity_input_ei_sink_revoke_local(
    continuity_input_ei_sink *sink, continuity_input_lease *lease);

#endif
