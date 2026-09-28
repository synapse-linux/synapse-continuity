// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <stdint.h>
#include <string.h>
#include <synapse/core.h>

#include <systemd/sd-bus.h>

#define DISCOVERY_MAX_PEERS 16U
#define DISCOVERY_PROBE_TIMEOUT_USEC 250000U

static uint64_t stable_hash(const char *text) {
    uint64_t h = 14624797870486177703ULL;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
        h ^= h >> 32;
    }
    return h;
}

static void opaque_id(char *out, size_t cap, const char *transport) {
    uint64_t h = stable_hash(transport);
    snprintf(out, cap, "peer-%08llx", (unsigned long long)h);
}

int continuity_peer_discover(continuity_peer_discovery *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->reason, sizeof(out->reason), "%s", "disabled");

    bool kde_enabled = false;
    size_t kde_before = out->count;

    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) == 0) {
        (void)sd_bus_set_method_call_timeout(bus, DISCOVERY_PROBE_TIMEOUT_USEC);

        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message *reply = NULL;
        int result = sd_bus_call_method(bus,
                                        "org.kde.kdeconnect",
                                        "/modules/kdeconnect",
                                        "org.kde.kdeconnect.daemon",
                                        "devices",
                                        &error,
                                        &reply,
                                        "bb",
                                        false,
                                        true);
        if (result >= 0) {
            /* read string array of paired device ids */
            result = sd_bus_message_enter_container(reply, 'a', "s");
            if (result >= 0) {
                const char *id = NULL;
                while (sd_bus_message_read(reply, "s", &id) > 0 && out->count < DISCOVERY_MAX_PEERS) {
                    continuity_peer_record *peer = &out->peers[out->count++];
                    opaque_id(peer->peer_id, sizeof(peer->peer_id), id);
                    snprintf(peer->transport, sizeof(peer->transport), "%s", id);
                    snprintf(peer->adapter, sizeof(peer->adapter), "%s", "kdeconnect");
                    peer->reachable = true;
                }
                (void)sd_bus_message_exit_container(reply);
            }
            sd_bus_message_unref(reply);
            sd_bus_error_free(&error);
            kde_enabled = true;

            /* fetch display names: deviceNames -> a{ss} */
            sd_bus_message *names = NULL;
            result = sd_bus_call_method(bus,
                                        "org.kde.kdeconnect",
                                        "/modules/kdeconnect",
                                        "org.kde.kdeconnect.daemon",
                                        "deviceNames",
                                        &error,
                                        &names,
                                        "",
                                        NULL);
            if (result >= 0) {
                result = sd_bus_message_enter_container(names, 'a', "{ss}");
                if (result >= 0) {
                    const char *key = NULL;
                    const char *value = NULL;
                    while (sd_bus_message_read(names, "{ss}", &key, &value) > 0) {
                        for (size_t i = kde_before; i < out->count; i++) {
                            if (strcmp(out->peers[i].transport, key) == 0) {
                                snprintf(out->peers[i].display, sizeof(out->peers[i].display), "%s", value);
                                break;
                            }
                        }
                    }
                    (void)sd_bus_message_exit_container(names);
                }
                sd_bus_message_unref(names);
            }
            sd_bus_error_free(&error);
        } else {
            sd_bus_error_free(&error);
            sd_bus_message_unref(reply);
        }
        sd_bus_unref(bus);
    }

    /* native Synapse peer discovery over mDNS/Avahi (read-only) */
    size_t native_before = out->count;
    (void)continuity_native_peer_discover(out);
    bool native_enabled = out->count > native_before;

    if (kde_enabled && native_enabled) {
        snprintf(out->reason, sizeof(out->reason), "%s", "kdeconnect+native");
    } else if (kde_enabled) {
        snprintf(out->reason, sizeof(out->reason), "%s", "kdeconnect");
    } else if (native_enabled) {
        snprintf(out->reason, sizeof(out->reason), "%s", "native-synapse");
    } else {
        snprintf(out->reason, sizeof(out->reason), "%s", "disabled");
    }
    out->enabled = kde_enabled || native_enabled;
    return 0;
}

int continuity_print_peers_discovery(const continuity_peer_discovery *out, output_format format) {
    if (!out) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.peers/v1\",\"discoveryEnabled\":%s,",
               out->enabled ? "true" : "false");
        synapse_json_string(stdout, "reason");
        fputc(':', stdout);
        synapse_json_string(stdout, out->reason);
        fputs(",\"peers\":[", stdout);
        for (size_t i = 0; i < out->count; i++) {
            if (i) fputc(',', stdout);
            fputc('{', stdout);
            synapse_json_string(stdout, "id");
            fputc(':', stdout);
            synapse_json_string(stdout, out->peers[i].peer_id);
            fputc(',', stdout);
            /* Transport identifiers, hostnames and device labels are untrusted
             * display data; they must never break the emitted contract. */
            synapse_json_string(stdout, "transport");
            fputc(':', stdout);
            synapse_json_string(stdout, out->peers[i].transport);
            fputc(',', stdout);
            synapse_json_string(stdout, "display");
            fputc(':', stdout);
            synapse_json_string(stdout, out->peers[i].display);
            fputc(',', stdout);
            synapse_json_string(stdout, "adapter");
            fputc(':', stdout);
            synapse_json_string(stdout, out->peers[i].adapter);
            fputc(',', stdout);
            /* The dial target. It is reachability data, never identity, and it
             * is absent when the peer was seen but never resolved. */
            synapse_json_string(stdout, "address");
            fputc(':', stdout);
            synapse_json_string(stdout, out->peers[i].address);
            printf(",\"port\":%u,", (unsigned)out->peers[i].port);
            synapse_json_string(stdout, "reachable");
            fputc(':', stdout);
            printf("%s", out->peers[i].reachable ? "true" : "false");
            fputc('}', stdout);
        }
        fputs("]}\n", stdout);
        return 0;
    }
    printf("discovery: %s (%s)\n", out->enabled ? "enabled" : "disabled", out->reason);
    printf("peers: %zu\n", out->count);
    for (size_t i = 0; i < out->count; i++)
        printf("  %s [%s] %s via %s at %s:%u\n", out->peers[i].peer_id, out->peers[i].transport,
               out->peers[i].display, out->peers[i].adapter,
               out->peers[i].address[0] ? out->peers[i].address : "-",
               (unsigned)out->peers[i].port);
    return 0;
}
