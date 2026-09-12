// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <synapse/core.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STATE_SCHEMA "synapse.continuity.state/v1"
#define STATE_SUBDIR "synapse-continuity/state.json"
#define SOCKET_SUBDIR "synapse-continuity/continuity.sock"
#define STATE_BUFFER 16384U

typedef struct {
    char *p;
    size_t cap;
} json_builder;

static int json_builder_append(json_builder *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b->p, b->cap, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= b->cap) return -1;
    b->p += n;
    b->cap -= (size_t)n;
    return 0;
}

static void json_string_field(const char *key, const char *value) {
    synapse_json_string(stdout, key);
    fputc(':', stdout);
    synapse_json_string(stdout, value);
}

static const char *json_str(const char *s, const char *key, char *out, size_t cap) {
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\":\"", key);
    const char *v = strstr(s, pattern);
    if (!v) return NULL;
    v += strlen(pattern);
    const char *e = strchr(v, '"');
    if (!e) return NULL;
    size_t n = (size_t)(e - v);
    if (n >= cap) return NULL;
    memcpy(out, v, n);
    out[n] = '\0';
    return e + 1;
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

int continuity_pending_path(char *buf, size_t cap, const char *token) {
    if (!buf || !token || cap == 0) return -1;
    char state_path[SYNAPSE_PATH_MAX];
    if (continuity_state_path(state_path, sizeof(state_path)) != 0) return -1;
    const char *slash = strrchr(state_path, '/');
    if (!slash) return -1;
    size_t dir_len = (size_t)(slash - state_path);
    if (snprintf(buf, cap, "%.*s/transfers/%s.payload", (int)dir_len, state_path, token) < 0) return -1;
    return 0;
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
    char buf[STATE_BUFFER];
    json_builder b = {.p = buf, .cap = sizeof(buf)};
    if (json_builder_append(&b, "{\"schema\":\"%s\",\"revision\":%llu,\"mutationEnabled\":%s,",
                            STATE_SCHEMA, (unsigned long long)state->revision,
                            state->mutation_enabled ? "true" : "false") != 0)
        return -1;

    if (json_builder_append(&b, "\"peers\":[") != 0) return -1;
    for (size_t i = 0; i < state->peer_count; i++) {
        if (i && json_builder_append(&b, ",") != 0) return -1;
        if (json_builder_append(&b, "{\"id\":\"%s\",\"fingerprint\":\"%s\",\"display\":\"%s\"}",
                                state->peers[i].peer_id, state->peers[i].fingerprint, state->peers[i].display) != 0)
            return -1;
    }

    if (json_builder_append(&b, "],\"leases\":[") != 0) return -1;
    for (size_t i = 0; i < state->lease_count; i++) {
        if (i && json_builder_append(&b, ",") != 0) return -1;
        if (json_builder_append(&b, "{\"peer\":\"%s\",\"capability\":\"%s\",\"adapter\":\"%s\",\"direction\":\"%s\","
                                "\"originProven\":%s,\"revision\":%llu}",
                                state->leases[i].peer_id, state->leases[i].capability, state->leases[i].adapter,
                                state->leases[i].direction, state->leases[i].origin_proven ? "true" : "false",
                                (unsigned long long)state->leases[i].revision) != 0)
            return -1;
    }

    if (json_builder_append(&b, "],\"plans\":[") != 0) return -1;
    for (size_t i = 0; i < state->plan_count; i++) {
        if (i && json_builder_append(&b, ",") != 0) return -1;
        if (json_builder_append(&b, "{\"id\":\"%s\",\"peer\":\"%s\",\"capability\":\"%s\",\"adapter\":\"%s\","
                                "\"direction\":\"%s\",\"originProven\":%s,\"revision\":%llu,\"applied\":%s,"
                                "\"expiresAt\":%llu}",
                                state->plans[i].id, state->plans[i].peer, state->plans[i].capability,
                                state->plans[i].adapter, state->plans[i].direction,
                                state->plans[i].origin_proven ? "true" : "false",
                                (unsigned long long)state->plans[i].revision,
                                state->plans[i].applied ? "true" : "false",
                                (unsigned long long)state->plans[i].expires_at) != 0)
            return -1;
    }

    if (json_builder_append(&b, "],\"transfers\":[") != 0) return -1;
    for (size_t i = 0; i < state->transfer_count; i++) {
        if (i && json_builder_append(&b, ",") != 0) return -1;
        if (json_builder_append(&b, "{\"id\":\"%s\",\"peer\":\"%s\",\"mime\":\"%s\",\"bytes\":%llu,\"path\":\"%s\"}",
                                state->transfers[i].id, state->transfers[i].peer, state->transfers[i].mime,
                                (unsigned long long)state->transfers[i].bytes, state->transfers[i].path) != 0)
            return -1;
    }

    if (json_builder_append(&b, "],\"routes\":[]}\n") != 0) return -1;
    return synapse_atomic_write(path, buf, (size_t)(b.p - buf), 0600);
}

