// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
/* Tests the production Continuity facades against fake neutral observations.
 * No Avahi calls, D-Bus connection, daemon, network or clipboard access. */
#include "continuity_internal.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static int scenario;
static void add_txt(synapse_mdns_record *record, const void *data, size_t length) {
    assert(length <= 255 && record->txt_bytes + length + 1 <= sizeof(record->txt));
    record->txt[record->txt_bytes++] = (uint8_t)length;
    memcpy(record->txt + record->txt_bytes, data, length);
    record->txt_bytes += length;
    record->txt_count++;
}
int synapse_mdns_browse(const char *type, const char *domain, unsigned window_ms,
                       synapse_mdns_observer observer, void *data,
                       synapse_mdns_browse_report *report) {
    assert(strcmp(type, "_synapse-continuity._tcp") == 0 && !domain);
    assert(window_ms >= 2000 && window_ms <= 3000);
    memset(report, 0, sizeof(*report));
    if (scenario == 7) return -1;
    synapse_mdns_record *record = calloc(1, sizeof(*record)); assert(record);
    snprintf(record->type, sizeof(record->type), "%s", type);
    snprintf(record->instance, sizeof(record->instance), "%s", "synapse-continuity");
    snprintf(record->host, sizeof(record->host), "%s", "node.local");
    record->port = 8000;
    if (scenario == 1 || scenario == 6) {
        /* The identity must not be lost behind a first-N-TXT-fields cap. */
        if (scenario == 6) for (int i = 0; i < 32; i++) add_txt(record, "unknown=ok", 10);
        add_txt(record, "ID=peer-pc", 10);
    } else if (scenario == 2) add_txt(record, "id=peer-self", 12);
    else if (scenario == 4) add_txt(record, "id=peer-INVALID", 15);
    else if (scenario == 5) {
        const char poisoned[] = "id=peer-pc\0ignored";
        add_txt(record, poisoned, sizeof(poisoned) - 1);
    }
    record->family = SYNAPSE_MDNS_IPV6;
    snprintf(record->address, sizeof(record->address), "%s", "2001:db8::4");
    if (observer(record, data)) {
        record->family = SYNAPSE_MDNS_IPV4;
        snprintf(record->address, sizeof(record->address), "%s", "192.0.2.4");
        if (observer(record, data)) {
            /* A later IPv6 observation must not downgrade IPv4. */
            record->family = SYNAPSE_MDNS_IPV6;
            snprintf(record->address, sizeof(record->address), "%s", "2001:db8::4");
            (void)observer(record, data);
        }
    }
    free(record);
    return 0;
}
/* Match only the generic byte lookup, without a transport implementation. */
bool synapse_mdns_txt_value(const synapse_mdns_record *record, const char *key,
                            const uint8_t **value, size_t *length) {
    assert(strcmp(key, "id") == 0);
    for (size_t i = 0; i < record->txt_bytes;) {
        size_t size = record->txt[i++];
        const uint8_t *entry = record->txt + i; i += size;
        if (size >= 3 && (entry[0] == 'i' || entry[0] == 'I') &&
            (entry[1] == 'd' || entry[1] == 'D') && entry[2] == '=') {
            *value = entry + 3; *length = size - 3; return true;
        }
    }
    return false;
}
int synapse_mdns_publish_start(synapse_mdns_publisher **out,
                              const synapse_mdns_publication *publication,
                              unsigned wait_ms, bool recover, char *reason, size_t cap) {
    assert(strcmp(publication->type, "_synapse-continuity._tcp") == 0);
    assert(publication->txt_count == 3 && publication->port == 42321 && wait_ms > 0 && !recover);
    assert(publication->txt[0].length == 9 && memcmp(publication->txt[0].bytes, "synapse=1", 9) == 0);
    assert(publication->txt[1].length == 12 && memcmp(publication->txt[1].bytes, "id=peer-self", 12) == 0);
    assert(publication->txt[2].length == 9 && memcmp(publication->txt[2].bytes, "version=1", 9) == 0);
    *out = NULL; snprintf(reason, cap, "%s", "no-client"); return -1;
}
int synapse_mdns_publish_iterate(synapse_mdns_publisher *publisher) { (void)publisher; return -1; }
bool synapse_mdns_publish_state(const synapse_mdns_publisher *publisher, bool *committed,
                                uint32_t *retries, char *reason, size_t cap) {
    (void)publisher; (void)committed; (void)retries; (void)reason; (void)cap; return false;
}
void synapse_mdns_publish_stop(synapse_mdns_publisher **publisher) { assert(!*publisher); }

int main(void) {
    assert(setenv("SYNAPSE_CONTINUITY_PEER_ID", "peer-self", 1) == 0);
    for (scenario = 1; scenario <= 7; scenario++) {
        continuity_peer_discovery discovery = {0};
        assert(continuity_native_peer_discover(&discovery) == 0);
        if (scenario == 2 || scenario == 7) { assert(!discovery.count); continue; }
        assert(discovery.count == 1);
        const continuity_peer_record *peer = &discovery.peers[0];
        assert(strcmp(peer->peer_id, scenario == 1 || scenario == 6 ? "peer-pc" : "peer-83ce65311d899a90") == 0);
        assert(strcmp(peer->transport, "node.local") == 0);
        assert(strcmp(peer->display, scenario == 1 || scenario == 6 ? "node" : "synapse-continuity") == 0);
        assert(strcmp(peer->address, "192.0.2.4") == 0 && peer->port == 8000 && peer->reachable);
        assert(strcmp(peer->adapter, "native-synapse") == 0);
    }
    scenario = 1;
    continuity_peer_discovery full = {.count = 16};
    snprintf(full.peers[0].peer_id, sizeof(full.peers[0].peer_id), "%s", "peer-kde");
    assert(continuity_native_peer_discover(&full) == 0 && full.count == 16);
    assert(strcmp(full.peers[0].peer_id, "peer-kde") == 0);
    continuity_native_advertise_report report;
    assert(continuity_native_advertise_window(&report, 42321, 1) == 0);
    assert(!report.committed && report.port == 42321 && strcmp(report.reason, "disabled") == 0);
    assert(continuity_native_advertise_window(&report, 0, 1) == 0 && !report.port && !report.committed);
    puts("mDNS policy: identity/fallback/self, IPv4, peer cap, failed requested port: OK");
    return 0;
}
