// SPDX-License-Identifier: MIT
#include "continuity_internal.h"

#include <synapse/core.h>

#include <string.h>

void continuity_usage(FILE *out) {
    fputs("Usage:\n"
          "  synapse-continuity status [--format text|json]\n"
          "  synapse-continuity providers [--format text|json]\n"
          "  synapse-continuity media players [--format text|json]\n"
          "  synapse-continuity media command <player-id> <play|pause|play-pause|stop|next|previous> [--format text|json]\n"
          "  synapse-continuity media command <player-id> <seek-relative|seek-to> <seconds> [--format text|json]\n"
          "  synapse-continuity media send <--peer <id>|<host> <port>> [--crypto] [--format text|json]\n"
          "  synapse-continuity peers media [--format text|json]\n"
          "  synapse-continuity capabilities [--format text|json]\n"
          "  synapse-continuity peers [--format text|json]\n"
          "  synapse-continuity routes [--format text|json]\n"
          "  synapse-continuity state [--format text|json]\n"
          "  synapse-continuity loopback [--format text|json]\n"
          "  synapse-continuity clipboard [--format text|json]\n"
          "  synapse-continuity clipboard write --in <file> --mime <mime> [--via-broker]\n"
          "  synapse-continuity clipboard read --out <file> [--mime <mime>]\n"
          "  synapse-continuity clipboard send <--peer <id>|<host> <port>> [--mime <mime>] [--crypto] [--format text|json]\n"
          "  synapse-continuity clipboard loopback [--format text|json]\n"
          "  synapse-continuity file send <--peer <id>|<host> <port>> --file <path> [--mime <mime>] [--crypto] [--format text|json]\n"
          "  synapse-continuity input receive --peer <id> [--lease-ms 1000..300000]\n"
          "  synapse-continuity input share --peer <id> --edge <left|right|top|bottom> [--lease-ms 1000..300000]\n"
          "  synapse-continuity route <plan|apply|rollback|list|scenario>\n"
          "  synapse-continuity peers|advertise --port <n>  (advertise needs a real port)\n"
          "  synapse-continuity ntransport <loopback|tcploopback|peerloop>\n"
          "  synapse-continuity ntransport serve --out <file> [--port <n>]\n"
          "  synapse-continuity ntransport send <host> <port> <file> [--mime <mime>]\n"
          "  synapse-continuity ntransport send --peer <id> --file <path> [--mime <mime>]\n"
          "  synapse-continuity messages [--format text|json]\n"
          "  synapse-continuity message copy <token> [--format text|json]\n"
          "  synapse-continuity message dismiss <token> [--format text|json]\n"
          "  synapse-continuity message notify <token> [--format text|json]\n"
          "  synapse-continuity ntransport send --peer <id> --message --in <file>|--stdin"
          " [--url] [--title <label>]\n"
          "  synapse-continuity device [--format text|json]\n"
          "  synapse-continuity peers status [--format text|json]\n"
          "  synapse-continuity ntransport send --peer <id> --device\n"
          "  synapse-continuity transfer pending|accept <token> [--format text|json]\n"
          "  synapse-continuity transfer save <token> --out <file> [--format text|json]\n"
          "  synapse-continuity handoff build --app <id> --uri <uri> [--title <label>] [--ttl 30..3600]\n"
          "  synapse-continuity handoff send <--peer <id>|<host> <port>> --app <id> --uri <uri> [--title <label>] [--ttl 30..3600] [--crypto]\n"
          "  synapse-continuity handoff list [--format text|json]\n"
          "  synapse-continuity handoff accept <token> [--open] [--format text|json]\n"
          "  synapse-continuity handoff dismiss <token> [--format text|json]\n"
          "  synapse-continuity ring arm [--duration 60..86400] [--require-verified] [--format text|json]\n"
          "  synapse-continuity ring disarm|status|list [--format text|json]\n"
          "  synapse-continuity ring send <--peer <id>|<host> <port>> [--note <label>] [--crypto] [--format text|json]\n"
          "  synapse-continuity ring alert <token> [--format text|json]\n"
          "  synapse-continuity daemon <command> [<params-json>]\n"
          "  synapse-continuityd [--socket <path>] [--tcp-port <n>] [--bind 127.0.0.1] [--mdns on|off]\n"
          "\n",
          out);
    fputs("Peer payloads are never placed in argv, environment variables, logs or\n"
          "status JSON. clipboard write reports success only when the compositor\n"
          "actually pulled the payload (retained). The daemon native peer listener\n"
          "exists only when --tcp-port is given. No third-party provider is mutated.\n"
          "When the broker is running, transfer accept and transfer save are applied\n"
          "by the broker, which owns the state document and the payload spool; a\n"
          "refusal by a live broker is final. --via-broker hands the clipboard\n"
          "payload to the broker as a sealed descriptor instead of opening the\n"
          "compositor itself. Binary payloads have no clipboard surface on a text\n"
          "seat: use transfer save.\n"
          "A message body is content too, so it is never taken from argv: use\n"
          "--in <file> or --stdin. A message is an inbox item, not a clipboard\n"
          "write: nothing is applied when it arrives, and it survives until you\n"
          "dismiss it with a consented message dismiss.\n"
          "message notify shows an inbox item through the desktop session bus. It\n"
          "is done by the session helper, never by the broker, and it is never\n"
          "automatic: an arriving message is not presented until you ask.\n",
          out);
}