int continuity_state_load(continuity_state *state, const char *path) {
    if (access(path, F_OK) != 0) return 0; /* absent -> default empty state */

    memset(state, 0, sizeof(*state));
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

    /* peers */
    const char *ps = strstr(text, "\"peers\":[");
    if (ps) {
        const char *p = ps + 9;
        const char *p_end = strchr(p, ']');
        while (state->peer_count < CONTINUITY_STATE_MAX_PEERS && p < p_end) {
            const char *lb = strchr(p, '{');
            if (!lb || lb > p_end) break;
            const char *le = strchr(lb, '}');
            if (!le || le > p_end) break;
            continuity_peer *peer = &state->peers[state->peer_count];
            if (!json_str(lb, "id", peer->peer_id, sizeof(peer->peer_id))) break;
            if (!json_str(lb, "fingerprint", peer->fingerprint, sizeof(peer->fingerprint))) break;
            if (!json_str(lb, "display", peer->display, sizeof(peer->display))) break;
            state->peer_count++;
            p = le + 1;
        }
    }

    /* leases */
    const char *ls = strstr(text, "\"leases\":[");
    if (ls) {
        const char *p = ls + 10;
        const char *le_end = strchr(p, ']');
        while (state->lease_count < CONTINUITY_STATE_MAX_LEASES && p < le_end) {
            const char *lb = strchr(p, '{');
            if (!lb || lb > le_end) break;
            const char *le = strchr(lb, '}');
            if (!le || le > le_end) break;
            continuity_lease *lease = &state->leases[state->lease_count];
            if (!json_str(lb, "peer", lease->peer_id, sizeof(lease->peer_id))) break;
            if (!json_str(lb, "capability", lease->capability, sizeof(lease->capability))) break;
            if (!json_str(lb, "adapter", lease->adapter, sizeof(lease->adapter))) break;
            if (!json_str(lb, "direction", lease->direction, sizeof(lease->direction))) break;
            const char *op = strstr(lb, "\"originProven\":");
            if (op) lease->origin_proven = strncmp(op + 15, "true", 4) == 0;
            const char *rev = strstr(lb, "\"revision\":");
            if (rev) lease->revision = (uint64_t)strtoull(rev + 11, NULL, 10);
            state->lease_count++;
            p = le + 1;
        }
    }

    /* plans */
    const char *pl = strstr(text, "\"plans\":[");
    if (pl) {
        const char *p = pl + 9;
        const char *pl_end = strchr(p, ']');
        while (state->plan_count < CONTINUITY_STATE_MAX_PLANS && p < pl_end) {
            const char *lb = strchr(p, '{');
            if (!lb || lb > pl_end) break;
            const char *le = strchr(lb, '}');
            if (!le || le > pl_end) break;
            continuity_plan *plan = &state->plans[state->plan_count];
            if (!json_str(lb, "id", plan->id, sizeof(plan->id))) break;
            if (!json_str(lb, "peer", plan->peer, sizeof(plan->peer))) break;
            if (!json_str(lb, "capability", plan->capability, sizeof(plan->capability))) break;
            if (!json_str(lb, "adapter", plan->adapter, sizeof(plan->adapter))) break;
            if (!json_str(lb, "direction", plan->direction, sizeof(plan->direction))) break;
            const char *op = strstr(lb, "\"originProven\":");
            if (op) plan->origin_proven = strncmp(op + 15, "true", 4) == 0;
            const char *rev = strstr(lb, "\"revision\":");
            if (rev) plan->revision = (uint64_t)strtoull(rev + 11, NULL, 10);
            const char *ap = strstr(lb, "\"applied\":");
            if (ap) plan->applied = strncmp(ap + 10, "true", 4) == 0;
            const char *ex = strstr(lb, "\"expiresAt\":");
            if (ex) plan->expires_at = (uint64_t)strtoull(ex + 12, NULL, 10);
            state->plan_count++;
            p = le + 1;
        }
    }

    /* transfers */
    const char *tr = strstr(text, "\"transfers\":[");
    if (tr) {
        const char *p = tr + 13;
        const char *tr_end = strchr(p, ']');
        while (state->transfer_count < CONTINUITY_STATE_MAX_TRANSFERS && p < tr_end) {
            const char *lb = strchr(p, '{');
            if (!lb || lb > tr_end) break;
            const char *le = strchr(lb, '}');
            if (!le || le > tr_end) break;
            continuity_transfer *trx = &state->transfers[state->transfer_count];
            if (!json_str(lb, "id", trx->id, sizeof(trx->id))) break;
            if (!json_str(lb, "peer", trx->peer, sizeof(trx->peer))) break;
            if (!json_str(lb, "mime", trx->mime, sizeof(trx->mime))) break;
            const char *by = strstr(lb, "\"bytes\":");
            if (by) trx->bytes = (uint64_t)strtoull(by + 8, NULL, 10);
            if (!json_str(lb, "path", trx->path, sizeof(trx->path))) break;
            state->transfer_count++;
            p = le + 1;
        }
    }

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

int continuity_state_sync_peers(continuity_state *state, const continuity_peer_discovery *discovery) {
    if (!state || !discovery) return -1;
    state->peer_count = 0;
    for (size_t i = 0; i < discovery->count && i < CONTINUITY_STATE_MAX_PEERS; i++) {
        continuity_peer *peer = &state->peers[state->peer_count++];
        snprintf(peer->peer_id, sizeof(peer->peer_id), "%s", discovery->peers[i].peer_id);
        snprintf(peer->display, sizeof(peer->display), "%s", discovery->peers[i].display);
        peer->fingerprint[0] = '\0'; /* opaque id only; no verified fingerprint */
    }
    return 0;
}

int continuity_state_add_transfer(continuity_state *state, const char *id, const char *peer, const char *mime,
                                  uint64_t bytes, const char *path) {
    if (!state || !id || !peer || !path) return -1;
    if (state->transfer_count >= CONTINUITY_STATE_MAX_TRANSFERS) return -1;
    continuity_transfer *trx = &state->transfers[state->transfer_count];
    snprintf(trx->id, sizeof(trx->id), "%s", id);
    snprintf(trx->peer, sizeof(trx->peer), "%s", peer);
    snprintf(trx->mime, sizeof(trx->mime), "%s", mime ? mime : "");
    trx->bytes = bytes;
    snprintf(trx->path, sizeof(trx->path), "%s", path);
    state->transfer_count++;
    return 0;
}

int continuity_state_find_transfer(const continuity_state *state, const char *id, continuity_transfer *out) {
    if (!state || !id || !out) return -1;
    for (size_t i = 0; i < state->transfer_count; i++) {
        if (strcmp(state->transfers[i].id, id) == 0) {
            *out = state->transfers[i];
            return 0;
        }
    }
    return -1;
}

int continuity_state_remove_transfer(continuity_state *state, const char *id) {
    if (!state || !id) return -1;
    for (size_t i = 0; i < state->transfer_count; i++) {
        if (strcmp(state->transfers[i].id, id) == 0) {
            memmove(&state->transfers[i], &state->transfers[i + 1],
                    (state->transfer_count - i - 1) * sizeof(continuity_transfer));
            state->transfer_count--;
            return 0;
        }
    }
    return -1;
}

int continuity_print_state(const continuity_state *state, output_format format) {
    if (!state) return -1;
    if (format == OUTPUT_JSON) {
        fputc('{', stdout);
        json_string_field("schema", STATE_SCHEMA);
        fputs(",\"revision\":", stdout);
        fprintf(stdout, "%llu", (unsigned long long)state->revision);
        fputs(",\"peers\":[", stdout);
        for (size_t i = 0; i < state->peer_count; i++) {
            if (i) fputc(',', stdout);
            printf("{\"id\":\"%s\",\"fingerprint\":\"%s\",\"display\":\"%s\"}", state->peers[i].peer_id,
                   state->peers[i].fingerprint, state->peers[i].display);
        }
        fputs("],\"leases\":[", stdout);
        for (size_t i = 0; i < state->lease_count; i++) {
            if (i) fputc(',', stdout);
            printf("{\"peer\":\"%s\",\"capability\":\"%s\",\"adapter\":\"%s\",\"direction\":\"%s\","
                   "\"originProven\":%s,\"revision\":%llu}",
                   state->leases[i].peer_id, state->leases[i].capability, state->leases[i].adapter,
                   state->leases[i].direction, state->leases[i].origin_proven ? "true" : "false",
                   (unsigned long long)state->leases[i].revision);
        }
        fputs("],\"routes\":[],\"mutationEnabled\":", stdout);
        fputs(state->mutation_enabled ? "true" : "false", stdout);
        fputs("}\n", stdout);
        return 0;
    }

    printf("state: %s\n", STATE_SCHEMA);
    printf("revision: %llu\n", (unsigned long long)state->revision);
    printf("peers: %zu\n", state->peer_count);
    printf("leases: %zu\n", state->lease_count);
    printf("plans: %zu\n", state->plan_count);
    printf("routes: %zu\n", state->route_count);
    printf("transfers: %zu\n", state->transfer_count);
    printf("mutation: %s\n", state->mutation_enabled ? "enabled" : "disabled");
    return 0;
}
