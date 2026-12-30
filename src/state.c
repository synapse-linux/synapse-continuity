// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"
#include "peer_suite.h"

#include <synapse/core.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define STATE_SCHEMA "synapse.continuity.state/v1"
#define STATE_SUBDIR "synapse-continuity/state.json"
#define SOCKET_SUBDIR "synapse-continuity/continuity.sock"
/* Escaping can double a hostile string, and each record carries a bounded
 * SYNAPSE_PATH_MAX path. Budget for the worst case of every array at its
 * configured maximum instead of failing closed on a legal but long document. */
#define STATE_BUFFER 524288U

typedef struct {
    char *p;
    size_t cap;
} json_builder;

/* The builder is printf-shaped, so it is declared as such: without the
 * attribute the compiler cannot check the variadic arguments, and an integer
 * passed for a %s conversion is a crash at runtime rather than a build
 * failure. */
__attribute__((format(printf, 2, 3))) static int
json_builder_append(json_builder *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b->p, b->cap, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= b->cap) return -1;
    b->p += n;
    b->cap -= (size_t)n;
    return 0;
}

/* Every value written into a contract document may come from an untrusted
 * source (peer names, mDNS hostnames, transport device ids, remote peer ids).
 * Escape through the pinned core helper so a hostile string can never break
 * the JSON document or the emitted contract. */
static int json_builder_append_string(json_builder *b, const char *value) {
    char *mem = NULL;
    size_t mem_len = 0;
    FILE *stream = open_memstream(&mem, &mem_len);
    if (!stream) return -1;
    synapse_json_string(stream, value ? value : "");
    if (fclose(stream) != 0 || !mem) {
        free(mem);
        return -1;
    }
    int rc = json_builder_append(b, "%.*s", (int)mem_len, mem);
    free(mem);
    return rc;
}

static int json_builder_field(json_builder *b, const char *key, const char *value) {
    if (json_builder_append(b, "\"%s\":", key) != 0) return -1;
    return json_builder_append_string(b, value);
}

static int json_string_field(const char *key, const char *value) {
    synapse_json_string(stdout, key);
    fputc(':', stdout);
    synapse_json_string(stdout, value);
    return 0;
}

static void print_string_field(const char *key, const char *value) {
    json_string_field(key, value);
}

static int json_unescape(const char *src, size_t len, char *out, size_t cap) {
    size_t written = 0;
    for (size_t i = 0; i < len;) {
        char ch = src[i];
        if (ch == '\\' && i + 1 < len) {
            char next = src[++i];
            char decoded = '\0';
            switch (next) {
            case '"': decoded = '"'; break;
            case '\\': decoded = '\\'; break;
            case '/': decoded = '/'; break;
            case 'b': decoded = '\b'; break;
            case 'f': decoded = '\f'; break;
            case 'n': decoded = '\n'; break;
            case 'r': decoded = '\r'; break;
            case 't': decoded = '\t'; break;
            case 'u': {
                /* The pinned core escapes every control byte as \u00xx. */
                if (i + 4 >= len) return -1;
                unsigned value = 0;
                for (size_t k = 1; k <= 4; k++) {
                    char digit = src[i + k];
                    unsigned base = (digit >= '0' && digit <= '9') ? (unsigned)(digit - '0')
                                  : (digit >= 'a' && digit <= 'f') ? (unsigned)(digit - 'a' + 10)
                                  : (digit >= 'A' && digit <= 'F') ? (unsigned)(digit - 'A' + 10)
                                  : 256u;
                    if (base > 255u) return -1;
                    value = (value << 4) | base;
                }
                i += 4;
                if (value > 0x7fu) return -1;
                decoded = (char)value;
                break;
            }
            default: return -1; /* unknown escape fails closed */
            }
            i++;
            if (decoded == '\0') continue;
            if (written >= cap - 1) return -1;
            out[written++] = decoded;
            continue;
        }
        if (written >= cap - 1) return -1;
        out[written++] = ch;
        i++;
    }
    out[written] = '\0';
    return 0;
}