int continuity_parse_format(int argc, char **argv, int start, output_format *format) {
    if (!format) return -1;
    *format = OUTPUT_TEXT;
    if (start == argc) return 0;
    if (start + 2 != argc || strcmp(argv[start], "--format") != 0) return -1;
    if (strcmp(argv[start + 1], "text") == 0) return 0;
    if (strcmp(argv[start + 1], "json") == 0) {
        *format = OUTPUT_JSON;
        return 0;
    }
    return -1;
}

static void json_string_field(const char *key, const char *value) {
    synapse_json_string(stdout, key);
    fputc(':', stdout);
    synapse_json_string(stdout, value);
}

static void json_bool_field(const char *key, bool value) {
    synapse_json_string(stdout, key);
    fputc(':', stdout);
    fputs(value ? "true" : "false", stdout);
}

static void json_provider(const provider_status *provider) {
    fputc('{', stdout);
    json_string_field("id", provider->id);
    fputc(',', stdout);
    json_bool_field("inventorySupported", provider->inventory_supported);
    fputc(',', stdout);
    json_bool_field("installed", provider->installed);
    fputc(',', stdout);
    json_bool_field("ready", provider->ready);
    fputc(',', stdout);
    json_string_field("state", provider->state);
    fputc(',', stdout);
    json_string_field("reason", provider->reason);
    fputc('}', stdout);
}

static size_t ready_provider_count(const continuity_inventory *inventory) {
    size_t count = 0;
    for (size_t index = 0; index < inventory->provider_count; index++)
        if (inventory->providers[index].ready) count++;
    return count;
}

/* A device status report is the only capability that describes this machine as
 * a whole, so it is deliberately read-only inventory: no mutation, no provider
 * call, no session bus. A field the probe could not observe is null in JSON and
 * omitted in text, never a placeholder, because an invented battery percentage
 * would be a false capability claim. */
static void json_optional_int(const char *key, int value) {
    synapse_json_string(stdout, key);
    fputc(':', stdout);
    if (value < 0) fputs("null", stdout);
    else fprintf(stdout, "%d", value);
}

static void json_optional_string(const char *key, const char *value) {
    if (!value || !*value) return;
    fputc(',', stdout);
    json_string_field(key, value);
}

/* Emit one report as a JSON object. extra is a caller-supplied tail of
 * additional fields (leading comma included) or NULL: the local report adds
 * the application version and what is waiting on this machine, while a peer
 * report is the base shape only, so the two stay distinguishable while sharing
 * one schema. */
static void device_fields_json(const continuity_device *device, const char *extra) {
    fputc('{', stdout);
    json_string_field("schema", SYNAPSE_DEVICE_SCHEMA);
    fputc(',', stdout);
    json_string_field("peer", device->peer);
    fputc(',', stdout);
    json_string_field("hostname", device->hostname);
    json_optional_string("os", device->os);
    json_optional_string("osVersion", device->os_version);
    json_optional_string("kernel", device->kernel);
    json_optional_string("arch", device->arch);
    fputc(',', stdout);
    json_optional_int("batteryPercent", device->battery_percent);
    json_optional_string("batteryStatus", device->battery_status);
    fputc(',', stdout);
    synapse_json_string(stdout, "acOnline");
    fputc(':', stdout);
    if (device->ac_online < 0) fputs("null", stdout);
    else fputs(device->ac_online ? "true" : "false", stdout);
    fprintf(stdout, ",\"uptimeSeconds\":%llu", (unsigned long long)device->uptime_seconds);
    fprintf(stdout, ",\"memTotalKb\":%llu", (unsigned long long)device->mem_total_kb);
    fprintf(stdout, ",\"memAvailableKb\":%llu", (unsigned long long)device->mem_available_kb);
    fprintf(stdout, ",\"reportedAt\":%llu", (unsigned long long)device->reported_at);
    if (extra) fputs(extra, stdout);
    fputc(',', stdout);
    json_bool_field("originProven", device->origin_proven);
    fputc(',', stdout);
    json_string_field("trust", device->trust[0] ? device->trust : "unattested");
    fputc('}', stdout);
}

