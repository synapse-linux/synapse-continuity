// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <stdint.h>
#include <string.h>
#include <time.h>

#include <avahi-client/client.h>
#include <avahi-client/publish.h>
#include <avahi-common/error.h>
#include <avahi-common/simple-watch.h>

#define NADVERTISE_SERVICE_TYPE "_synapse-continuity._tcp"
#define NADVERTISE_WINDOW_SEC 4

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

int continuity_native_advertise_port(continuity_native_advertise_report *out, uint16_t port) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->reason, sizeof(out->reason), "%s", "disabled");

    adv_ctx ctx = {false, false};
    AvahiSimplePoll *sp = avahi_simple_poll_new();
    if (!sp) return 0;
    AvahiClient *client = avahi_client_new(avahi_simple_poll_get(sp), 0, NULL, NULL, NULL);
    if (!client) {
        avahi_simple_poll_free(sp);
        return 0;
    }
    AvahiEntryGroup *group = avahi_entry_group_new(client, group_cb, &ctx);
    if (!group) {
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        return 0;
    }
    if (avahi_entry_group_add_service(group, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC, 0,
                                      "synapse-continuity", NADVERTISE_SERVICE_TYPE, NULL, NULL, port,
                                      "synapse=1", NULL) < 0 ||
        avahi_entry_group_commit(group) < 0) {
        avahi_entry_group_free(group);
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        return 0;
    }

    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += NADVERTISE_WINDOW_SEC;
    for (;;) {
        (void)avahi_simple_poll_iterate(sp, 100);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > deadline.tv_sec) break;
        if (ctx.committed || ctx.failed) break;
    }

    out->committed = ctx.committed;
    out->port = port;
    snprintf(out->reason, sizeof(out->reason), "%s", ctx.committed ? "advertised" : "disabled");

    avahi_entry_group_free(group);
    avahi_client_free(client);
    avahi_simple_poll_free(sp);
    return 0;
}

int continuity_native_advertise_start(continuity_native_advertise_handle *h, uint16_t port) {
    if (!h) return -1;
    memset(h, 0, sizeof(*h));
    adv_ctx ctx = {false, false};
    AvahiSimplePoll *sp = avahi_simple_poll_new();
    if (!sp) return 0;
    AvahiClient *client = avahi_client_new(avahi_simple_poll_get(sp), 0, NULL, NULL, NULL);
    if (!client) {
        avahi_simple_poll_free(sp);
        return 0;
    }
    AvahiEntryGroup *group = avahi_entry_group_new(client, group_cb, &ctx);
    if (!group) {
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        return 0;
    }
    if (avahi_entry_group_add_service(group, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC, 0,
                                      "synapse-continuity", NADVERTISE_SERVICE_TYPE, NULL, NULL, port,
                                      "synapse=1", NULL) < 0 ||
        avahi_entry_group_commit(group) < 0) {
        avahi_entry_group_free(group);
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        return 0;
    }
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += NADVERTISE_WINDOW_SEC;
    for (;;) {
        (void)avahi_simple_poll_iterate(sp, 100);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > deadline.tv_sec) break;
        if (ctx.committed || ctx.failed) break;
    }
    h->sp = sp;
    h->client = client;
    h->group = group;
    h->committed = ctx.committed;
    return 0;
}

void continuity_native_advertise_stop(continuity_native_advertise_handle *h) {
    if (!h) return;
    if (h->group) avahi_entry_group_free((AvahiEntryGroup *)h->group);
    if (h->client) avahi_client_free((AvahiClient *)h->client);
    if (h->sp) avahi_simple_poll_free((AvahiSimplePoll *)h->sp);
    memset(h, 0, sizeof(*h));
}

int continuity_native_advertise(continuity_native_advertise_report *out) {
    return continuity_native_advertise_port(out, 0);
}

int continuity_print_native_advertise(const continuity_native_advertise_report *out, output_format format) {
    if (!out) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.advertise/v1\",\"committed\":%s,\"port\":%u,\"reason\":\"%s\"}\n",
               out->committed ? "true" : "false", (unsigned)out->port, out->reason);
        return 0;
    }
    printf("advertise: %s port=%u (%s)\n", out->committed ? "committed" : "not committed", (unsigned)out->port,
           out->reason);
    return 0;
}
