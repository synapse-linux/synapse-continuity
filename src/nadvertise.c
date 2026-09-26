// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <avahi-client/client.h>
#include <avahi-client/publish.h>
#include <avahi-common/error.h>
#include <avahi-common/simple-watch.h>
#include <avahi-common/timeval.h>

#define NADVERTISE_SERVICE_TYPE "_synapse-continuity._tcp"

/* Which stage of an advertisement failed last, so a broker can report why a
 * peer is not discoverable instead of printing a bare false. */
static char g_adv_reason[64] = "none";

static void adv_reason(const char *reason) {
    snprintf(g_adv_reason, sizeof(g_adv_reason), "%s", reason);
}

static void adv_reason_avahi(AvahiClient *client) {
    int err = client ? avahi_client_errno(client) : 0;
    /* avahi_strerror() yields a human sentence; keep the stable code and a
     * short prefix so the reason stays a machine identifier. */
    const char *text = client ? avahi_strerror(err) : "no-client";
    snprintf(g_adv_reason, sizeof(g_adv_reason), "avahi-err-%d-%.40s", err < 0 ? -err : err, text ? text : "unknown");
}

const char *continuity_native_advertise_last_reason(void) {
    return g_adv_reason;
}
#define NADVERTISE_DEFAULT_WINDOW_SEC 4
#define NADVERTISE_STARTUP_WAIT_MS 2000
#define NADVERTISE_POLL_STEP_MS 100
#define NADVERTISE_MIN_WINDOW_SEC 1
#define NADVERTISE_MAX_WINDOW_SEC 60

typedef struct {
    bool committed;
    bool failed;
} adv_ctx;

static void group_cb(AvahiEntryGroup *g, AvahiEntryGroupState state, void *userdata) {
    (void)g;
    adv_ctx *ctx = (adv_ctx *)userdata;
    if (state == AVAHI_ENTRY_GROUP_ESTABLISHED) ctx->committed = true;
    else if (state == AVAHI_ENTRY_GROUP_FAILURE) ctx->failed = true;
}

static int publish_group(AvahiEntryGroup *group, uint16_t port, const char *identity) {
    /* The TXT record carries the stable Synapse peer identity. A hostname is
     * display data and is never used as identity, so a peer stays the same peer
     * across mDNS name conflicts, renames and reboots. */
    char id_txt[CONTINUITY_PEER_ID_LEN + 8];
    char version_txt[32];
    snprintf(id_txt, sizeof(id_txt), "%s%s", CONTINUITY_TXT_ID, identity);
    snprintf(version_txt, sizeof(version_txt), "%s%u", CONTINUITY_TXT_VERSION, CONTINUITY_IPC_VERSION);
    return avahi_entry_group_add_service(group, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC, 0,
                                         "synapse-continuity", NADVERTISE_SERVICE_TYPE, NULL, NULL, port,
                                         "synapse=1", id_txt, version_txt, NULL);
}

int continuity_native_advertise_window(continuity_native_advertise_report *out, uint16_t port, int seconds) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (port == 0) {
        snprintf(out->reason, sizeof(out->reason), "%s", "no-port");
        return 0;
    }
    if (seconds < NADVERTISE_MIN_WINDOW_SEC || seconds > NADVERTISE_MAX_WINDOW_SEC) seconds = NADVERTISE_DEFAULT_WINDOW_SEC;
    snprintf(out->reason, sizeof(out->reason), "%s", "disabled");

    char identity[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(identity, sizeof(identity)) != 0) {
        snprintf(out->reason, sizeof(out->reason), "%s", "no-identity");
        return 0;
    }

    adv_ctx ctx = {false, false};
    AvahiSimplePoll *sp = avahi_simple_poll_new();
    if (!sp) return 0;
    AvahiClient *client = avahi_client_new(avahi_simple_poll_get(sp), 0, NULL, NULL, NULL);
    if (!client) {
        avahi_simple_poll_free(sp);
        return 0;
    }
    /* The window call is synchronous and frees the group before returning, so
     * the callback context may live on the stack here. */
    AvahiEntryGroup *group = avahi_entry_group_new(client, group_cb, &ctx);
    if (!group) {
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        return 0;
    }
    if (publish_group(group, port, identity) < 0 || avahi_entry_group_commit(group) < 0) {
        snprintf(out->reason, sizeof(out->reason), "%s", "commit-failed");
        avahi_entry_group_free(group);
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        return 0;
    }

    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += seconds;
    for (;;) {
        (void)avahi_simple_poll_iterate(sp, 100);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > deadline.tv_sec) break;
        if (ctx.committed || ctx.failed) break;
    }

    out->committed = ctx.committed;
    out->port = port;
    snprintf(out->reason, sizeof(out->reason), "%s", ctx.committed ? "advertised" : "timeout");

    avahi_entry_group_free(group);
    avahi_client_free(client);
    avahi_simple_poll_free(sp);
    return 0;
}