int continuity_print_device(const continuity_device *device, output_format format) {
    if (!device) return -1;
    if (format == OUTPUT_JSON) {
        char extra[256];
        if (snprintf(extra, sizeof(extra), ",\"version\":\"%s\",\"read_only\":true",
                     SYNAPSE_CONTINUITY_VERSION) >= (int)sizeof(extra))
            return -1;
        device_fields_json(device, extra);
        fputc('\n', stdout);
        fflush(stdout);
        return 0;
    }
    printf("%s\n", device->hostname);
    if (device->os[0]) {
        if (device->os_version[0]) printf("os: %s %s\n", device->os, device->os_version);
        else printf("os: %s\n", device->os);
    }
    if (device->kernel[0]) printf("kernel: %s (%s)\n", device->kernel, device->arch);
    printf("uptime: %llu seconds\n", (unsigned long long)device->uptime_seconds);
    printf("mem: %llu kB total, %llu kB available\n", (unsigned long long)device->mem_total_kb,
           (unsigned long long)device->mem_available_kb);
    if (device->battery_percent >= 0) {
        printf("battery: %d%%", device->battery_percent);
        if (device->battery_status[0]) printf(" %s", device->battery_status);
        fputc('\n', stdout);
    } else
        puts("battery: none");
    if (device->ac_online >= 0) printf("power: %s\n", device->ac_online ? "ac" : "battery");
    else
        puts("power: unknown");
    printf("peer: %s\n", device->peer);
    puts("trust: unattested (self-reported, no pairing yet)");
    puts("mode: read-only inventory");
    return 0;
}

int continuity_print_peer_status(const continuity_state *state, output_format format) {
    if (!state) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.peer-status/v1\",\"count\":%zu,\"reports\":[",
               state->peer_status_count);
        for (size_t i = 0; i < state->peer_status_count; i++) {
            if (i) fputc(',', stdout);
            device_fields_json(&state->peer_status[i], NULL);
        }
        printf("]}\n");
        fflush(stdout);
        return 0;
    }
    printf("peer status reports: %zu\n", state->peer_status_count);
    for (size_t i = 0; i < state->peer_status_count; i++) {
        const continuity_peer_status *rep = &state->peer_status[i];
        printf("  %s", rep->peer);
        if (rep->hostname[0]) printf(" [%s]", rep->hostname);
        if (rep->os[0]) printf(" %s", rep->os);
        if (rep->battery_percent >= 0) printf(" battery %d%%", rep->battery_percent);
        else
            printf(" battery n/a");
        printf(" up %llu s\n", (unsigned long long)rep->uptime_seconds);
    }
    if (state->peer_status_count) puts("self-reported by the peer, unverified until pairing lands");
    return 0;
}

int continuity_print_status(const continuity_inventory *inventory, output_format format) {
    if (format == OUTPUT_JSON) {
        fputc('{', stdout);
        json_string_field("schema", "synapse.continuity.status/v1");
        fputc(',', stdout);
        json_string_field("version", SYNAPSE_CONTINUITY_VERSION);
        fputc(',', stdout);
        json_string_field("mode", "inventory-only");
        fputc(',', stdout);
        json_bool_field("mutationEnabled", false);
        fputs(",\"summary\":{\"providers\":", stdout);
        fprintf(stdout, "%zu", inventory->provider_count);
        fputs(",\"ready\":", stdout);
        fprintf(stdout, "%zu", ready_provider_count(inventory));
        fputs(",\"capabilities\":", stdout);
        fprintf(stdout, "%u", CONTINUITY_CAPABILITY_COUNT);
        fputs("},\"providers\":[", stdout);
        for (size_t index = 0; index < inventory->provider_count; index++) {
            if (index) fputc(',', stdout);
            json_provider(&inventory->providers[index]);
        }
        fputs("]}\n", stdout);
        return 0;
    }

    printf("Synapse Continuity %s\n", SYNAPSE_CONTINUITY_VERSION);
    puts("mode: inventory-only");
    puts("mutation: disabled");
    printf("providers: %zu total, %zu ready\n", inventory->provider_count, ready_provider_count(inventory));
    printf("capabilities: %u declared\n", CONTINUITY_CAPABILITY_COUNT);
    return 0;
}

