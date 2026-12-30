// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_session.h"
#include "input_wire.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct continuity_input_session {
    int fd;
    continuity_input_ei_sink *sink;
    continuity_input_lease lease;
    char peer_id[CONTINUITY_INPUT_PEER_ID_CAP];
    uint32_t lease_ms;
    bool active;
};

struct continuity_input_source {
    int fd;
    uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE];
    uint32_t lease_ms;
    uint32_t next_sequence;
    uint64_t ready_deadline_ms;
    uint64_t lease_deadline_ms;
    bool ready;
    bool active;
};

static bool monotonic_ms(uint64_t *out) {
    if (!out) return false;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec < 0) return false;
    *out = (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
    return *out != 0;
}

static bool deadline_after(uint64_t duration_ms, uint64_t *deadline_out) {
    uint64_t now = 0;
    if (!deadline_out || !monotonic_ms(&now) || now > UINT64_MAX - duration_ms) return false;
    *deadline_out = now + duration_ms;
    return true;
}

static continuity_input_session_result source_send_record(
    continuity_input_source *source, continuity_input_wire_message *message) {
    if (!source || !message) return CONTINUITY_INPUT_SESSION_ARGUMENT;
    if (!source->active) return CONTINUITY_INPUT_SESSION_STOPPED;
    if (!source->ready) return CONTINUITY_INPUT_SESSION_NOT_READY;
    if (message->sequence != source->next_sequence)
        return CONTINUITY_INPUT_SESSION_PROTOCOL;
    if (message->sequence == UINT32_MAX && message->type != CONTINUITY_INPUT_WIRE_STOP) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_PROTOCOL;
    }

    uint64_t now = 0;
    if (!monotonic_ms(&now)) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_BACKEND;
    }
    if (now >= source->lease_deadline_ms) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_EXPIRED;
    }
    uint64_t remaining = source->lease_deadline_ms - now;
    uint64_t timeout = remaining < CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS
        ? remaining : CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS;
    uint64_t deadline = 0;
    if (!deadline_after(timeout, &deadline)) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_IO;
    }
    if (continuity_input_wire_send_until(source->fd, message, deadline) != 0) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_IO;
    }
    if (message->type == CONTINUITY_INPUT_WIRE_STOP) {
        source->active = false;
    } else {
        source->next_sequence++;
    }
    return CONTINUITY_INPUT_SESSION_OK;
}

continuity_input_source *continuity_input_source_open(
    int fd, const char *selected_peer_id, const char *declared_peer_id,
    uint32_t lease_ms, bool capture_ready, bool local_consent,
    continuity_input_session_result *result_out) {
    if (result_out) *result_out = CONTINUITY_INPUT_SESSION_ARGUMENT;
    if (fd < 0 || !selected_peer_id || !declared_peer_id) return NULL;
    size_t selected_length = strnlen(selected_peer_id, CONTINUITY_INPUT_PEER_ID_CAP);
    size_t declared_length = strnlen(declared_peer_id, CONTINUITY_INPUT_PEER_ID_CAP);
    if (selected_length == 0 || selected_length >= CONTINUITY_INPUT_PEER_ID_CAP ||
        declared_length == 0 || declared_length >= CONTINUITY_INPUT_PEER_ID_CAP) return NULL;
    if (strcmp(selected_peer_id, declared_peer_id) != 0) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_PROTOCOL;
        return NULL;
    }
    if (lease_ms < CONTINUITY_INPUT_LEASE_MIN_MS ||
        lease_ms > CONTINUITY_INPUT_LEASE_MAX_MS) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_BAD_LEASE;
        return NULL;
    }
    if (!local_consent) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_CONSENT_REQUIRED;
        return NULL;
    }
    if (!capture_ready) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_NOT_READY;
        return NULL;
    }

    continuity_input_source *source = calloc(1, sizeof(*source));
    if (!source) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }
    source->fd = fd;
    source->lease_ms = lease_ms;
    source->next_sequence = 2U;
    if (continuity_input_wire_session_id_generate(source->session_id) != 0) {
        free(source);
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }

    uint64_t deadline = 0;
    if (!deadline_after(CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS, &deadline)) {
        free(source);
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }
    continuity_input_wire_message open = {0};
    open.type = CONTINUITY_INPUT_WIRE_OPEN;
    memcpy(open.session_id, source->session_id, sizeof(open.session_id));
    open.sequence = 1U;
    open.lease_ms = lease_ms;
    if (continuity_input_wire_send_until(fd, &open, deadline) != 0) {
        free(source);
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }
    uint64_t sent_at = 0;
    if (!monotonic_ms(&sent_at) ||
        sent_at > UINT64_MAX - (uint64_t)lease_ms ||
        sent_at > UINT64_MAX - CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS) {
        free(source);
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }
    source->lease_deadline_ms = sent_at + lease_ms;
    source->ready_deadline_ms = sent_at + CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS;
    source->active = true;
    if (result_out) *result_out = CONTINUITY_INPUT_SESSION_OK;
    return source;
}