static const char *json_str(const char *s, const char *end, const char *key, char *out, size_t cap) {
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    /* Bound the search to the current object so a record that lacks a field
     * can never borrow a value from a later record of the same document. */
    size_t span = (end && end > s) ? (size_t)(end - s) : strlen(s);
    char scope[4200];
    if (span >= sizeof(scope)) span = sizeof(scope) - 1;
    memcpy(scope, s, span);
    scope[span] = '\0';
    const char *hit = strstr(scope, pattern);
    if (!hit) return NULL;
    size_t offset = (size_t)(hit - scope) + strlen(pattern);
    if (offset >= span || s[offset] != '"') return NULL;
    const char *v = s + offset + 1;
    const char *cursor = v;
    while (cursor < s + span && *cursor && *cursor != '"') {
        if (*cursor == '\\' && cursor[1]) cursor += 2;
        else cursor++;
    }
    if (cursor > s + span || cursor >= end || *cursor != '"') return NULL;
    if (json_unescape(v, (size_t)(cursor - v), out, cap) != 0) return NULL;
    return cursor + 1;
}

int continuity_state_path(char *buf, size_t cap) {
    if (!buf || cap == 0) return -1;
    const char *override = getenv(SYNAPSE_STATE_DIR_ENV);
    if (override && override[0] == '/') {
        if (strnlen(override, SYNAPSE_PATH_MAX) >= SYNAPSE_PATH_MAX) return -1;
        if (snprintf(buf, cap, "%s/state.json", override) < 0) return -1;
        return 0;
    }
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
    const char *override = getenv(SYNAPSE_SOCKET_ENV);
    if (override && override[0] == '/') {
        if (strnlen(override, SYNAPSE_PATH_MAX) >= SYNAPSE_PATH_MAX) return -1;
        if (snprintf(buf, cap, "%s", override) < 0) return -1;
        return 0;
    }
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime && runtime[0] == '/' && strnlen(runtime, SYNAPSE_PATH_MAX) < SYNAPSE_PATH_MAX) {
        if (snprintf(buf, cap, "%s/%s", runtime, SOCKET_SUBDIR) < 0) return -1;
        return 0;
    }
    return -1;
}

