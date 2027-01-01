// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_CAPABILITY_REGISTRY_H
#define SYNAPSE_CONTINUITY_CAPABILITY_REGISTRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CONTINUITY_REGISTRY_SCHEMA "synapse.continuity.capabilities/v2"
#define CONTINUITY_REGISTRY_COUNT 24U

typedef struct {
    const char *platform_id;          /* "linux-synapse", "linux-other", "windows", "macos" */
    bool has_crypto_identity;
    size_t trusted_peer_count;
    bool clipboard_ready;
    bool input_ready;
    bool media_ready;
    bool touch_display_configured;
    bool ring_armed;
    bool input_session_active;
    bool touch_lease_active;
    bool clipboard_sync_active;
    const char *selected_peer_id;     /* optional --peer <id> */
    bool selected_peer_trusted;
    const char *selected_peer_os;     /* optional from peerStatus ("Linux", "Windows", "Darwin") */
} continuity_capability_probe;

typedef struct {
    const char *id;                   /* Stable CONT-01..CONT-19, SYN-01..SYN-05 */
    const char *slug;
    const char *contract;
    bool implemented;
    bool compiled;
    bool locally_available;
    const char *remote_supported;     /* "supported", "unsupported", "unknown" */
    bool user_authorized;
    bool session_active;
    const char *test_qualified;       /* "automated-tests-passed", "build-verified", "none", "deferred" */
    bool release_qualified;
    bool temporarily_unavailable;
    const char *unavailable_reason;   /* "none" when ready, explicit machine reason otherwise */
} continuity_capability_entry;

/* Evaluate all 24 canonical capabilities dynamically from runtime probe observations. */
size_t continuity_capability_registry_evaluate(
    const continuity_capability_probe *probe,
    continuity_capability_entry out_entries[CONTINUITY_REGISTRY_COUNT]);

/* Serialize evaluated registry to versioned JSON (synapse.continuity.capabilities/v2). */
int continuity_capability_registry_write_json(
    FILE *out,
    const continuity_capability_probe *probe,
    const continuity_capability_entry entries[CONTINUITY_REGISTRY_COUNT],
    size_t count);

/* Serialize evaluated registry to deterministic en_US human text. */
int continuity_capability_registry_write_text(
    FILE *out,
    const continuity_capability_probe *probe,
    const continuity_capability_entry entries[CONTINUITY_REGISTRY_COUNT],
    size_t count);

#ifdef __cplusplus
}
#endif

#endif
