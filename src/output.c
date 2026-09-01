// SPDX-License-Identifier: MIT
#include "continuity_internal.h"

#include <synapse/core.h>

#include <string.h>

void continuity_usage(FILE *out) {
    fputs("Usage:\n"
          "  synapse-continuity status [--format text|json]\n"
          "  synapse-continuity providers [--format text|json]\n"
          "  synapse-continuity capabilities [--format text|json]\n"
          "  synapse-continuity peers [--format text|json]\n"
          "  synapse-continuity routes [--format text|json]\n"
          "  synapse-continuity state [--format text|json]\n"
          "  synapse-continuity loopback [--format text|json]\n"
          "  synapse-continuity clipboard [--format text|json]\n"
          "  synapse-continuity route <plan|apply|rollback|list|scenario>\n"
          "  synapse-continuity daemon <command>\n"
          "  synapse-continuity --version\n"
          "\nPhase 1 is a broker skeleton: read-only inventory plus the canonical\n"
          "state model and hostile/loopback fixtures. No transfer or mutation\n"
          "command is implemented against external providers.\n",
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

int continuity_print_peers(output_format format) {
    if (format == OUTPUT_JSON) {
        fputs("{\"schema\":\"synapse.continuity.peers/v1\",\"discoveryEnabled\":false,"
              "\"reason\":\"phase-0-read-only\",\"peers\":[]}\n",
              stdout);
    } else {
        puts("peers: 0");
        puts("discovery: disabled (phase-0-read-only)");
    }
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