continuity_input_session_result continuity_input_source_wait_ready(
    continuity_input_source *source) {
    if (!source) return CONTINUITY_INPUT_SESSION_ARGUMENT;
    if (!source->active) return CONTINUITY_INPUT_SESSION_STOPPED;
    if (source->ready) return CONTINUITY_INPUT_SESSION_OK;
    continuity_input_wire_message ready = {0};
    if (continuity_input_wire_receive_until(source->fd, &ready,
                                           source->ready_deadline_ms) != 0) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_IO;
    }
    if (ready.type != CONTINUITY_INPUT_WIRE_READY || ready.sequence != 1U ||
        memcmp(ready.session_id, source->session_id, sizeof(source->session_id)) != 0) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_PROTOCOL;
    }
    if (ready.lease_ms != source->lease_ms) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_BAD_LEASE;
    }
    source->ready = true;
    return CONTINUITY_INPUT_SESSION_OK;
}

continuity_input_session_result continuity_input_source_send_capture(
    continuity_input_source *source, const continuity_input_capture_event *event) {
    if (!source || !event) return CONTINUITY_INPUT_SESSION_ARGUMENT;
    if (!source->active) return CONTINUITY_INPUT_SESSION_STOPPED;
    if (!source->ready) return CONTINUITY_INPUT_SESSION_NOT_READY;
    continuity_input_wire_message message = {0};
    int mapped = continuity_input_wire_from_capture(event, source->session_id,
                                                    source->next_sequence, &message);
    if (mapped == 1) return CONTINUITY_INPUT_SESSION_OK;
    if (mapped != 0) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_PROTOCOL;
    }
    return source_send_record(source, &message);
}

continuity_input_session_result continuity_input_source_send_heartbeat(
    continuity_input_source *source) {
    if (!source) return CONTINUITY_INPUT_SESSION_ARGUMENT;
    if (!source->active) return CONTINUITY_INPUT_SESSION_STOPPED;
    if (!source->ready) return CONTINUITY_INPUT_SESSION_NOT_READY;
    continuity_input_wire_message heartbeat = {0};
    heartbeat.type = CONTINUITY_INPUT_WIRE_HEARTBEAT;
    memcpy(heartbeat.session_id, source->session_id, sizeof(heartbeat.session_id));
    heartbeat.sequence = source->next_sequence;
    return source_send_record(source, &heartbeat);
}

continuity_input_session_result continuity_input_source_stop(
    continuity_input_source *source) {
    if (!source) return CONTINUITY_INPUT_SESSION_ARGUMENT;
    if (!source->active) return CONTINUITY_INPUT_SESSION_STOPPED;
    if (!source->ready) {
        source->active = false;
        return CONTINUITY_INPUT_SESSION_STOPPED;
    }
    continuity_input_wire_message stop = {0};
    stop.type = CONTINUITY_INPUT_WIRE_STOP;
    memcpy(stop.session_id, source->session_id, sizeof(stop.session_id));
    stop.sequence = source->next_sequence;
    return source_send_record(source, &stop);
}