int continuity_state_save(const continuity_state *state, const char *path) {
    if (!state || !path) return -1;
    char *buffer = malloc(STATE_BUFFER);
    if (!buffer) return -1;
    json_builder b = {.p = buffer, .cap = STATE_BUFFER};
    int rc = 0;

    if (json_builder_append(&b, "{\"schema\":\"%s\",", STATE_SCHEMA) != 0) rc = -1;
    if (rc == 0 && json_builder_append(&b, "\"revision\":%llu,\"mutationEnabled\":%s,",
                                       (unsigned long long)state->revision,
                                       state->mutation_enabled ? "true" : "false") != 0)
        rc = -1;

    if (rc == 0 && json_builder_append(&b, "\"peers\":[") != 0) rc = -1;
    for (size_t i = 0; rc == 0 && i < state->peer_count; i++) {
        const continuity_peer *peer = &state->peers[i];
        if (i && json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_append(&b, "{") != 0) rc = -1;
        else if (json_builder_field(&b, "id", peer->peer_id) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "fingerprint", peer->fingerprint) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "display", peer->display) != 0) rc = -1;
        else if (json_builder_append(&b, "}") != 0) rc = -1;
    }

    if (rc == 0 && json_builder_append(&b, "],\"leases\":[") != 0) rc = -1;
    for (size_t i = 0; rc == 0 && i < state->lease_count; i++) {
        const continuity_lease *lease = &state->leases[i];
        if (i && json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_append(&b, "{") != 0) rc = -1;
        else if (json_builder_field(&b, "peer", lease->peer_id) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "capability", lease->capability) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "adapter", lease->adapter) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "direction", lease->direction) != 0) rc = -1;
        else if (json_builder_append(&b, ",\"originProven\":%s,\"revision\":%llu}",
                                    lease->origin_proven ? "true" : "false",
                                    (unsigned long long)lease->revision) != 0)
            rc = -1;
    }

    if (rc == 0 && json_builder_append(&b, "],\"plans\":[") != 0) rc = -1;
    for (size_t i = 0; rc == 0 && i < state->plan_count; i++) {
        const continuity_plan *plan = &state->plans[i];
        if (i && json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_append(&b, "{") != 0) rc = -1;
        else if (json_builder_field(&b, "id", plan->id) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "peer", plan->peer) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "capability", plan->capability) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "adapter", plan->adapter) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "direction", plan->direction) != 0) rc = -1;
        else if (json_builder_append(&b, ",\"originProven\":%s,\"revision\":%llu,\"applied\":%s,\"expiresAt\":%llu}",
                                    plan->origin_proven ? "true" : "false",
                                    (unsigned long long)plan->revision, plan->applied ? "true" : "false",
                                    (unsigned long long)plan->expires_at) != 0)
            rc = -1;
    }

    if (rc == 0 && json_builder_append(&b, "],\"transfers\":[") != 0) rc = -1;
    for (size_t i = 0; rc == 0 && i < state->transfer_count; i++) {
        const continuity_transfer *trx = &state->transfers[i];
        if (i && json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_append(&b, "{") != 0) rc = -1;
        else if (json_builder_field(&b, "id", trx->id) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "peer", trx->peer) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "mime", trx->mime) != 0) rc = -1;
        else if (json_builder_append(&b, ",\"bytes\":%llu,", (unsigned long long)trx->bytes) != 0) rc = -1;
        else if (json_builder_field(&b, "path", trx->path) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "fileName", trx->file_name) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "sha256", trx->sha256) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_append(&b, "\"originProven\":%s", trx->origin_proven ? "true" : "false") != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "trust", trx->trust[0] ? trx->trust : "unattested") != 0) rc = -1;
        else if (json_builder_append(&b, "}") != 0) rc = -1;
    }

    if (rc == 0 && json_builder_append(&b, "],\"messages\":[") != 0) rc = -1;
    for (size_t i = 0; rc == 0 && i < state->message_count; i++) {
        const continuity_message *msg = &state->messages[i];
        if (i && json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_append(&b, "{") != 0) rc = -1;
        else if (json_builder_field(&b, "id", msg->id) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "peer", msg->peer) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "kind", msg->kind) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "title", msg->title) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "body", msg->body) != 0) rc = -1;
        else if (json_builder_append(&b, ",\"bytes\":%llu,", (unsigned long long)msg->bytes) != 0) rc = -1;
        else if (json_builder_append(&b, "\"originProven\":%s", msg->origin_proven ? "true" : "false") != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "trust", msg->trust[0] ? msg->trust : "unattested") != 0) rc = -1;
        else if (json_builder_append(&b, ",\"notifiedAt\":%llu,\"notifyId\":%u",
                                     (unsigned long long)msg->notified_at,
                                     (unsigned)msg->notify_id) != 0) rc = -1;
        else if (json_builder_append(&b, "}") != 0) rc = -1;
    }

    if (rc == 0 && json_builder_append(&b, "],\"peerStatus\":[") != 0) rc = -1;
    for (size_t i = 0; rc == 0 && i < state->peer_status_count; i++) {
        const continuity_peer_status *rep = &state->peer_status[i];
        if (i && json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_append(&b, "{") != 0) rc = -1;
        else if (json_builder_field(&b, "peer", rep->peer) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "hostname", rep->hostname) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "os", rep->os) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "osVersion", rep->os_version) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "kernel", rep->kernel) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "arch", rep->arch) != 0) rc = -1;
        else if (json_builder_append(&b, ",") != 0) rc = -1;
        else if (json_builder_field(&b, "batteryStatus", rep->battery_status) != 0) rc = -1;
        else if (json_builder_append(&b, ",\"batteryPercent\":%d,", rep->battery_percent) != 0) rc = -1;
        else if (json_builder_append(&b, "\"acOnline\":%s,",
                                     rep->ac_online < 0 ? "null" : (rep->ac_online ? "true" : "false")) != 0)
            rc = -1;
        else if (json_builder_append(&b, "\"uptimeSeconds\":%llu,",
                                     (unsigned long long)rep->uptime_seconds) != 0) rc = -1;
        else if (json_builder_append(&b, "\"memTotalKb\":%llu,",
                                     (unsigned long long)rep->mem_total_kb) != 0) rc = -1;
        else if (json_builder_append(&b, "\"memAvailableKb\":%llu,",
                                     (unsigned long long)rep->mem_available_kb) != 0) rc = -1;
        else if (json_builder_append(&b, "\"reportedAt\":%llu,",
                                     (unsigned long long)rep->reported_at) != 0) rc = -1;
        else if (json_builder_append(&b, "\"originProven\":%s,",
                                     rep->origin_proven ? "true" : "false") != 0) rc = -1;
        else if (json_builder_field(&b, "trust", rep->trust[0] ? rep->trust : "unattested") != 0) rc = -1;
        else if (json_builder_append(&b, "}") != 0) rc = -1;
    }

    if (rc == 0 && json_builder_append(&b, "],\"routes\":[]}\n") != 0) rc = -1;
    if (rc == 0)
        rc = synapse_atomic_write(path, buffer, (size_t)(b.p - buffer), 0600);
    free(buffer);
    return rc;
}

