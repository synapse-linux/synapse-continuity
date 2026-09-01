// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <synapse/core.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STATE_SCHEMA "synapse.continuity.state/v1"
#define STATE_SUBDIR "synapse-continuity/state.json"
#define SOCKET_SUBDIR "synapse-continuity/continuity.sock"

static void json_string_field(const char *key, const char *value) {
    synapse_json_string(stdout, key);
    fputc(':', stdout);
    synapse_json_string(stdout, value);
}

int continuity_state_path(char *buf, size_t cap) {
    if (!buf || cap == 0) return -1;
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime && runtime[0] == '/' && strnlen(runtime, SYNAPSE_PATH_MAX) < SYNAPSE_PATH_MAX) {
        if (snprintf(buf, cap, "%s/%s", runtime, STATE_SUBDIR) < 0) return -1;
        return 0;
    }
    char home[SYNAPSE_PATH_MAX];
    if (synapse_xdg_state_home(home, sizeof(home))) {
        if (snprintf(buf, cap, "%s/%s", home, STATE_SUBDIR) < 0) return -1;
        return 0;
    }
    return -1;
}

int continuity_socket_path(char *buf, size_t cap) {
    if (!buf || cap == 0) return -1;
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime && runtime[0] == '/' && strnlen(runtime, SYNAPSE_PATH_MAX) < SYNAPSE_PATH_MAX) {
        if (snprintf(buf, cap, "%s/%s", runtime, SOCKET_SUBDIR) < 0) return -1;
        return 0;
    }
    return -1;
}

int continuity_state_save(const continuity_state *state, const char *path) {
    if (!state || !path) return -1;
    char buf[4096];
    int n = snprintf(buf, sizeof(buf),
                     "{\"schema\":\"%s\",\"revision\":%llu,\"peers\":[],\"leases\":[],\"routes\":[],"
                     "\"mutationEnabled\":%s}\n",
                     STATE_SCHEMA, (unsigned long long)state->revision,
                     state->mutation_enabled ? "true" : "false");
    if (n < 0 || (size_t)n >= sizeof(buf)) return -1;
    return synapse_atomic_write(path, buf, (size_t)n, 0600);
}

int continuity_state_load(continuity_state *state, const char *path) {
    if (!state || !path) return -1;
    memset(state, 0, sizeof(*state));
    if (access(path, F_OK) != 0) return 0; /* absent -> default empty state */

    size_t size = 0;
    char *text = synapse_read_file(path, 1U << 20, &size);
    if (!text) return -1; /* present but unreadable -> fail closed */

    if (!strstr(text, "\"schema\":\"" STATE_SCHEMA "\"")) {
        free(text);
        return -1; /* unknown schema major -> fail closed */
    }
    const char *revision = strstr(text, "\"revision\":");
    if (revision) state->revision = (uint64_t)strtoull(revision + 10, NULL, 10);
    if (strstr(text, "\"mutationEnabled\":true")) state->mutation_enabled = true;
    free(text);
    return 0;
}

int continuity_state_load_or_init(continuity_state *state, const char *path) {
    if (!state || !path) return -1;
    if (access(path, F_OK) != 0) {
        memset(state, 0, sizeof(*state));
        return continuity_state_save(state, path);
    }
    return continuity_state_load(state, path);
}

int continuity_print_state(const continuity_state *state, output_format format) {
    if (!state) return -1;
    if (format == OUTPUT_JSON) {
        fputc('{', stdout);
        json_string_field("schema", STATE_SCHEMA);
        fputs(",\"revision\":", stdout);
        fprintf(stdout, "%llu", (unsigned long long)state->revision);
        fputs(",\"peers\":[],\"leases\":[],\"routes\":[],\"mutationEnabled\":", stdout);
        fputs(state->mutation_enabled ? "true" : "false", stdout);
        fputs("}\n", stdout);
        return 0;
    }

    printf("state: %s\n", STATE_SCHEMA);
    printf("revision: %llu\n", (unsigned long long)state->revision);
    printf("peers: %zu\n", state->peer_count);
    printf("leases: %zu\n", state->lease_count);
    printf("routes: %zu\n", state->route_count);
    printf("mutation: %s\n", state->mutation_enabled ? "enabled" : "disabled");
    return 0;
}