int continuity_input_source_network_fd(const continuity_input_source *source) {
    return source && source->active ? source->fd : -1;
}

void continuity_input_source_free(continuity_input_source *source) {
    if (!source) return;
    if (source->active && source->ready)
        (void)continuity_input_source_stop(source);
    source->active = false;
    free(source);
}

static continuity_input_session_result map_lease_start(
    continuity_input_lease_result result) {
    switch (result) {
    case CONTINUITY_INPUT_RESULT_OK:
        return CONTINUITY_INPUT_SESSION_OK;
    case CONTINUITY_INPUT_RESULT_CONSENT_REQUIRED:
        return CONTINUITY_INPUT_SESSION_CONSENT_REQUIRED;
    case CONTINUITY_INPUT_RESULT_BUSY:
        return CONTINUITY_INPUT_SESSION_BUSY;
    case CONTINUITY_INPUT_RESULT_BAD_LEASE:
        return CONTINUITY_INPUT_SESSION_BAD_LEASE;
    default:
        return CONTINUITY_INPUT_SESSION_ARGUMENT;
    }
}

static continuity_input_session_result abort_session(
    continuity_input_session *session,
    continuity_input_session_result result) {
    if (session && session->active) {
        (void)continuity_input_ei_sink_revoke_local(session->sink, &session->lease);
        session->active = false;
    }
    return result;
}

continuity_input_session *continuity_input_session_accept(
    int fd, continuity_input_ei_sink *sink, const char *selected_peer_id,
    const char *declared_peer_id, uint32_t locally_approved_lease_ms,
    bool local_consent, continuity_input_session_result *result_out) {
    if (result_out) *result_out = CONTINUITY_INPUT_SESSION_ARGUMENT;
    if (fd < 0 || !sink || !selected_peer_id || !declared_peer_id) return NULL;
    size_t peer_length = strnlen(selected_peer_id, CONTINUITY_INPUT_PEER_ID_CAP);
    size_t declared_length = strnlen(declared_peer_id, CONTINUITY_INPUT_PEER_ID_CAP);
    if (peer_length == 0 || peer_length >= CONTINUITY_INPUT_PEER_ID_CAP ||
        declared_length == 0 || declared_length >= CONTINUITY_INPUT_PEER_ID_CAP) return NULL;
    if (strcmp(selected_peer_id, declared_peer_id) != 0) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_PROTOCOL;
        return NULL;
    }
    if (locally_approved_lease_ms < CONTINUITY_INPUT_LEASE_MIN_MS ||
        locally_approved_lease_ms > CONTINUITY_INPUT_LEASE_MAX_MS) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_BAD_LEASE;
        return NULL;
    }
    if (!local_consent) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_CONSENT_REQUIRED;
        return NULL;
    }
    if (!continuity_input_ei_sink_ready(sink)) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_NOT_READY;
        return NULL;
    }

    uint64_t open_deadline = 0;
    if (!deadline_after(CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS, &open_deadline)) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }
    continuity_input_wire_message open = {0};
    if (continuity_input_wire_receive_until(fd, &open, open_deadline) != 0) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }
    if (open.type != CONTINUITY_INPUT_WIRE_OPEN || open.sequence != 1U) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_PROTOCOL;
        return NULL;
    }
    if (open.lease_ms != locally_approved_lease_ms) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_BAD_LEASE;
        return NULL;
    }

    continuity_input_session *session = calloc(1, sizeof(*session));
    if (!session) {
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }
    session->fd = fd;
    session->sink = sink;
    session->lease_ms = locally_approved_lease_ms;
    memcpy(session->peer_id, selected_peer_id, peer_length + 1U);
    continuity_input_lease_init(&session->lease);

    uint64_t now = 0;
    if (!monotonic_ms(&now)) {
        free(session);
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }
    continuity_input_lease_result policy = continuity_input_lease_start(
        &session->lease, session->peer_id, open.session_id, open.lease_ms,
        local_consent, now);
    if (policy != CONTINUITY_INPUT_RESULT_OK) {
        continuity_input_session_result result = map_lease_start(policy);
        free(session);
        if (result_out) *result_out = result;
        return NULL;
    }
    session->active = true;

    continuity_input_lease_effect effect = {0};
    policy = continuity_input_lease_accept_frame(&session->lease, session->peer_id,
                                                 open.session_id, open.sequence,
                                                 now, &effect);
    if (policy != CONTINUITY_INPUT_RESULT_OK || effect.clear_input) {
        continuity_input_session_result result = abort_session(
            session, CONTINUITY_INPUT_SESSION_POLICY);
        free(session);
        if (result_out) *result_out = result;
        return NULL;
    }

    continuity_input_wire_message ready = {0};
    ready.type = CONTINUITY_INPUT_WIRE_READY;
    memcpy(ready.session_id, open.session_id, sizeof(ready.session_id));
    ready.sequence = 1U;
    ready.lease_ms = open.lease_ms;
    uint64_t ready_deadline = 0;
    if (!deadline_after(CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS, &ready_deadline) ||
        continuity_input_wire_send_until(fd, &ready, ready_deadline) != 0) {
        (void)abort_session(session, CONTINUITY_INPUT_SESSION_IO);
        free(session);
        if (result_out) *result_out = CONTINUITY_INPUT_SESSION_IO;
        return NULL;
    }
    if (result_out) *result_out = CONTINUITY_INPUT_SESSION_OK;
    return session;
}

