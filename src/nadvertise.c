// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include "continuity_internal.h"

#include <stdio.h>
#include <string.h>

/* Policy stays here: application identity, service type, instance and TXT.
 * The neutral mDNS substrate owns only publication and its resource lifetime. */
#define NADVERTISE_SERVICE_TYPE "_synapse-continuity._tcp"
#define NADVERTISE_DEFAULT_WINDOW_SEC 4
#define NADVERTISE_STARTUP_WAIT_MS 2000U

static char g_adv_reason[SYNAPSE_MDNS_REASON_CAP] = "none";

const char *continuity_native_advertise_last_reason(void) {
    return g_adv_reason;
}

static int native_publication(synapse_mdns_publication *publication, uint16_t port) {
    memset(publication, 0, sizeof(*publication));
    if (!port) { snprintf(g_adv_reason, sizeof(g_adv_reason), "%s", "no-port"); return -1; }
    char identity[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(identity, sizeof(identity)) != 0) {
        snprintf(g_adv_reason, sizeof(g_adv_reason), "%s", "no-identity");
        return -1;
    }
    snprintf(publication->instance, sizeof(publication->instance), "%s", "synapse-continuity");
    snprintf(publication->type, sizeof(publication->type), "%s", NADVERTISE_SERVICE_TYPE);
    publication->port = port;
    publication->txt_count = 3;
    const char *marker = "synapse=1";
    publication->txt[0].length = strlen(marker);
    memcpy(publication->txt[0].bytes, marker, publication->txt[0].length);
    char id_txt[CONTINUITY_PEER_ID_LEN + 8];
    char version_txt[32];
    snprintf(id_txt, sizeof(id_txt), "%s%s", CONTINUITY_TXT_ID, identity);
    snprintf(version_txt, sizeof(version_txt), "%s%u", CONTINUITY_TXT_VERSION, CONTINUITY_IPC_VERSION);
    publication->txt[1].length = strlen(id_txt);
    memcpy(publication->txt[1].bytes, id_txt, publication->txt[1].length);
    publication->txt[2].length = strlen(version_txt);
    memcpy(publication->txt[2].bytes, version_txt, publication->txt[2].length);
    return 0;
}

int continuity_native_advertise_window(continuity_native_advertise_report *out, uint16_t port, int seconds) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    /* Report the requested port even when the publication did not commit. */
    out->port = port;
    synapse_mdns_publication publication;
    if (native_publication(&publication, port) != 0) {
        snprintf(out->reason, sizeof(out->reason), "%.31s", g_adv_reason);
        return 0;
    }
    if (seconds < 1 || seconds > 60) seconds = NADVERTISE_DEFAULT_WINDOW_SEC;
    synapse_mdns_publisher *publisher = NULL;
    char reason[SYNAPSE_MDNS_REASON_CAP];
    int rc = synapse_mdns_publish_start(&publisher, &publication, (unsigned)seconds * 1000U,
                                       false, reason, sizeof(reason));
    if (rc < 0) {
        /* Preserve the CLI probe's legacy reason vocabulary; the generic API
         * keeps the attributable backend reason for other consumers. */
        const char *legacy = strcmp(reason, "no-client") == 0 || strcmp(reason, "no-poll") == 0 ||
                             strcmp(reason, "no-group") == 0 ? "disabled" : "commit-failed";
        snprintf(out->reason, sizeof(out->reason), "%s", legacy);
        return 0;
    }
    (void)synapse_mdns_publish_state(publisher, &out->committed, NULL, reason, sizeof(reason));
    snprintf(out->reason, sizeof(out->reason), "%s", out->committed ? "advertised" : "timeout");
    synapse_mdns_publish_stop(&publisher);
    return 0;
}

int continuity_native_advertise_port(continuity_native_advertise_report *out, uint16_t port) {
    return continuity_native_advertise_window(out, port, NADVERTISE_DEFAULT_WINDOW_SEC);
}

int continuity_native_advertise(continuity_native_advertise_report *out) {
    return continuity_native_advertise_port(out, 0);
}

int continuity_native_advertise_start(continuity_native_advertise_handle *h, uint16_t port) {
    if (!h) return -1;
    memset(h, 0, sizeof(*h));
    snprintf(g_adv_reason, sizeof(g_adv_reason), "%s", "none");
    synapse_mdns_publication publication;
    if (native_publication(&publication, port) != 0) return -1;
    char reason[SYNAPSE_MDNS_REASON_CAP];
    int rc = synapse_mdns_publish_start(&h->publisher, &publication, NADVERTISE_STARTUP_WAIT_MS,
                                       true, reason, sizeof(reason));
    if (rc < 0) {
        snprintf(g_adv_reason, sizeof(g_adv_reason), "%s", reason);
        return -1;
    }
    (void)synapse_mdns_publish_state(h->publisher, &h->committed, NULL, reason, sizeof(reason));
    if (!h->committed) snprintf(g_adv_reason, sizeof(g_adv_reason), "%s", reason);
    return 0;
}

int continuity_native_advertise_iterate(continuity_native_advertise_handle *h) {
    if (!h || !h->publisher) return -1;
    int rc = synapse_mdns_publish_iterate(h->publisher);
    char reason[SYNAPSE_MDNS_REASON_CAP];
    (void)synapse_mdns_publish_state(h->publisher, &h->committed, NULL, reason, sizeof(reason));
    return rc;
}

bool continuity_native_advertise_handle_state(const continuity_native_advertise_handle *h,
                                             bool *committed_out, uint32_t *attempts_out,
                                             char *reason, size_t reason_cap) {
    return h && synapse_mdns_publish_state(h->publisher, committed_out, attempts_out, reason, reason_cap);
}

void continuity_native_advertise_stop(continuity_native_advertise_handle *h) {
    if (!h) return;
    synapse_mdns_publish_stop(&h->publisher);
    memset(h, 0, sizeof(*h));
}

int continuity_print_native_advertise(const continuity_native_advertise_report *out, output_format format) {
    if (!out) return -1;
    int rc = out->committed ? 0 : 1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.advertise/v1\",\"committed\":%s,\"port\":%u,\"reason\":\"%s\"}\n",
               out->committed ? "true" : "false", (unsigned)out->port, out->reason);
        return rc;
    }
    printf("advertise: %s port=%u (%s)\n", out->committed ? "committed" : "not committed", (unsigned)out->port,
           out->reason);
    return rc;
}
