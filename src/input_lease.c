// SPDX-License-Identifier: MIT
#include "input_lease.h"

#include <string.h>

static bool valid_peer_id(const char *peer_id) {
    if (!peer_id) return false;
    size_t length = 0;
    while (length < CONTINUITY_INPUT_PEER_ID_CAP && peer_id[length] != '\0') length++;
    if (length == 0 || length >= CONTINUITY_INPUT_PEER_ID_CAP) return false;
    for (size_t i = 0; i < length; i++) {
        unsigned char ch = (unsigned char)peer_id[i];
        /* Peer IDs are opaque protocol tokens, not translated display names. */
        if (ch < 0x21U || ch > 0x7eU) return false;
    }
    return true;
}

static bool valid_session_id(const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE]) {
    if (!session_id) return false;
    uint8_t aggregate = 0;
    for (size_t i = 0; i < CONTINUITY_INPUT_SESSION_ID_SIZE; i++) aggregate |= session_id[i];
    return aggregate != 0;
}

static void effect_init(continuity_input_lease_effect *effect) {
    if (effect) effect->clear_input = false;
}

static void clear_lease(continuity_input_lease *lease, continuity_input_lease_effect *effect) {
    bool was_active = lease->active;
    memset(lease, 0, sizeof(*lease));
    effect->clear_input = was_active;
}

void continuity_input_lease_init(continuity_input_lease *lease) {
    if (lease) memset(lease, 0, sizeof(*lease));
}

continuity_input_lease_result continuity_input_lease_start(
    continuity_input_lease *lease, const char *peer_id,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE],
    uint64_t lease_ms, bool local_consent, uint64_t now_ms) {
    if (!lease || !valid_peer_id(peer_id) || !valid_session_id(session_id))
        return CONTINUITY_INPUT_RESULT_ARGUMENT;
    if (lease_ms < CONTINUITY_INPUT_LEASE_MIN_MS || lease_ms > CONTINUITY_INPUT_LEASE_MAX_MS ||
        now_ms > UINT64_MAX - lease_ms)
        return CONTINUITY_INPUT_RESULT_BAD_LEASE;
    if (!local_consent) return CONTINUITY_INPUT_RESULT_CONSENT_REQUIRED;
    if (lease->active) return CONTINUITY_INPUT_RESULT_BUSY;

    memcpy(lease->owner, peer_id, strlen(peer_id) + 1);
    memcpy(lease->session_id, session_id, CONTINUITY_INPUT_SESSION_ID_SIZE);
    lease->lease_deadline_ms = now_ms + lease_ms;
    lease->last_contact_ms = now_ms;
    lease->last_sequence = 0;
    lease->active = true;
    return CONTINUITY_INPUT_RESULT_OK;
}

static continuity_input_lease_result expire_if_needed(
    continuity_input_lease *lease, uint64_t now_ms,
    continuity_input_lease_effect *effect) {
    if (now_ms < lease->last_contact_ms) {
        clear_lease(lease, effect);
        return CONTINUITY_INPUT_RESULT_CLOCK_REGRESSION;
    }
    if (now_ms >= lease->lease_deadline_ms) {
        clear_lease(lease, effect);
        return CONTINUITY_INPUT_RESULT_EXPIRED;
    }
    if (now_ms - lease->last_contact_ms >= CONTINUITY_INPUT_HEARTBEAT_TIMEOUT_MS) {
        clear_lease(lease, effect);
        return CONTINUITY_INPUT_RESULT_HEARTBEAT_TIMEOUT;
    }
    return CONTINUITY_INPUT_RESULT_OK;
}

continuity_input_lease_result continuity_input_lease_accept_frame(
    continuity_input_lease *lease, const char *peer_id,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE],
    uint64_t sequence, uint64_t now_ms, continuity_input_lease_effect *effect) {
    if (!lease || !effect || !valid_peer_id(peer_id) || !valid_session_id(session_id) || sequence == 0)
        return CONTINUITY_INPUT_RESULT_ARGUMENT;
    effect_init(effect);
    if (!lease->active) return CONTINUITY_INPUT_RESULT_NO_ACTIVE_SESSION;
    if (strcmp(lease->owner, peer_id) != 0) return CONTINUITY_INPUT_RESULT_WRONG_PEER;
    if (memcmp(lease->session_id, session_id, CONTINUITY_INPUT_SESSION_ID_SIZE) != 0)
        return CONTINUITY_INPUT_RESULT_WRONG_SESSION;

    continuity_input_lease_result result = expire_if_needed(lease, now_ms, effect);
    if (result != CONTINUITY_INPUT_RESULT_OK) return result;
    if (sequence <= lease->last_sequence) return CONTINUITY_INPUT_RESULT_STALE_SEQUENCE;

    lease->last_sequence = sequence;
    lease->last_contact_ms = now_ms;
    return CONTINUITY_INPUT_RESULT_OK;
}

continuity_input_lease_result continuity_input_lease_stop_peer(
    continuity_input_lease *lease, const char *peer_id,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE],
    continuity_input_lease_effect *effect) {
    if (!lease || !effect || !valid_peer_id(peer_id) || !valid_session_id(session_id))
        return CONTINUITY_INPUT_RESULT_ARGUMENT;
    effect_init(effect);
    if (!lease->active) return CONTINUITY_INPUT_RESULT_NO_ACTIVE_SESSION;
    if (strcmp(lease->owner, peer_id) != 0) return CONTINUITY_INPUT_RESULT_WRONG_PEER;
    if (memcmp(lease->session_id, session_id, CONTINUITY_INPUT_SESSION_ID_SIZE) != 0)
        return CONTINUITY_INPUT_RESULT_WRONG_SESSION;
    clear_lease(lease, effect);
    return CONTINUITY_INPUT_RESULT_OK;
}

continuity_input_lease_result continuity_input_lease_revoke_local(
    continuity_input_lease *lease, continuity_input_lease_effect *effect) {
    if (!lease || !effect) return CONTINUITY_INPUT_RESULT_ARGUMENT;
    effect_init(effect);
    if (!lease->active) return CONTINUITY_INPUT_RESULT_NO_ACTIVE_SESSION;
    clear_lease(lease, effect);
    return CONTINUITY_INPUT_RESULT_OK;
}

continuity_input_lease_result continuity_input_lease_tick(
    continuity_input_lease *lease, uint64_t now_ms,
    continuity_input_lease_effect *effect) {
    if (!lease || !effect) return CONTINUITY_INPUT_RESULT_ARGUMENT;
    effect_init(effect);
    if (!lease->active) return CONTINUITY_INPUT_RESULT_NO_ACTIVE_SESSION;
    return expire_if_needed(lease, now_ms, effect);
}