continuity_input_session_result continuity_input_session_tick(
    continuity_input_session *session) {
    if (!session) return CONTINUITY_INPUT_SESSION_ARGUMENT;
    if (!session->active) return CONTINUITY_INPUT_SESSION_STOPPED;
    uint64_t now = 0;
    if (!monotonic_ms(&now))
        return abort_session(session, CONTINUITY_INPUT_SESSION_BACKEND);
    continuity_input_lease_result result = continuity_input_ei_sink_tick(
        session->sink, &session->lease, now);
    if (result == CONTINUITY_INPUT_RESULT_OK) return CONTINUITY_INPUT_SESSION_OK;
    session->active = false; /* sink_tick neutralizes on an expired lease. */
    if (result == CONTINUITY_INPUT_RESULT_EXPIRED ||
        result == CONTINUITY_INPUT_RESULT_HEARTBEAT_TIMEOUT ||
        result == CONTINUITY_INPUT_RESULT_CLOCK_REGRESSION)
        return CONTINUITY_INPUT_SESSION_EXPIRED;
    if (result == CONTINUITY_INPUT_RESULT_NO_ACTIVE_SESSION)
        return CONTINUITY_INPUT_SESSION_STOPPED;
    return CONTINUITY_INPUT_SESSION_POLICY;
}

