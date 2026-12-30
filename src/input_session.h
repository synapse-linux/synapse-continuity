// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_INPUT_SESSION_H
#define SYNAPSE_CONTINUITY_INPUT_SESSION_H

#include "input_capture_ei.h"
#include "input_ei.h"
#include "input_lease.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct continuity_input_session continuity_input_session;
typedef struct continuity_input_source continuity_input_source;

typedef enum {
    CONTINUITY_INPUT_SESSION_OK = 0,
    CONTINUITY_INPUT_SESSION_STOPPED,
    CONTINUITY_INPUT_SESSION_ARGUMENT,
    CONTINUITY_INPUT_SESSION_CONSENT_REQUIRED,
    CONTINUITY_INPUT_SESSION_NOT_READY,
    CONTINUITY_INPUT_SESSION_BUSY,
    CONTINUITY_INPUT_SESSION_BAD_LEASE,
    CONTINUITY_INPUT_SESSION_IO,
    CONTINUITY_INPUT_SESSION_PROTOCOL,
    CONTINUITY_INPUT_SESSION_POLICY,
    CONTINUITY_INPUT_SESSION_EXPIRED,
    CONTINUITY_INPUT_SESSION_BACKEND
} continuity_input_session_result;

/* Open a source side after InputCapture is active and local user consent was
 * obtained. The selected peer ID must match the untrusted ID from the native
 * handshake; this is correlation only, not authentication. Generates a fresh
 * nonzero session tag and sends OPEN; the caller must wait for READY before
 * forwarding capture events. fd is borrowed. */
continuity_input_source *continuity_input_source_open(
    int fd, const char *selected_peer_id, const char *declared_peer_id,
    uint32_t lease_ms, bool capture_ready, bool local_consent,
    continuity_input_session_result *result);
continuity_input_session_result continuity_input_source_wait_ready(
    continuity_input_source *source);
continuity_input_session_result continuity_input_source_send_capture(
    continuity_input_source *source, const continuity_input_capture_event *event);
continuity_input_session_result continuity_input_source_send_heartbeat(
    continuity_input_source *source);
continuity_input_session_result continuity_input_source_stop(
    continuity_input_source *source);
int continuity_input_source_network_fd(const continuity_input_source *source);
void continuity_input_source_free(continuity_input_source *source);

/* Accept one already-connected TCP stream. The caller must arm input reception
 * locally and obtain portal consent before calling; a network OPEN never
 * triggers a portal request. The caller passes the locally selected peer and
 * the untrusted peer ID declared by the native transport handshake; equality
 * is correlation only, not authentication. The negotiated duration must
 * exactly match the locally approved duration. The fd and sink remain owned
 * by the caller. */
continuity_input_session *continuity_input_session_accept(
    int fd, continuity_input_ei_sink *sink, const char *selected_peer_id,
    const char *declared_peer_id, uint32_t locally_approved_lease_ms,
    bool local_consent, continuity_input_session_result *result);

/* Process one heartbeat, input, or stop record. The session uses
 * CLOCK_MONOTONIC for lease policy; frame I/O uses one absolute bounded
 * deadline. Any malformed frame, replay, wrong session, disconnect, expiry, or
 * backend failure ends the session and neutralizes held input. */
continuity_input_session_result continuity_input_session_receive(
    continuity_input_session *session);
continuity_input_session_result continuity_input_session_tick(
    continuity_input_session *session);
continuity_input_session_result continuity_input_session_dispatch_eis(
    continuity_input_session *session);

int continuity_input_session_network_fd(const continuity_input_session *session);
int continuity_input_session_eis_fd(const continuity_input_session *session);
uint32_t continuity_input_session_lease_ms(const continuity_input_session *session);

/* Neutralizes any active session. Does not close the borrowed network fd or
 * free the borrowed EIS sink. */
void continuity_input_session_free(continuity_input_session *session);

#endif
