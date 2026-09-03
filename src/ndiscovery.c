// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <stdint.h>
#include <string.h>
#include <time.h>

#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-common/error.h>
#include <avahi-common/simple-watch.h>

#define NDISCOVERY_SERVICE_TYPE "_synapse-continuity._tcp"
#define NDISCOVERY_MAX_PEERS 16U
#define NDISCOVERY_DEADLINE_SEC 2

static uint64_t stable_hash(const char *text) {
    uint64_t h = 14624797870486177703ULL;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
        h ^= h >> 32;
    }
    return h;
}

typedef struct {
    continuity_peer_discovery *out;
} disc_ctx;

static void record_peer(continuity_peer_discovery *out, const char *host, const char *service) {
    if (!out || out->count >= NDISCOVERY_MAX_PEERS) return;
    char key[64];
    snprintf(key, sizeof(key), "%.63s", host && *host ? host : service);
    uint64_t h = stable_hash(key);
    char peer_id[CONTINUITY_PEER_ID_LEN];
    snprintf(peer_id, sizeof(peer_id), "peer-%08llx", (unsigned long long)h);
    /* deduplicate by opaque peer id */
    for (size_t i = 0; i < out->count; i++) {
        if (strcmp(out->peers[i].peer_id, peer_id) == 0) return;
    }
    continuity_peer_record *peer = &out->peers[out->count++];
    snprintf(peer->peer_id, sizeof(peer->peer_id), "%s", peer_id);
    snprintf(peer->transport, sizeof(peer->transport), "%s", key);
    snprintf(peer->display, sizeof(peer->display), "%s", key);
    snprintf(peer->adapter, sizeof(peer->adapter), "%s", "native-synapse");
    peer->reachable = true;
}

static void resolver_cb(AvahiServiceResolver *r, AvahiIfIndex interface, AvahiProtocol protocol,
                        AvahiResolverEvent event, const char *name, const char *type, const char *domain,
                        const char *host_name, const AvahiAddress *a, uint16_t port,
                        AvahiStringList *txt, AvahiLookupResultFlags flags, void *userdata) {
    (void)interface;
    (void)protocol;
    (void)type;
    (void)domain;
    (void)a;
    (void)port;
    (void)txt;
    (void)flags;
    disc_ctx *ctx = (disc_ctx *)userdata;
    if (event == AVAHI_RESOLVER_FOUND) record_peer(ctx->out, host_name, name);
    avahi_service_resolver_free(r);
}

static void browser_cb(AvahiServiceBrowser *b, AvahiIfIndex interface, AvahiProtocol protocol,
                       AvahiBrowserEvent event, const char *name, const char *type, const char *domain,
                       AvahiLookupResultFlags flags, void *userdata) {
    (void)protocol;
    (void)flags;
    disc_ctx *ctx = (disc_ctx *)userdata;
    if (event == AVAHI_BROWSER_NEW) {
        (void)avahi_service_resolver_new(avahi_service_browser_get_client(b), interface, protocol,
                                         name, type, domain, AVAHI_PROTO_UNSPEC, 0, resolver_cb, ctx);
    }
}

int continuity_native_peer_discover(continuity_peer_discovery *out) {
    if (!out) return -1;
    /* append native peers only; caller owns the array */

    disc_ctx ctx;
    ctx.out = out;
    AvahiSimplePoll *sp = avahi_simple_poll_new();
    if (!sp) return 0;
    AvahiClient *client = avahi_client_new(avahi_simple_poll_get(sp), 0, NULL, NULL, NULL);
    if (!client) {
        avahi_simple_poll_free(sp);
        return 0;
    }
    AvahiServiceBrowser *b = avahi_service_browser_new(client, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC,
                                                       NDISCOVERY_SERVICE_TYPE, NULL, 0, browser_cb, &ctx);
    if (!b) {
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        return 0;
    }

    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += NDISCOVERY_DEADLINE_SEC;
    for (;;) {
        (void)avahi_simple_poll_iterate(sp, 100);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > deadline.tv_sec) break;
        if (out->count >= NDISCOVERY_MAX_PEERS) break;
    }

    avahi_service_browser_free(b);
    avahi_client_free(client);
    avahi_simple_poll_free(sp);
    return 0;
}