int continuity_state_bump_revision(continuity_state *state) {
    if (!state) return -1;
    state->revision += 1;
    return 0;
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
    /* \"revision\": is eleven bytes; skipping ten lands on the closing quote. */
    if (revision) state->revision = (uint64_t)strtoull(revision + 11, NULL, 10);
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
            if (!json_str(lb, le, "id", peer->peer_id, sizeof(peer->peer_id))) break;
            if (!json_str(lb, le, "fingerprint", peer->fingerprint, sizeof(peer->fingerprint))) break;
            if (!json_str(lb, le, "display", peer->display, sizeof(peer->display))) break;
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
            if (!json_str(lb, le, "peer", lease->peer_id, sizeof(lease->peer_id))) break;
            if (!json_str(lb, le, "capability", lease->capability, sizeof(lease->capability))) break;
            if (!json_str(lb, le, "adapter", lease->adapter, sizeof(lease->adapter))) break;
            if (!json_str(lb, le, "direction", lease->direction, sizeof(lease->direction))) break;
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
            if (!json_str(lb, le, "id", plan->id, sizeof(plan->id))) break;
            if (!json_str(lb, le, "peer", plan->peer, sizeof(plan->peer))) break;
            if (!json_str(lb, le, "capability", plan->capability, sizeof(plan->capability))) break;
            if (!json_str(lb, le, "adapter", plan->adapter, sizeof(plan->adapter))) break;
            if (!json_str(lb, le, "direction", plan->direction, sizeof(plan->direction))) break;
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
    trx->origin_proven = false;
    snprintf(trx->trust, sizeof(trx->trust), "%s", "unattested");
            if (!json_str(lb, le, "id", trx->id, sizeof(trx->id))) break;
            if (!json_str(lb, le, "peer", trx->peer, sizeof(trx->peer))) break;
            if (!json_str(lb, le, "mime", trx->mime, sizeof(trx->mime))) break;
            const char *by = strstr(lb, "\"bytes\":");
            if (by) trx->bytes = (uint64_t)strtoull(by + 8, NULL, 10);
            if (!json_str(lb, le, "path", trx->path, sizeof(trx->path))) break;
            trx->file_name[0] = '\0';
            trx->sha256[0] = '\0';
            (void)json_str(lb, le, "fileName", trx->file_name, sizeof(trx->file_name));
            (void)json_str(lb, le, "sha256", trx->sha256, sizeof(trx->sha256));
            trx->origin_proven = false;
            {
                const char *op = strstr(lb, "\"originProven\":true");
                if (op && op < le) trx->origin_proven = true;
            }
            if (!json_str(lb, le, "trust", trx->trust, sizeof(trx->trust))) {
                /* A document written before this field existed is still a
                 * valid document; the honest default is unattested. */
                snprintf(trx->trust, sizeof(trx->trust), "%s", "unattested");
            }
            state->transfer_count++;
            p = le + 1;
        }
    }

    /* messages */
    const char *ms = strstr(text, "\"messages\":[");
    if (ms) {
        const char *p = ms + 12;
        const char *ms_end = strchr(p, ']');
        while (ms_end && state->message_count < CONTINUITY_STATE_MAX_MESSAGES && p < ms_end) {
            const char *lb = strchr(p, '{');
            if (!lb || lb > ms_end) break;
            const char *le = strchr(lb, '}');
            if (!le || le > ms_end) break;
            continuity_message *msg = &state->messages[state->message_count];
            memset(msg, 0, sizeof(*msg));
            snprintf(msg->trust, sizeof(msg->trust), "%s", "unattested");
            if (!json_str(lb, le, "id", msg->id, sizeof(msg->id))) break;
            if (!json_str(lb, le, "peer", msg->peer, sizeof(msg->peer))) break;
            if (!json_str(lb, le, "kind", msg->kind, sizeof(msg->kind))) break;
            if (!json_str(lb, le, "title", msg->title, sizeof(msg->title))) break;
            if (!json_str(lb, le, "body", msg->body, sizeof(msg->body))) break;
            const char *by = strstr(lb, "\"bytes\":");
            if (by && by < le) msg->bytes = (uint64_t)strtoull(by + 8, NULL, 10);
            {
                const char *op = strstr(lb, "\"originProven\":true");
                if (op && op < le) msg->origin_proven = true;
            }
            if (!json_str(lb, le, "trust", msg->trust, sizeof(msg->trust)))
                snprintf(msg->trust, sizeof(msg->trust), "%s", "unattested");
            {
                const char *na = strstr(lb, "\"notifiedAt\":");
                if (na && na < le)
                    msg->notified_at = (uint64_t)strtoull(na + strlen("\"notifiedAt\":"), NULL, 10);
                const char *ni = strstr(lb, "\"notifyId\":");
                if (ni && ni < le)
                    msg->notify_id = (uint32_t)strtoul(ni + strlen("\"notifyId\":"), NULL, 10);
            }
            state->message_count++;
            p = le + 1;
        }
    }

    /* peer status reports */
    const char *ps_rep = strstr(text, "\"peerStatus\":[");
    if (ps_rep) {
        const char *p = ps_rep + 14;
        const char *ps_end = strchr(p, ']');
        while (ps_end && state->peer_status_count < CONTINUITY_STATE_MAX_PEER_STATUS && p < ps_end) {
            const char *lb = strchr(p, '{');
            if (!lb || lb > ps_end) break;
            const char *le = strchr(lb, '}');
            if (!le || le > ps_end) break;
            continuity_peer_status *rep = &state->peer_status[state->peer_status_count];
            memset(rep, 0, sizeof(*rep));
            rep->battery_percent = -1;
            rep->ac_online = -1;
            snprintf(rep->trust, sizeof(rep->trust), "%s", "unattested");
            if (!json_str(lb, le, "peer", rep->peer, sizeof(rep->peer))) break;
            if (!json_str(lb, le, "hostname", rep->hostname, sizeof(rep->hostname))) break;
            if (!json_str(lb, le, "os", rep->os, sizeof(rep->os))) break;
            if (!json_str(lb, le, "osVersion", rep->os_version, sizeof(rep->os_version))) break;
            if (!json_str(lb, le, "kernel", rep->kernel, sizeof(rep->kernel))) break;
            if (!json_str(lb, le, "arch", rep->arch, sizeof(rep->arch))) break;
            if (!json_str(lb, le, "batteryStatus", rep->battery_status,
                          sizeof(rep->battery_status))) break;
/* The needle length is taken from the key itself instead of being counted by
 * hand: an off-by-one there silently reads the colon as a number and stores
 * zero, which a status report would present as a real value. */
#define LOAD_NUM(field, conv)                                                       \
    do {                                                                           \
        const char *f = strstr(lb, field);                                          \
        if (f && f < le) rep->conv = (uint64_t)strtoull(f + strlen(field), NULL, 10); \
    } while (0)
            LOAD_NUM("\"batteryPercent\":", battery_percent);
            LOAD_NUM("\"uptimeSeconds\":", uptime_seconds);
            LOAD_NUM("\"memTotalKb\":", mem_total_kb);
            LOAD_NUM("\"memAvailableKb\":", mem_available_kb);
            LOAD_NUM("\"reportedAt\":", reported_at);
#undef LOAD_NUM
            {
                const char *ap = strstr(lb, "\"acOnline\":");
                if (ap && ap < le) {
                    const char *tok = ap + strlen("\"acOnline\":");
                    if (strncmp(tok, "true", 4) == 0) rep->ac_online = 1;
                    else if (strncmp(tok, "false", 5) == 0) rep->ac_online = 0;
                    else rep->ac_online = -1; /* null or unreadable: unknown */
                }
            }
            {
                const char *op = strstr(lb, "\"originProven\":true");
                if (op && op < le) rep->origin_proven = true;
            }
            if (!json_str(lb, le, "trust", rep->trust, sizeof(rep->trust)))
                snprintf(rep->trust, sizeof(rep->trust), "%s", "unattested");
            state->peer_status_count++;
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
    /* Merge, never wipe. A transient discovery failure (no session bus, no
     * avahi reply) must not destroy peer identities that were learned before;
     * identity persistence is a product requirement, not a cache. */
    size_t added = 0;
    for (size_t i = 0; i < discovery->count; i++) {
        const continuity_peer_record *record = &discovery->peers[i];
        continuity_peer *existing = NULL;
        for (size_t k = 0; k < state->peer_count; k++) {
            if (strcmp(state->peers[k].peer_id, record->peer_id) == 0) {
                existing = &state->peers[k];
                break;
            }
        }
        if (existing) {
            snprintf(existing->display, sizeof(existing->display), "%s", record->display);
            continue;
        }
        if (state->peer_count >= CONTINUITY_STATE_MAX_PEERS) break;
        continuity_peer *peer = &state->peers[state->peer_count++];
        memset(peer, 0, sizeof(*peer));
        snprintf(peer->peer_id, sizeof(peer->peer_id), "%s", record->peer_id);
        snprintf(peer->display, sizeof(peer->display), "%s", record->display);
        peer->fingerprint[0] = '\0'; /* opaque id only; no verified fingerprint */
        added++;
    }
    if (added || discovery->count) continuity_state_bump_revision(state);
    return 0;
}

int continuity_state_add_transfer(continuity_state *state, const char *id, const char *peer, const char *mime,
                                  uint64_t bytes, const char *path) {
    if (!state || !id || !peer || !path) return -1;
    if (state->transfer_count >= CONTINUITY_STATE_MAX_TRANSFERS) return -1;
    continuity_transfer *trx = &state->transfers[state->transfer_count];
    memset(trx, 0, sizeof(*trx));
    snprintf(trx->id, sizeof(trx->id), "%s", id);
    snprintf(trx->peer, sizeof(trx->peer), "%s", peer);
    snprintf(trx->mime, sizeof(trx->mime), "%s", mime ? mime : "");
    trx->bytes = bytes;
    snprintf(trx->path, sizeof(trx->path), "%s", path);
    trx->origin_proven = false;
    snprintf(trx->trust, sizeof(trx->trust), "%s", "unattested");
    state->transfer_count++;
    continuity_state_bump_revision(state);
    return 0;
}

int continuity_state_add_transfer_attested(continuity_state *state, const char *id, const char *peer,
                                           const char *mime, uint64_t bytes, const char *path,
                                           bool origin_proven, const char *trust) {
    return continuity_state_add_transfer_meta(state, id, peer, mime, bytes, path,
                                              NULL, NULL, origin_proven, trust);
}

int continuity_state_add_transfer_meta(continuity_state *state, const char *id, const char *peer,
                                       const char *mime, uint64_t bytes, const char *path,
                                       const char *file_name, const char *sha256,
                                       bool origin_proven, const char *trust) {
    if (continuity_state_add_transfer(state, id, peer, mime, bytes, path) != 0) return -1;
    continuity_transfer *trx = &state->transfers[state->transfer_count - 1];
    if (file_name && file_name[0] && continuity_file_name_valid(file_name)) {
        snprintf(trx->file_name, sizeof(trx->file_name), "%s", file_name);
    }
    if (sha256 && sha256[0] && continuity_sha256_hex_valid(sha256)) {
        snprintf(trx->sha256, sizeof(trx->sha256), "%s", sha256);
    }
    trx->origin_proven = origin_proven;
    snprintf(trx->trust, sizeof(trx->trust), "%s",
             (origin_proven && trust && strcmp(trust, "verified") == 0) ? "verified" : "unattested");
    return 0;
}

int continuity_state_add_message(continuity_state *state, const char *id, const char *peer, const char *kind,
                                 const char *title, const char *body, uint64_t bytes, bool origin_proven,
                                 const char *trust) {
    if (!state || !id || !peer || !kind || !body) return -1;
    if (state->message_count >= CONTINUITY_STATE_MAX_MESSAGES) return -1;
    if (strnlen(body, CONTINUITY_MESSAGE_BODY_MAX + 1) > CONTINUITY_MESSAGE_BODY_MAX) return -1;
    continuity_message *msg = &state->messages[state->message_count];
    memset(msg, 0, sizeof(*msg));
    snprintf(msg->id, sizeof(msg->id), "%s", id);
    snprintf(msg->peer, sizeof(msg->peer), "%s", peer);
    snprintf(msg->kind, sizeof(msg->kind), "%s", kind);
    snprintf(msg->title, sizeof(msg->title), "%s", title ? title : "");
    snprintf(msg->body, sizeof(msg->body), "%s", body);
    msg->bytes = bytes;
    /* Origin honesty comes from the transport, never from the payload: an
     * unauthenticated peer cannot mark itself attested by writing fields. */
    msg->origin_proven = origin_proven;
    snprintf(msg->trust, sizeof(msg->trust), "%s",
             (trust && *trust) ? trust : "unattested");
    state->message_count++;
    continuity_state_bump_revision(state);
    return 0;
}

int continuity_state_mark_notified(continuity_state *state, const char *id, uint64_t when,
                                   uint32_t notify_id) {
    if (!state || !id) return -1;
    for (size_t i = 0; i < state->message_count; i++) {
        if (strcmp(state->messages[i].id, id) != 0) continue;
        state->messages[i].notified_at = when;
        state->messages[i].notify_id = notify_id;
        continuity_state_bump_revision(state);
        return 0;
    }
    return -1;
}

int continuity_state_find_message(const continuity_state *state, const char *id, continuity_message *out) {
    if (!state || !id || !out) return -1;
    for (size_t i = 0; i < state->message_count; i++) {
        if (strcmp(state->messages[i].id, id) == 0) {
            *out = state->messages[i];
            return 0;
        }
    }
    return -1;
}

int continuity_state_remove_message(continuity_state *state, const char *id) {
    if (!state || !id) return -1;
    for (size_t i = 0; i < state->message_count; i++) {
        if (strcmp(state->messages[i].id, id) == 0) {
            memmove(&state->messages[i], &state->messages[i + 1],
                    (state->message_count - i - 1) * sizeof(state->messages[0]));
            memset(&state->messages[state->message_count - 1], 0, sizeof(state->messages[0]));
            state->message_count--;
            continuity_state_bump_revision(state);
            return 0;
        }
    }
    return -1;
}

int continuity_state_put_peer_status(continuity_state *state, const continuity_device *report) {
    if (!state || !report || !continuity_peer_id_valid(report->peer)) return -1;
    /* One record per peer: a newer report replaces the older one instead of
     * accumulating history, because a status report describes the machine as
     * it is now. */
    for (size_t i = 0; i < state->peer_status_count; i++) {
        if (strcmp(state->peer_status[i].peer, report->peer) != 0) continue;
        /* A report replaces the older one only if it is at least as fresh.
         * Without this guard a replayed or zero-timestamped document could
         * downgrade a stored report to nothing, and the operator would see an
         * empty machine where a current one was. */
        if (report->reported_at < state->peer_status[i].reported_at) return -1;
        bool verified = report->origin_proven && strcmp(report->trust, "verified") == 0;
        state->peer_status[i] = *report;
        state->peer_status[i].origin_proven = verified;
        snprintf(state->peer_status[i].trust, sizeof(state->peer_status[i].trust), "%s",
                 verified ? "verified" : "unattested");
        continuity_state_bump_revision(state);
        return 0;
    }
    if (state->peer_status_count >= CONTINUITY_STATE_MAX_PEER_STATUS) return -1;
    bool verified = report->origin_proven && strcmp(report->trust, "verified") == 0;
    state->peer_status[state->peer_status_count++] = *report;
    state->peer_status[state->peer_status_count - 1].origin_proven = verified;
    snprintf(state->peer_status[state->peer_status_count - 1].trust,
             sizeof(state->peer_status[state->peer_status_count - 1].trust), "%s",
             verified ? "verified" : "unattested");
    continuity_state_bump_revision(state);
    return 0;
}

int continuity_state_find_peer_status(const continuity_state *state, const char *peer,
                                      continuity_device *out) {
    if (!state || !peer || !out) return -1;
    for (size_t i = 0; i < state->peer_status_count; i++) {
        if (strcmp(state->peer_status[i].peer, peer) == 0) {
            *out = state->peer_status[i];
            return 0;
        }
    }
    return -1;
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

/* Save a captured payload to an operator-chosen path. Saving is not consuming:
 * the pending record survives so the operator can still apply or discard the
 * transfer, and a partially written destination is removed rather than left as
 * a truncated file. The destination must not already exist. */
int continuity_transfer_save(const char *id, const char *dest, uint64_t *written_out, char *reason,
                             size_t reason_cap) {
#define SAVE_REASON(text) do { if (reason && reason_cap) snprintf(reason, reason_cap, "%s", (text)); return -1; } while (0)
    if (!id || !dest || !written_out) SAVE_REASON("invalid-arguments");
    *written_out = 0;
    size_t id_len = strnlen(id, 64);
    size_t dest_len = strnlen(dest, SYNAPSE_PATH_MAX);
    if (id_len == 0 || id_len >= 64 || strncmp(id, "transfer-", 9) != 0) SAVE_REASON("invalid-token");
    if (dest_len == 0 || dest_len >= SYNAPSE_PATH_MAX) SAVE_REASON("destination-invalid");

    char state_path[SYNAPSE_PATH_MAX];
    if (continuity_state_path(state_path, sizeof(state_path)) != 0) SAVE_REASON("state-path");
    continuity_state state;
    if (continuity_state_load_or_init(&state, state_path) != 0) SAVE_REASON("state-load");
    continuity_transfer trx;
    if (continuity_state_find_transfer(&state, id, &trx) != 0) SAVE_REASON("unknown-transfer");

    int src = open(trx.path, O_RDONLY | O_CLOEXEC);
    if (src < 0) SAVE_REASON("payload-unavailable");
    struct stat info;
    if (fstat(src, &info) != 0 || !S_ISREG(info.st_mode) || (uint64_t)info.st_size != trx.bytes) {
        close(src);
        SAVE_REASON("payload-size-mismatch");
    }
    if (trx.sha256[0]) {
        char actual_sha[CONTINUITY_SHA256_HEX_LEN] = "";
        if (continuity_fd_sha256_hex(src, trx.bytes, actual_sha) != 0 ||
            strcmp(actual_sha, trx.sha256) != 0) {
            close(src);
            SAVE_REASON("payload-sha256-mismatch");
        }
    }
    struct stat hint;
    if (stat(dest, &hint) == 0) {
        close(src);
        /* An existing directory or file is never overwritten by a capture. */
        SAVE_REASON("destination-exists");
    }

    int dst = open(dest, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (dst < 0) {
        close(src);
        SAVE_REASON("destination-open");
    }
    uint8_t chunk[65536];
    ssize_t n;
    uint64_t written = 0;
    while ((n = read(src, chunk, sizeof(chunk))) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(dst, chunk + off, (size_t)(n - off));
            if (w <= 0) {
                close(src);
                close(dst);
                unlink(dest);
                SAVE_REASON("destination-write");
            }
            off += w;
        }
        written += (uint64_t)n;
    }
    close(src);
    if (n < 0 || written != trx.bytes) {
        close(dst);
        unlink(dest);
        SAVE_REASON("destination-truncated");
    }
    if (fsync(dst) != 0) {
        close(dst);
        unlink(dest);
        SAVE_REASON("destination-fsync");
    }
    if (close(dst) != 0) {
        unlink(dest);
        SAVE_REASON("destination-close");
    }
    *written_out = written;
    return 0;
#undef SAVE_REASON
}


int continuity_state_remove_transfer(continuity_state *state, const char *id) {
    if (!state || !id) return -1;
    for (size_t i = 0; i < state->transfer_count; i++) {
        if (strcmp(state->transfers[i].id, id) == 0) {
            memmove(&state->transfers[i], &state->transfers[i + 1],
                    (state->transfer_count - i - 1) * sizeof(continuity_transfer));
            state->transfer_count--;
            continuity_state_bump_revision(state);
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
        printf("%llu", (unsigned long long)state->revision);
        fputs(",\"peers\":[", stdout);
        for (size_t i = 0; i < state->peer_count; i++) {
            if (i) fputc(',', stdout);
            fputc('{', stdout);
            print_string_field("id", state->peers[i].peer_id);
            fputc(',', stdout);
            print_string_field("fingerprint", state->peers[i].fingerprint);
            fputc(',', stdout);
            print_string_field("display", state->peers[i].display);
            fputc('}', stdout);
        }
        fputs("],\"leases\":[", stdout);
        for (size_t i = 0; i < state->lease_count; i++) {
            if (i) fputc(',', stdout);
            fputc('{', stdout);
            print_string_field("peer", state->leases[i].peer_id);
            fputc(',', stdout);
            print_string_field("capability", state->leases[i].capability);
            fputc(',', stdout);
            print_string_field("adapter", state->leases[i].adapter);
            fputc(',', stdout);
            print_string_field("direction", state->leases[i].direction);
            printf(",\"originProven\":%s,\"revision\":%llu",
                   state->leases[i].origin_proven ? "true" : "false",
                   (unsigned long long)state->leases[i].revision);
            fputc('}', stdout);
        }
        fputs("],\"plans\":[", stdout);
        for (size_t i = 0; i < state->plan_count; i++) {
            if (i) fputc(',', stdout);
            fputc('{', stdout);
            print_string_field("id", state->plans[i].id);
            fputc(',', stdout);
            print_string_field("peer", state->plans[i].peer);
            fputc(',', stdout);
            print_string_field("capability", state->plans[i].capability);
            fputc(',', stdout);
            print_string_field("adapter", state->plans[i].adapter);
            fputc(',', stdout);
            print_string_field("direction", state->plans[i].direction);
            printf(",\"originProven\":%s,\"revision\":%llu,\"applied\":%s,\"expiresAt\":%llu",
                   state->plans[i].origin_proven ? "true" : "false",
                   (unsigned long long)state->plans[i].revision,
                   state->plans[i].applied ? "true" : "false",
                   (unsigned long long)state->plans[i].expires_at);
            fputc('}', stdout);
        }
        fputs("],\"transfers\":[", stdout);
        for (size_t i = 0; i < state->transfer_count; i++) {
            if (i) fputc(',', stdout);
            fputc('{', stdout);
            print_string_field("id", state->transfers[i].id);
            fputc(',', stdout);
            print_string_field("peer", state->transfers[i].peer);
            fputc(',', stdout);
            print_string_field("mime", state->transfers[i].mime);
            printf(",\"bytes\":%llu,", (unsigned long long)state->transfers[i].bytes);
            print_string_field("path", state->transfers[i].path);
            fputc('}', stdout);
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