continuity_input_session_result continuity_input_session_receive(
    continuity_input_session *session) {
    if (!session) return CONTINUITY_INPUT_SESSION_ARGUMENT;
    continuity_input_session_result tick_result = continuity_input_session_tick(session);
    if (tick_result != CONTINUITY_INPUT_SESSION_OK) return tick_result;

    uint64_t now = 0;
    if (!monotonic_ms(&now))
        return abort_session(session, CONTINUITY_INPUT_SESSION_BACKEND);
    if (now >= session->lease.lease_deadline_ms)
        return abort_session(session, CONTINUITY_INPUT_SESSION_EXPIRED);
    uint64_t remaining = session->lease.lease_deadline_ms - now;
    uint64_t timeout = remaining < CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS
        ? remaining : CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS;
    uint64_t deadline = 0;
    if (!deadline_after(timeout, &deadline))
        return abort_session(session, CONTINUITY_INPUT_SESSION_IO);

    continuity_input_wire_message message = {0};
    if (continuity_input_wire_receive_until(session->fd, &message, deadline) != 0) {
        tick_result = continuity_input_session_tick(session);
        if (tick_result == CONTINUITY_INPUT_SESSION_EXPIRED)
            return tick_result;
        return abort_session(session, CONTINUITY_INPUT_SESSION_IO);
    }

    uint64_t received_at = 0;
    if (!monotonic_ms(&received_at))
        return abort_session(session, CONTINUITY_INPUT_SESSION_BACKEND);
    tick_result = continuity_input_ei_sink_tick(session->sink, &session->lease, received_at) ==
                  CONTINUITY_INPUT_RESULT_OK
        ? CONTINUITY_INPUT_SESSION_OK : CONTINUITY_INPUT_SESSION_EXPIRED;
    if (tick_result != CONTINUITY_INPUT_SESSION_OK) {
        session->active = false; /* sink_tick neutralizes on expiry. */
        return tick_result;
    }
    if (memcmp(message.session_id, session->lease.session_id,
               CONTINUITY_INPUT_SESSION_ID_SIZE) != 0)
        return abort_session(session, CONTINUITY_INPUT_SESSION_PROTOCOL);

    if (message.type == CONTINUITY_INPUT_WIRE_EVENT) {
        continuity_input_lease_result policy = CONTINUITY_INPUT_RESULT_ARGUMENT;
        continuity_input_ei_result applied = continuity_input_ei_sink_apply(
            session->sink, &session->lease, session->peer_id, message.session_id,
            message.sequence, received_at, &message.event, &policy);
        if (applied == CONTINUITY_INPUT_EI_OK && policy == CONTINUITY_INPUT_RESULT_OK)
            return CONTINUITY_INPUT_SESSION_OK;
        return abort_session(session, applied == CONTINUITY_INPUT_EI_POLICY_REFUSED
            ? CONTINUITY_INPUT_SESSION_POLICY : CONTINUITY_INPUT_SESSION_BACKEND);
    }

    continuity_input_lease_effect effect = {0};
    continuity_input_lease_result policy = continuity_input_lease_accept_frame(
        &session->lease, session->peer_id, message.session_id, message.sequence,
        received_at, &effect);
    if (policy != CONTINUITY_INPUT_RESULT_OK || effect.clear_input)
        return abort_session(session, CONTINUITY_INPUT_SESSION_POLICY);

    if (message.type == CONTINUITY_INPUT_WIRE_HEARTBEAT)
        return CONTINUITY_INPUT_SESSION_OK;
    if (message.type == CONTINUITY_INPUT_WIRE_STOP) {
        policy = continuity_input_ei_sink_stop_peer(session->sink, &session->lease,
                                                     session->peer_id,
                                                     message.session_id);
        if (policy == CONTINUITY_INPUT_RESULT_OK) {
            session->active = false;
            return CONTINUITY_INPUT_SESSION_STOPPED;
        }
        return abort_session(session, CONTINUITY_INPUT_SESSION_POLICY);
    }
    return abort_session(session, CONTINUITY_INPUT_SESSION_PROTOCOL);
}

continuity_input_session_result continuity_input_session_dispatch_eis(
    continuity_input_session *session) {
    if (!session) return CONTINUITY_INPUT_SESSION_ARGUMENT;
    if (!session->active) return CONTINUITY_INPUT_SESSION_STOPPED;
    continuity_input_ei_result result = continuity_input_ei_sink_dispatch(session->sink);
    if (result == CONTINUITY_INPUT_EI_OK) return CONTINUITY_INPUT_SESSION_OK;
    return abort_session(session, CONTINUITY_INPUT_SESSION_BACKEND);
}

int continuity_input_session_network_fd(const continuity_input_session *session) {
    return session && session->active ? session->fd : -1;
}

int continuity_input_session_eis_fd(const continuity_input_session *session) {
    return session && session->active ? continuity_input_ei_sink_fd(session->sink) : -1;
}

uint32_t continuity_input_session_lease_ms(const continuity_input_session *session) {
    return session ? session->lease_ms : 0;
}

void continuity_input_session_free(continuity_input_session *session) {
    if (!session) return;
    if (session->active)
        (void)continuity_input_ei_sink_revoke_local(session->sink, &session->lease);
    session->active = false;
    free(session);
}