int continuity_print_providers(const continuity_inventory *inventory, output_format format) {
    if (format == OUTPUT_JSON) {
        fputs("{\"schema\":\"synapse.continuity.providers/v1\",\"providers\":[", stdout);
        for (size_t index = 0; index < inventory->provider_count; index++) {
            if (index) fputc(',', stdout);
            json_provider(&inventory->providers[index]);
        }
        fputs("]}\n", stdout);
        return 0;
    }

    for (size_t index = 0; index < inventory->provider_count; index++) {
        const provider_status *provider = &inventory->providers[index];
        printf("%s: %s (%s)\n", provider->id, provider->state, provider->reason);
    }
    return 0;
}

static void text_safe_value(const char *value) {
    if (!value) return;
    for (const unsigned char *cursor = (const unsigned char *)value; *cursor; cursor++) {
        if (*cursor < 0x20U || *cursor == 0x7fU) fputc('?', stdout);
        else fputc(*cursor, stdout);
    }
}

static void json_nullable_string_field(const char *key, const char *value) {
    synapse_json_string(stdout, key);
    fputc(':', stdout);
    if (value && *value) synapse_json_string(stdout, value);
    else fputs("null", stdout);
}

static void json_nullable_bool_field(const char *key, int value) {
    synapse_json_string(stdout, key);
    fputc(':', stdout);
    if (value < 0) fputs("null", stdout);
    else fputs(value ? "true" : "false", stdout);
}

static void text_nullable_bool(const char *key, int value) {
    printf("%s=", key);
    if (value < 0) fputs("unknown", stdout);
    else fputs(value ? "true" : "false", stdout);
}

static void json_media_player(const continuity_media_player *player) {
    fputc('{', stdout);
    json_string_field("id", player->id);
    fputc(',', stdout);
    json_string_field("service", player->service);
    fputc(',', stdout);
    json_nullable_string_field("desktopEntry", player->desktop_entry);
    fputc(',', stdout);
    json_nullable_string_field("playbackStatus", player->playback_status);
    fputc(',', stdout);
    json_nullable_string_field("title", player->title);
    fputs(",\"artists\":[", stdout);
    for (size_t i = 0; i < player->artist_count; i++) {
        if (i) fputc(',', stdout);
        synapse_json_string(stdout, player->artists[i]);
    }
    fputs("],", stdout);
    json_nullable_bool_field("canControl", player->can_control);
    fputc(',', stdout);
    json_nullable_bool_field("canPlay", player->can_play);
    fputc(',', stdout);
    json_nullable_bool_field("canPause", player->can_pause);
    fputc(',', stdout);
    json_nullable_bool_field("canGoNext", player->can_go_next);
    fputc(',', stdout);
    json_nullable_bool_field("canGoPrevious", player->can_go_previous);
    fputc(',', stdout);
    json_nullable_bool_field("canSeek", player->can_seek);
    fputc(',', stdout);
    json_bool_field("metadataTruncated", player->metadata_truncated);
    fputc('}', stdout);
}

