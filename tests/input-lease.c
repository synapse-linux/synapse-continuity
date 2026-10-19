// SPDX-License-Identifier: MIT
#include "input_lease.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

static void check_cleared(const continuity_input_lease *lease) {
    CHECK(!lease->active);
    CHECK(lease->owner[0] == '\0');
    CHECK(lease->lease_deadline_ms == 0);
    CHECK(lease->last_contact_ms == 0);
    CHECK(lease->last_sequence == 0);
    static const uint8_t zero[CONTINUITY_INPUT_SESSION_ID_SIZE] = {0};
    CHECK(memcmp(lease->session_id, zero, sizeof(zero)) == 0);
}

int main(void) {
    continuity_input_lease lease;
    continuity_input_lease_effect effect;
    continuity_input_lease_init(&lease);
    uint8_t session_a[CONTINUITY_INPUT_SESSION_ID_SIZE] = {1};
    uint8_t session_b[CONTINUITY_INPUT_SESSION_ID_SIZE] = {2};
    uint8_t empty_session[CONTINUITY_INPUT_SESSION_ID_SIZE] = {0};
    char oversized_peer[CONTINUITY_INPUT_PEER_ID_CAP + 1];
    memset(oversized_peer, 'x', sizeof(oversized_peer));
    oversized_peer[CONTINUITY_INPUT_PEER_ID_CAP] = '\0';

    CHECK(continuity_input_lease_start(&lease, "peer-a", session_a, 60000, false, 1000) ==
          CONTINUITY_INPUT_RESULT_CONSENT_REQUIRED);
    check_cleared(&lease);
    CHECK(continuity_input_lease_start(&lease, "peer-a", session_a,
          CONTINUITY_INPUT_LEASE_MIN_MS - 1, true, 1000) == CONTINUITY_INPUT_RESULT_BAD_LEASE);
    CHECK(continuity_input_lease_start(&lease, "peer-a", session_a,
          CONTINUITY_INPUT_LEASE_MAX_MS + 1, true, 1000) == CONTINUITY_INPUT_RESULT_BAD_LEASE);
    CHECK(continuity_input_lease_start(&lease, "peer-a", empty_session, 60000, true, 1000) ==
          CONTINUITY_INPUT_RESULT_ARGUMENT);
    CHECK(continuity_input_lease_start(&lease, oversized_peer, session_a, 60000, true, 1000) ==
          CONTINUITY_INPUT_RESULT_ARGUMENT);
    CHECK(continuity_input_lease_start(&lease, "peer\nname", session_a, 60000, true, 1000) ==
          CONTINUITY_INPUT_RESULT_ARGUMENT);
    CHECK(continuity_input_lease_start(&lease, "", session_a, 60000, true, 1000) ==
          CONTINUITY_INPUT_RESULT_ARGUMENT);
    CHECK(continuity_input_lease_start(&lease, "peer-a", session_a, UINT64_MAX, true, 1000) ==
          CONTINUITY_INPUT_RESULT_BAD_LEASE);
    CHECK(continuity_input_lease_start(&lease, "peer-a", session_a,
          CONTINUITY_INPUT_LEASE_MIN_MS, true, UINT64_MAX - 500) ==
          CONTINUITY_INPUT_RESULT_BAD_LEASE);
    CHECK(continuity_input_lease_start(&lease, "peer-a", session_b,
          CONTINUITY_INPUT_LEASE_MAX_MS, true, 0) == CONTINUITY_INPUT_RESULT_OK);
    CHECK(continuity_input_lease_revoke_local(&lease, &effect) == CONTINUITY_INPUT_RESULT_OK);
    CHECK(effect.clear_input);
    check_cleared(&lease);

    CHECK(continuity_input_lease_start(&lease, "peer-a", session_a, 60000, true, 1000) ==
          CONTINUITY_INPUT_RESULT_OK);
    CHECK(lease.active);
    CHECK(strcmp(lease.owner, "peer-a") == 0);
    CHECK(lease.lease_deadline_ms == 61000);
    CHECK(lease.last_contact_ms == 1000);
    CHECK(lease.last_sequence == 0);

    CHECK(continuity_input_lease_start(&lease, "peer-b", session_b, 60000, true, 1100) ==
          CONTINUITY_INPUT_RESULT_BUSY);
    effect.clear_input = true;
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-a", session_a, 1, 1200, NULL) ==
          CONTINUITY_INPUT_RESULT_ARGUMENT);
    CHECK(lease.active && strcmp(lease.owner, "peer-a") == 0);
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-b", session_a, 1, 1200, &effect) ==
          CONTINUITY_INPUT_RESULT_WRONG_PEER);
    CHECK(!effect.clear_input && strcmp(lease.owner, "peer-a") == 0);
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-a", session_b, 1, 1200, &effect) ==
          CONTINUITY_INPUT_RESULT_WRONG_SESSION);
    CHECK(!effect.clear_input && strcmp(lease.owner, "peer-a") == 0);
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-a", session_a, 0, 1200, &effect) ==
          CONTINUITY_INPUT_RESULT_ARGUMENT);
    CHECK(!effect.clear_input);
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-a", session_a, 1, 1200, &effect) ==
          CONTINUITY_INPUT_RESULT_OK);
    CHECK(!effect.clear_input && lease.last_sequence == 1 && lease.last_contact_ms == 1200);
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-a", session_a, 1, 1300, &effect) ==
          CONTINUITY_INPUT_RESULT_STALE_SEQUENCE);
    CHECK(!effect.clear_input && lease.last_contact_ms == 1200);
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-a", session_a, 2, 2500, &effect) ==
          CONTINUITY_INPUT_RESULT_OK);
    CHECK(!effect.clear_input && lease.last_sequence == 2 && lease.last_contact_ms == 2500);
    CHECK(continuity_input_lease_tick(&lease, 4499, &effect) == CONTINUITY_INPUT_RESULT_OK);
    CHECK(!effect.clear_input && lease.active);
    CHECK(continuity_input_lease_tick(&lease, 4500, &effect) ==
          CONTINUITY_INPUT_RESULT_HEARTBEAT_TIMEOUT);
    CHECK(effect.clear_input);
    check_cleared(&lease);

    CHECK(continuity_input_lease_start(&lease, "peer-a", session_a, 60000, true, 5000) ==
          CONTINUITY_INPUT_RESULT_OK);
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-a", session_a, 1, 4999, &effect) ==
          CONTINUITY_INPUT_RESULT_CLOCK_REGRESSION);
    CHECK(effect.clear_input);
    check_cleared(&lease);

    CHECK(continuity_input_lease_start(&lease, "peer-a", session_a,
          CONTINUITY_INPUT_LEASE_MIN_MS, true, 100) == CONTINUITY_INPUT_RESULT_OK);
    CHECK(continuity_input_lease_accept_frame(&lease, "peer-a", session_a, 1, 500, &effect) ==
          CONTINUITY_INPUT_RESULT_OK);
    CHECK(continuity_input_lease_tick(&lease, 1099, &effect) == CONTINUITY_INPUT_RESULT_OK);
    CHECK(continuity_input_lease_tick(&lease, 1100, &effect) == CONTINUITY_INPUT_RESULT_EXPIRED);
    CHECK(effect.clear_input);
    check_cleared(&lease);

    CHECK(continuity_input_lease_start(&lease, "peer-a", session_a, 60000, true, 10000) ==
          CONTINUITY_INPUT_RESULT_OK);
    CHECK(continuity_input_lease_stop_peer(&lease, "peer-b", session_a, &effect) ==
          CONTINUITY_INPUT_RESULT_WRONG_PEER);
    CHECK(!effect.clear_input && lease.active);
    CHECK(continuity_input_lease_stop_peer(&lease, "peer-a", session_b, &effect) ==
          CONTINUITY_INPUT_RESULT_WRONG_SESSION);
    CHECK(!effect.clear_input && lease.active);
    CHECK(continuity_input_lease_stop_peer(&lease, "peer-a", session_a, &effect) ==
          CONTINUITY_INPUT_RESULT_OK);
    CHECK(effect.clear_input);
    check_cleared(&lease);

    CHECK(continuity_input_lease_start(&lease, "peer-b", session_b, 60000, true, 20000) ==
          CONTINUITY_INPUT_RESULT_OK);
    CHECK(continuity_input_lease_revoke_local(&lease, &effect) == CONTINUITY_INPUT_RESULT_OK);
    CHECK(effect.clear_input);
    check_cleared(&lease);
    CHECK(continuity_input_lease_revoke_local(&lease, &effect) ==
          CONTINUITY_INPUT_RESULT_NO_ACTIVE_SESSION);
    CHECK(!effect.clear_input);

    if (failures != 0) {
        fprintf(stderr, "input lease tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("input lease tests: PASS");
    return 0;
}
