// SPDX-License-Identifier: MIT
// Unit & negative-security test suite for M13 (SYN-05):
// Optional Synapse ecosystem discovery and consent-gated AI/automation staging.

#define _POSIX_C_SOURCE 200809L
#include "agent_automation_v1.h"
#include "pairing_grants.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void) {
    char tmp_tmpl[] = "/tmp/synapse-m13-agent-XXXXXX";
    char *state_dir = mkdtemp(tmp_tmpl);
    assert(state_dir != NULL);

    /* 1. Optional ecosystem probe works with zero Synapse suite binaries installed */
    assert(setenv("SYNAPSE_CONTINUITY_INTEGRATION_PATH", "/nonexistent-synapse-bin", 1) == 0);
    synapse_agent_integration ints[SYNAPSE_AGENT_MAX_INTEGRATIONS];
    size_t n_int = synapse_agent_probe_integrations(ints);
    assert(n_int == SYNAPSE_AGENT_MAX_INTEGRATIONS);
    for (size_t i = 0U; i < n_int; ++i) {
        assert(ints[i].optional == true);
        assert(ints[i].installed == false);
    }
    unsetenv("SYNAPSE_CONTINUITY_INTEGRATION_PATH");

    const char *peer = "peer-1122334455667788";
    const uint64_t t0 = 1800000000ULL;

    /* 2. Newly paired peer MUST fail closed for ai-agent by default */
    assert(continuity_grants_init_peer_defaults(state_dir, peer, t0) == 0);
    synapse_agent_proposal prop;
    char reason[64] = "";
    assert(synapse_agent_stage_handoff(
        state_dir, peer, "local-coder", "org.synapse.editor",
        "https://synapse-linux.github.io/continuity/", 42, 7,
        "sha256:abc123", "Resume editing", 300, t0, &prop, reason, sizeof(reason)) != 0);
    assert(reason[0] != '\0');

    /* 3. Explicit M04 ai-agent grant allows staging (still awaiting human consent!) */
    assert(continuity_grants_set(state_dir, peer, CONTINUITY_SCOPE_AI_AGENT, true, 600, t0) == 0);

    /* 4. Hostile URIs (clipboard:, file://, shell metachars) must be rejected */
    assert(synapse_agent_stage_handoff(
        state_dir, peer, "local-coder", "org.synapse.editor",
        "clipboard://read-secrets", 0, 0, NULL, NULL, 300, t0, &prop, reason, sizeof(reason)) != 0);
    assert(strcmp(reason, "uri-not-allowlisted") == 0);

    assert(synapse_agent_stage_handoff(
        state_dir, peer, "local-coder", "org.synapse.editor",
        "https://example.org/a;rm-rf", 0, 0, NULL, NULL, 300, t0, &prop, reason, sizeof(reason)) != 0);
    assert(strcmp(reason, "uri-not-allowlisted") == 0);

    /* 5. Valid staging writes 0600 file and stays awaiting-human-consent */
    assert(synapse_agent_stage_handoff(
        state_dir, peer, "local-coder", "org.synapse.editor",
        "synapse://workspace/main.c", 120, 14, "rev-9", "Continue refactor", 300, t0,
        &prop, reason, sizeof(reason)) == 0);
    assert(strcmp(prop.status, "awaiting-human-consent") == 0);
    assert(prop.human_approved == false);

    char store_file[256];
    snprintf(store_file, sizeof(store_file), "%s/agent-staged.json", state_dir);
    struct stat st;
    assert(stat(store_file, &st) == 0);
    assert((st.st_mode & 0777) == 0600);

    /* 6. Human approval succeeds while grant is active */
    synapse_agent_proposal approved;
    assert(synapse_agent_decide(state_dir, prop.id, true, t0 + 10, &approved, reason, sizeof(reason)) == 0);
    assert(approved.human_approved == true);
    assert(strcmp(approved.status, "approved-ready-for-handoff") == 0);

    /* 7. Stage a second proposal, then revoke M04 grant -> approval MUST fail closed */
    synapse_agent_proposal prop2;
    assert(synapse_agent_stage_handoff(
        state_dir, peer, "local-coder", "org.synapse.doc",
        "https://synapse-linux.github.io/docs/", 1, 0, NULL, "Review spec", 300, t0 + 20,
        &prop2, reason, sizeof(reason)) == 0);
    assert(continuity_grants_revoke_all(state_dir, peer, t0 + 30) == 0);
    assert(synapse_agent_decide(state_dir, prop2.id, true, t0 + 35, &approved, reason, sizeof(reason)) != 0);

    /* 8. Human rejection works even after grant revocation */
    synapse_agent_proposal rejected;
    assert(synapse_agent_decide(state_dir, prop2.id, false, t0 + 36, &rejected, reason, sizeof(reason)) == 0);
    assert(rejected.human_approved == false);
    assert(strcmp(rejected.status, "rejected") == 0);

    /* 9. Expired proposal cannot be approved */
    assert(continuity_grants_set(state_dir, peer, CONTINUITY_SCOPE_AI_AGENT, true, 3600, t0 + 40) == 0);
    synapse_agent_proposal prop3;
    assert(synapse_agent_stage_handoff(
        state_dir, peer, "local-coder", "org.synapse.doc",
        "https://synapse-linux.github.io/", 1, 0, NULL, NULL, 60, t0 + 40,
        &prop3, reason, sizeof(reason)) == 0);
    assert(synapse_agent_decide(state_dir, prop3.id, true, t0 + 200, &approved, reason, sizeof(reason)) != 0);
    assert(strcmp(reason, "proposal-expired") == 0);

    /* Cleanup */
    unlink(store_file);
    char grants_file[256];
    snprintf(grants_file, sizeof(grants_file), "%s/capability-grants.json", state_dir);
    unlink(grants_file);
    rmdir(state_dir);

    puts("agent-automation-v1-unit=PASS");
    return 0;
}