int continuity_native_advertise_port(continuity_native_advertise_report *out, uint16_t port) {
    return continuity_native_advertise_window(out, port, NADVERTISE_DEFAULT_WINDOW_SEC);
}

int continuity_native_advertise(continuity_native_advertise_report *out) {
    if (!out) return -1;
    return continuity_native_advertise_port(out, 0);
}

int continuity_native_advertise_start(continuity_native_advertise_handle *h, uint16_t port) {
    if (!h) return -1;
    memset(h, 0, sizeof(*h));
    if (port == 0) return -1;

    char identity[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(identity, sizeof(identity)) != 0) { adv_reason("no-identity"); return -1; }

    adv_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) { adv_reason("no-memory"); return -1; }
    AvahiSimplePoll *sp = avahi_simple_poll_new();
    if (!sp) { adv_reason("no-poll"); free(ctx); return -1; }
    AvahiClient *client = avahi_client_new(avahi_simple_poll_get(sp), 0, NULL, NULL, NULL);
    if (!client) {
        adv_reason("no-client");
        avahi_simple_poll_free(sp);
        free(ctx);
        return -1;
    }
    AvahiEntryGroup *group = avahi_entry_group_new(client, group_cb, ctx);
    if (!group) {
        adv_reason("no-group");
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        free(ctx);
        return -1;
    }
    if (publish_group(group, port, identity) < 0) {
        adv_reason_avahi(client);
        avahi_entry_group_free(group);
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        free(ctx);
        return -1;
    }
    if (avahi_entry_group_commit(group) < 0) {
        adv_reason_avahi(client);
        avahi_entry_group_free(group);
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        free(ctx);
        return -1;
    }

    /* The commit resolves asynchronously over the avahi client socket. Give the
     * startup report a bounded, honest chance to observe it, then keep the
     * handle alive so the daemon loop can follow later state changes such as a
     * group failure or an avahi-daemon restart. */
    for (int waited = 0; waited < NADVERTISE_STARTUP_WAIT_MS; waited += NADVERTISE_POLL_STEP_MS) {
        (void)avahi_simple_poll_iterate(sp, NADVERTISE_POLL_STEP_MS);
        if (ctx->committed || ctx->failed) break;
    }

    h->sp = sp;
    h->client = client;
    h->group = group;
    h->ctx = ctx;
    h->committed = ctx->committed;
    if (!ctx->committed) {
        if (ctx->failed) adv_reason("group-failed");
        else adv_reason_avahi(client);
    }
    return 0;
}

int continuity_native_advertise_iterate(continuity_native_advertise_handle *h) {
    if (!h || !h->sp) return -1;
    /* Serve the client connection without ever blocking the daemon loop. The
     * advertisement must observe group failures and an avahi-daemon restart,
     * which only happens while this socket is drained. */
    int rc = avahi_simple_poll_iterate((AvahiSimplePoll *)h->sp, 0);
    if (h->ctx) {
        /* Keep the reported state live: a later group failure or an
         * avahi-daemon restart must be visible to the daemon. */
        adv_ctx *ctx = (adv_ctx *)h->ctx;
        h->committed = ctx->committed && !ctx->failed;
    }
    return rc;
}


void continuity_native_advertise_stop(continuity_native_advertise_handle *h) {
    if (!h) return;
    /* Free in callback-safe order: the group refers to the client, and the
     * callback keeps a pointer to the context until both are gone. */
    if (h->group) avahi_entry_group_free((AvahiEntryGroup *)h->group);
    if (h->client) avahi_client_free((AvahiClient *)h->client);
    if (h->sp) avahi_simple_poll_free((AvahiSimplePoll *)h->sp);
    if (h->ctx) free(h->ctx);
    memset(h, 0, sizeof(*h));
}

int continuity_print_native_advertise(const continuity_native_advertise_report *out, output_format format) {
    if (!out) return -1;
    /* An advertisement that did not commit is a failed command, not a success
     * with a note. */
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