int continuity_print_media_inventory(const continuity_media_inventory *inventory, output_format format) {
    if (!inventory) return -1;
    if (format == OUTPUT_JSON) {
        fputs("{\"schema\":\"synapse.continuity.media-players/v1\",", stdout);
        json_bool_field("available", inventory->available);
        fputc(',', stdout);
        json_string_field("reason", inventory->reason);
        fprintf(stdout, ",\"count\":%zu,", inventory->count);
        json_bool_field("truncated", inventory->truncated);
        fprintf(stdout, ",\"omitted\":%zu,\"skipped\":%zu,\"players\":[",
                inventory->omitted, inventory->skipped);
        for (size_t i = 0; i < inventory->count; i++) {
            if (i) fputc(',', stdout);
            json_media_player(&inventory->players[i]);
        }
        fputs("]}\n", stdout);
        fflush(stdout);
        return 0;
    }

    if (!inventory->available) {
        printf("media players unavailable: %s\n", inventory->reason);
        return 0;
    }
    if (inventory->count == 0) {
        printf("media players: none (%s)\n", inventory->reason);
    } else {
        printf("media players: %zu\n", inventory->count);
        for (size_t i = 0; i < inventory->count; i++) {
            const continuity_media_player *player = &inventory->players[i];
            fputs("  ", stdout);
            text_safe_value(player->id);
            fputs(" ", stdout);
            text_safe_value(player->service);
            if (player->desktop_entry[0]) {
                fputs(" (", stdout);
                text_safe_value(player->desktop_entry);
                fputc(')', stdout);
            }
            fputc('\n', stdout);
            if (player->playback_status[0]) {
                fputs("    playback: ", stdout);
                text_safe_value(player->playback_status);
                fputc('\n', stdout);
            }
            if (player->title[0]) {
                fputs("    title: ", stdout);
                text_safe_value(player->title);
                fputc('\n', stdout);
            }
            if (player->artist_count) {
                fputs("    artists: ", stdout);
                for (size_t artist = 0; artist < player->artist_count; artist++) {
                    if (artist) fputs(", ", stdout);
                    text_safe_value(player->artists[artist]);
                }
                fputc('\n', stdout);
            }
            fputs("    capabilities: ", stdout);
            text_nullable_bool("CanControl", player->can_control);
            fputc(' ', stdout);
            text_nullable_bool("CanPlay", player->can_play);
            fputc(' ', stdout);
            text_nullable_bool("CanPause", player->can_pause);
            fputc(' ', stdout);
            text_nullable_bool("CanGoNext", player->can_go_next);
            fputc(' ', stdout);
            text_nullable_bool("CanGoPrevious", player->can_go_previous);
            fputc(' ', stdout);
            text_nullable_bool("CanSeek", player->can_seek);
            fputc('\n', stdout);
            if (player->metadata_truncated) puts("    metadata truncated: true");
        }
    }
    if (inventory->skipped > 0) printf("players skipped: %zu\n", inventory->skipped);
    if (inventory->truncated)
        printf("inventory truncated: %zu MPRIS names omitted\n", inventory->omitted);
    return 0;
}

int continuity_print_media_command(const continuity_media_command_result *result, output_format format) {
    if (!result) return -1;
    if (format == OUTPUT_JSON) {
        fputs("{\"schema\":\"synapse.continuity.media-command/v1\",", stdout);
        json_string_field("requestId", result->request_id);
        fputc(',', stdout);
        json_string_field("playerId", result->player_id);
        fputc(',', stdout);
        json_string_field("action", result->action);
        fputc(',', stdout);
        json_bool_field("accepted", result->accepted);
        fputc(',', stdout);
        json_string_field("reason", result->reason);
        fputs("}\n", stdout);
        fflush(stdout);
        return 0;
    }
    printf("media command %s for %s: %s (%s; request %s)\n",
           result->action[0] ? result->action : "invalid",
           result->player_id[0] ? result->player_id : "unknown-player",
           result->accepted ? "accepted" : "refused",
           result->reason[0] ? result->reason : "request-invalid",
           result->request_id[0] ? result->request_id : "unavailable");
    return 0;
}

int continuity_print_capabilities(output_format format) {
    if (format == OUTPUT_JSON) {
        fputs("{\"schema\":\"synapse.continuity.capabilities/v1\",\"capabilities\":[", stdout);
        for (size_t index = 0; index < CONTINUITY_CAPABILITY_COUNT; index++) {
            if (index) fputc(',', stdout);
            fputc('{', stdout);
            json_string_field("id", continuity_capabilities[index].id);
            fputc(',', stdout);
            json_string_field("state", continuity_capabilities[index].state);
            fputc('}', stdout);
        }
        fputs("]}\n", stdout);
        return 0;
    }

    for (size_t index = 0; index < CONTINUITY_CAPABILITY_COUNT; index++)
        printf("%s: %s\n", continuity_capabilities[index].id, continuity_capabilities[index].state);
    return 0;
}

int continuity_print_routes(output_format format) {
    if (format == OUTPUT_JSON) {
        fputs("{\"schema\":\"synapse.continuity.routes/v1\",\"automaticRouting\":false,"
              "\"reason\":\"phase-0-read-only\",\"revision\":0,\"routes\":[]}\n",
              stdout);
    } else {
        puts("routes: 0");
        puts("automatic routing: disabled (phase-0-read-only)");
    }
    return 0;
}
