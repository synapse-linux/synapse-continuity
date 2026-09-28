// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-common/error.h>
#include <avahi-common/simple-watch.h>
#include <avahi-common/malloc.h>
#include <avahi-common/strlst.h>
#include <avahi-common/timeval.h>
#include <avahi-common/address.h>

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

/* One validator for both ends of the contract: a TXT record that claims an
 * identifier must claim a well-formed one, or it is display data only. */
static bool identity_charset_ok(const char *value) {
    return continuity_peer_id_valid(value);
}

/* Read the stable Synapse peer identity from the TXT record. The hostname is
 * display-only: mDNS name conflict resolution renames hosts (the same machine
 * can appear as foo-2.local and then foo-4.local), so an identity built from it
 * is neither stable nor collision-free. */
static bool txt_identity(AvahiStringList *txt, char *out, size_t cap) {
    out[0] = '\0';
    if (!txt) return false;
    AvahiStringList *found = avahi_string_list_find(txt, "id");
    if (!found) return false;
    char *key = NULL;
    char *value = NULL;
    size_t value_len = 0;
    if (avahi_string_list_get_pair(found, &key, &value, &value_len) < 0) {
        avahi_free(key);
        avahi_free(value);
        return false;
    }
    bool ok = false;
    if (value && value_len > 0 && value_len < cap) {
        memcpy(out, value, value_len);
        out[value_len] = '\0';
        ok = identity_charset_ok(out);
    }
    if (!ok) out[0] = '\0';
    avahi_free(key);
    avahi_free(value);
    return ok;
}

typedef struct {
    continuity_peer_discovery *out;
} disc_ctx;

/* The service instance name ends with ".local" (or a search domain); the label
 * an operator recognises is the first label, so it is cut at the first dot. */
static void instance_label(const char *service, char *out, size_t cap) {
    if (!out || cap == 0) return;
    /* The caller branches on the first byte, so the buffer is always a
     * terminated string: an absent or empty name yields an empty label rather
     * than leaving uninitialised stack bytes to be read as a value. */
    out[0] = '\0';
    if (!service || !*service) return;
    size_t w = 0;
    for (const char *c = service; *c && w + 1 < cap; c++) {
        if (*c == '.') break;
        out[w++] = *c;
    }
    out[w] = '\0';
}

static void record_peer(continuity_peer_discovery *out, const char *identity, const char *host,
                        const char *service, const char *address, uint16_t port) {
    if (!out || out->count >= NDISCOVERY_MAX_PEERS) return;
    char peer_id[CONTINUITY_PEER_ID_LEN];
    char display[CONTINUITY_DISPLAY_LEN];
    char transport[64];
    char label[CONTINUITY_DISPLAY_LEN];
    instance_label(service, label, sizeof(label));

    if (identity && identity[0] && identity_charset_ok(identity)) {
        /* A service advertised by this very machine resolves locally too. It is
         * not a peer: listing it would make the operator share a seat with
         * itself, and the transport would then suppress it anyway. */
        char self_id[CONTINUITY_PEER_ID_LEN];
        if (continuity_machine_identity(self_id, sizeof(self_id)) == 0 &&
            strcmp(identity, self_id) == 0) return;
        snprintf(peer_id, sizeof(peer_id), "%s", identity);
        snprintf(transport, sizeof(transport), "%.63s", host && *host ? host : service);
        /* The display label has to identify the machine. Our own service
         * instance name is a fixed product string ("synapse-continuity"), so it
         * says nothing about which peer this is; the host's first DNS label is
         * what the operator recognises. */
        char host_label[CONTINUITY_DISPLAY_LEN];
        instance_label(host, host_label, sizeof(host_label));
        snprintf(display, sizeof(display), "%.127s",
                 host_label[0] ? host_label : (label[0] ? label : (host && *host ? host : service)));
    } else {
        /* Fallback for a peer that advertises without an identity: keep the
         * opaque id derived from the display name, but never claim it as the
         * same peer across hostname changes. */
        char key[64];
        snprintf(key, sizeof(key), "%.63s", host && *host ? host : service);
        snprintf(peer_id, sizeof(peer_id), "peer-%08llx", (unsigned long long)stable_hash(key));
        snprintf(transport, sizeof(transport), "%s", key);
        snprintf(display, sizeof(display), "%s", label[0] ? label : key);
    }

    /* An address is only useful if something can dial it, and the transport
     * speaks IPv4 sockets today. When a peer resolves on both families the
     * resolver hands us one callback per family, so an IPv4 target upgrades an
     * existing IPv6-only record and an IPv6 never overwrites an IPv4. */
    bool address_is_ipv4 = address && *address && strchr(address, ':') == NULL;
    for (size_t i = 0; i < out->count; i++) {
        if (strcmp(out->peers[i].peer_id, peer_id) != 0) continue;
        if (address_is_ipv4 && out->peers[i].address[0] && strchr(out->peers[i].address, ':')) {
            snprintf(out->peers[i].address, sizeof(out->peers[i].address), "%s", address);
            out->peers[i].port = port;
        } else if (!out->peers[i].address[0] && address && *address) {
            snprintf(out->peers[i].address, sizeof(out->peers[i].address), "%s", address);
            out->peers[i].port = port;
        }
        return;
    }
    continuity_peer_record *peer = &out->peers[out->count++];
    memset(peer, 0, sizeof(*peer));
    snprintf(peer->peer_id, sizeof(peer->peer_id), "%s", peer_id);
    snprintf(peer->transport, sizeof(peer->transport), "%s", transport);
    snprintf(peer->display, sizeof(peer->display), "%s", display);
    snprintf(peer->adapter, sizeof(peer->adapter), "%s", "native-synapse");
    /* The resolved address and advertised port are the dial target. They are
     * reachability data and never identity, and they are not persisted: an
     * address follows DHCP, while the peer identifier does not. */
    if (address && *address) snprintf(peer->address, sizeof(peer->address), "%s", address);
    peer->port = port;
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
    (void)flags;
    disc_ctx *ctx = (disc_ctx *)userdata;
    if (event == AVAHI_RESOLVER_FOUND) {
        char identity[CONTINUITY_PEER_ID_LEN];
        bool has_identity = txt_identity(txt, identity, sizeof(identity));
        char resolved[CONTINUITY_DISPLAY_LEN];
        snprintf(resolved, sizeof(resolved), "%.127s", host_name && *host_name ? host_name : "");
        /* The resolved address and port are transport reachability data, never
         * identity. They were already published by the peer and handed to us by
         * the resolver; discarding them left the operator dialling by hand. */
        char address[CONTINUITY_ADDR_LEN];
        address[0] = '\0';
        /* UNSPEC means "all families", not a concrete address, so only a family
         * we can print becomes a dial target. */
        if (a && (a->proto == AVAHI_PROTO_INET || a->proto == AVAHI_PROTO_INET6))
            avahi_address_snprint(address, sizeof(address), a);
        record_peer(ctx->out, has_identity ? identity : NULL, resolved, name, address, port);
    }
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
