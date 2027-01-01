// SPDX-License-Identifier: MIT
// M13 (SYN-05): Optional First-Party Synapse Ecosystem Discovery and
// Consent-Gated Local AI / Automation Continuity Staging API.
//
// Security invariants:
//   - Zero mandatory dependency on the rest of the Synapse suite (suiteRequired: false).
//   - Fail-closed M04 `ai-agent` capability grant check on BOTH staging and approval.
//   - Staging NEVER transmits over the network or executes local commands automatically.
//   - Clipboard payloads are NEVER exposed to agents (clipboardReadable: false).
#ifndef SYNAPSE_CONTINUITY_AGENT_AUTOMATION_V1_H
#define SYNAPSE_CONTINUITY_AGENT_AUTOMATION_V1_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SYNAPSE_AGENT_INTEGRATIONS_SCHEMA_V1 "synapse.continuity.agent-integrations/v1"
#define SYNAPSE_AGENT_STAGED_SCHEMA_V1       "synapse.continuity.agent-staged/v1"
#define SYNAPSE_AGENT_MAX_INTEGRATIONS       6U
#define SYNAPSE_AGENT_MAX_STAGED             32U

typedef struct {
    const char *id;
    const char *app_id;
    const char *binary;
    const char *contract;
    bool installed;
    bool optional;
} synapse_agent_integration;

typedef struct {
    char id[40];
    char peer_id[64];
    char agent_id[64];
    char app_id[96];
    char uri[512];
    char revision[96];
    char summary[164];
    int64_t line;
    int64_t column;
    uint64_t created_at;
    uint64_t expires_at;
    char status[36]; /* awaiting-human-consent | approved-ready-for-handoff | rejected | expired */
    bool human_approved;
} synapse_agent_proposal;

typedef struct {
    synapse_agent_proposal items[SYNAPSE_AGENT_MAX_STAGED];
    size_t count;
    uint64_t seq;
} synapse_agent_store;

/* 1. Optional first-party Synapse ecosystem discovery (read-only, never required). */
size_t synapse_agent_probe_integrations(synapse_agent_integration out[SYNAPSE_AGENT_MAX_INTEGRATIONS]);
int synapse_agent_integrations_write_json(FILE *out,
                                          const synapse_agent_integration items[SYNAPSE_AGENT_MAX_INTEGRATIONS],
                                          size_t count);
int synapse_agent_integrations_write_text(FILE *out,
                                          const synapse_agent_integration items[SYNAPSE_AGENT_MAX_INTEGRATIONS],
                                          size_t count);

/* 2. Consent-gated AI/automation proposal store (<state_dir>/agent-staged.json, mode 0600). */
int synapse_agent_store_load(const char *state_dir, synapse_agent_store *out);
int synapse_agent_store_save(const char *state_dir, const synapse_agent_store *store);

/* Stage a handoff proposal for explicit human approval. Fails closed unless peer has an
 * active M04 `ai-agent` grant and all fields pass strict allowlist validation. */
int synapse_agent_stage_handoff(const char *state_dir,
                                const char *peer_id,
                                const char *agent_id,
                                const char *app_id,
                                const char *uri,
                                int64_t line,
                                int64_t column,
                                const char *revision,
                                const char *summary,
                                uint64_t ttl_seconds,
                                uint64_t now_epoch,
                                synapse_agent_proposal *out_proposal,
                                char *reason_out,
                                size_t reason_cap);

/* Explicit human operator approval or rejection of a staged proposal.
 * Approval re-checks the M04 `ai-agent` grant so post-staging revocation still wins. */
int synapse_agent_decide(const char *state_dir,
                         const char *proposal_id,
                         bool approve,
                         uint64_t now_epoch,
                         synapse_agent_proposal *out_proposal,
                         char *reason_out,
                         size_t reason_cap);

/* Serialize proposal list or single proposal as JSON or deterministic en_US text. */
int synapse_agent_list_write_json(FILE *out, const synapse_agent_store *store, uint64_t now_epoch);
int synapse_agent_list_write_text(FILE *out, const synapse_agent_store *store, uint64_t now_epoch);
int synapse_agent_proposal_write_json(FILE *out, const synapse_agent_proposal *p, uint64_t now_epoch);

#ifdef __cplusplus
}
#endif

#endif /* SYNAPSE_CONTINUITY_AGENT_AUTOMATION_V1_H */
