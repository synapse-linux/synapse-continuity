// SPDX-License-Identifier: MIT
// M13 (SYN-05): Optional First-Party Synapse Ecosystem Discovery and
// Consent-Gated Local AI / Automation Continuity Staging API.

#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#endif

#include "agent_automation_v1.h"
#include "pairing_grants.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <direct.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static void copy_trunc(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1U;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void json_esc(FILE *out, const char *s) {
    fputc('"', out);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
            if (*p == '"' || *p == '\\') {
                fputc('\\', out);
                fputc((int)*p, out);
            } else if (*p < 0x20U) {
                fprintf(out, "\\u%04x", (unsigned)*p);
            } else {
                fputc((int)*p, out);
            }
        }
    }
    fputc('"', out);
}

static bool mkdir_p_private(const char *dir) {
    if (!dir || !dir[0]) return false;
    char tmp[1024];
    size_t len = strlen(dir);
    if (len >= sizeof(tmp)) return false;
    memcpy(tmp, dir, len + 1U);
    for (size_t i = 1U; i < len; ++i) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
#if defined(_WIN32)
            if (i == 2U && tmp[1] == ':') continue;
#endif
            char saved = tmp[i];
            tmp[i] = '\0';
#if defined(_WIN32)
            (void)_mkdir(tmp);
#else
            (void)mkdir(tmp, 0700);
#endif
            tmp[i] = saved;
        }
    }
#if defined(_WIN32)
    (void)_mkdir(tmp);
    return true;
#else
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return false;
    (void)chmod(tmp, 0700);
    return true;
#endif
}

static bool probe_executable_in_path(const char *bin_name) {
    if (!bin_name || !bin_name[0]) return false;
    const char *path_env = getenv("SYNAPSE_CONTINUITY_INTEGRATION_PATH");
    if (!path_env) path_env = getenv("PATH");
    if (!path_env || !path_env[0]) return false;

#if defined(_WIN32)
    char exe_name[128];
    snprintf(exe_name, sizeof(exe_name), "%s.exe", bin_name);
    char found[MAX_PATH];
    return SearchPathA(path_env, exe_name, NULL, MAX_PATH, found, NULL) > 0;
#else
    const char *p = path_env;
    while (*p) {
        const char *sep = strchr(p, ':');
        size_t dlen = sep ? (size_t)(sep - p) : strlen(p);
        if (dlen > 0U && dlen < 900U) {
            char cand[1024];
            memcpy(cand, p, dlen);
            cand[dlen] = '/';
            size_t blen = strlen(bin_name);
            if (dlen + 1U + blen < sizeof(cand)) {
                memcpy(cand + dlen + 1U, bin_name, blen + 1U);
                if (access(cand, X_OK) == 0) return true;
            }
        }
        if (!sep) break;
        p = sep + 1;
    }
    return false;
#endif
}

size_t synapse_agent_probe_integrations(synapse_agent_integration out[SYNAPSE_AGENT_MAX_INTEGRATIONS]) {
    if (!out) return 0U;
    static const struct {
        const char *id;
        const char *app_id;
        const char *binary;
        const char *contract;
    } k_specs[SYNAPSE_AGENT_MAX_INTEGRATIONS] = {
        {"synapse-files", "org.synapse.files", "synapse-files", "synapse.continuity.file-stream/v2"},
        {"synapse-editor", "org.synapse.editor", "synapse-editor", "synapse.continuity.activity-handoff/v2"},
        {"synapse-doc", "org.synapse.doc", "synapse-doc", "synapse.continuity.activity-handoff/v2"},
        {"synapse-knowledge", "org.synapse.knowledge", "synapse-knowledge", "synapse.continuity.activity-handoff/v2"},
        {"synapse-settings", "org.synapse.settings", "synapse-settings", "synapse.graphical-plugin-manifest/v1"},
        {"synapse-download-manager", "org.synapse.sdm", "sdm", "synapse.continuity.file-stream/v2"}
    };

    for (size_t i = 0U; i < SYNAPSE_AGENT_MAX_INTEGRATIONS; ++i) {
        out[i].id = k_specs[i].id;
        out[i].app_id = k_specs[i].app_id;
        out[i].binary = k_specs[i].binary;
        out[i].contract = k_specs[i].contract;
        out[i].installed = probe_executable_in_path(k_specs[i].binary);
        out[i].optional = true;
    }
    return SYNAPSE_AGENT_MAX_INTEGRATIONS;
}

int synapse_agent_integrations_write_json(FILE *out,
                                          const synapse_agent_integration items[SYNAPSE_AGENT_MAX_INTEGRATIONS],
                                          size_t count) {
    if (!out || !items) return -1;
    size_t installed = 0U;
    for (size_t i = 0U; i < count; ++i) {
        if (items[i].installed) ++installed;
    }
    fputs("{\"schema\":", out);
    json_esc(out, SYNAPSE_AGENT_INTEGRATIONS_SCHEMA_V1);
    fprintf(out, ",\"suiteRequired\":false,\"total\":%zu,\"installed\":%zu,\"integrations\":[",
            count, installed);
    for (size_t i = 0U; i < count; ++i) {
        if (i > 0U) fputc(',', out);
        fputs("{\"id\":", out);
        json_esc(out, items[i].id);
        fputs(",\"appId\":", out);
        json_esc(out, items[i].app_id);
        fputs(",\"binary\":", out);
        json_esc(out, items[i].binary);
        fputs(",\"contract\":", out);
        json_esc(out, items[i].contract);
        fprintf(out, ",\"installed\":%s,\"optional\":%s}",
                items[i].installed ? "true" : "false",
                items[i].optional ? "true" : "false");
    }
    fputs("]}\n", out);
    return ferror(out) ? -1 : 0;
}

int synapse_agent_integrations_write_text(FILE *out,
                                          const synapse_agent_integration items[SYNAPSE_AGENT_MAX_INTEGRATIONS],
                                          size_t count) {
    if (!out || !items) return -1;
    fprintf(out, "Synapse Continuity Optional Ecosystem Integrations (suiteRequired=false)\n");
    for (size_t i = 0U; i < count; ++i) {
        fprintf(out, "  %-26s installed=%-3s contract=%s\n",
                items[i].id, items[i].installed ? "yes" : "no", items[i].contract);
    }
    return ferror(out) ? -1 : 0;
}

/* =========================================================================
 * Validation & Safe Persistence for Staged AI Proposals
 * ========================================================================= */

static bool valid_peer_id(const char *s) {
    if (!s) return false;
    size_t n = strlen(s);
    if (n < 6U || n >= 64U || strncmp(s, "peer-", 5) != 0) return false;
    for (size_t i = 0U; i < n; ++i) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return s[n - 1U] != '-';
}

static bool valid_ident(const char *s, size_t max_len) {
    if (!s || !s[0]) return false;
    size_t n = strlen(s);
    if (n == 0U || n >= max_len) return false;
    for (size_t i = 0U; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

static bool valid_allowlisted_uri(const char *uri) {
    if (!uri) return false;
    size_t n = strlen(uri);
    if (n < 10U || n >= 512U) return false;
    if (!(strncmp(uri, "https://", 8) == 0 ||
          strncmp(uri, "http://", 7) == 0 ||
          strncmp(uri, "synapse://", 10) == 0)) {
        return false;
    }
    for (size_t i = 0U; i < n; ++i) {
        unsigned char c = (unsigned char)uri[i];
        if (c <= 0x20U || c >= 0x7FU || c == '"' || c == '\'' ||
            c == '`' || c == '\\' || c == ';' || c == '|' || c == '$' || c == '<' || c == '>') {
            return false;
        }
    }
    return true;
}

static bool valid_safe_text(const char *s, size_t max_len) {
    if (!s) return true;
    size_t n = strlen(s);
    if (n >= max_len) return false;
    for (size_t i = 0U; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20U || c == 0x7FU) return false;
    }
    return true;
}

static bool store_path(const char *state_dir, char *out, size_t cap) {
    if (!state_dir || !state_dir[0] || !out || cap < 32U) return false;
    int n = snprintf(out, cap, "%s/agent-staged.json", state_dir);
    return n > 0 && (size_t)n < cap;
}

/* Minimal bounded JSON string/int/bool extractor for our own serialized file format. */
static bool extract_json_str(const char *obj_start, const char *obj_end, const char *key,
                             char *out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(obj_start, pat);
    if (!p || p >= obj_end) return false;
    p += strlen(pat);
    size_t w = 0U;
    while (p < obj_end && *p && *p != '"' && w + 1U < cap) {
        if (*p == '\\' && p + 1 < obj_end) {
            ++p;
            out[w++] = *p++;
        } else {
            out[w++] = *p++;
        }
    }
    out[w] = '\0';
    return p < obj_end && *p == '"';
}

static bool extract_json_i64(const char *obj_start, const char *obj_end, const char *key, int64_t *out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(obj_start, pat);
    if (!p || p >= obj_end) return false;
    p += strlen(pat);
    char *endp = NULL;
    long long v = strtoll(p, &endp, 10);
    if (!endp || endp == p || endp > obj_end) return false;
    *out = (int64_t)v;
    return true;
}

static bool extract_json_bool(const char *obj_start, const char *obj_end, const char *key, bool *out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(obj_start, pat);
    if (!p || p >= obj_end) return false;
    p += strlen(pat);
    if (p + 4 <= obj_end && strncmp(p, "true", 4) == 0) { *out = true; return true; }
    if (p + 5 <= obj_end && strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

int synapse_agent_store_load(const char *state_dir, synapse_agent_store *out) {
    if (!state_dir || !out) return -1;
    memset(out, 0, sizeof(*out));
    char path[1024];
    if (!store_path(state_dir, path, sizeof(path))) return -1;

    FILE *fp = fopen(path, "rb");
    if (!fp) return 0; /* Fresh store */
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return -1; }
    long sz = ftell(fp);
    if (sz < 0 || sz > 262144L || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return -1; }
    char *buf = (char *)malloc((size_t)sz + 1U);
    if (!buf) { fclose(fp); return -1; }
    if (sz > 0 && fread(buf, 1U, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return -1;
    }
    fclose(fp);
    buf[sz] = '\0';

    int64_t seq = 0;
    if (extract_json_i64(buf, buf + sz, "seq", &seq) && seq > 0) {
        out->seq = (uint64_t)seq;
    }

    const char *arr = strstr(buf, "\"proposals\":[");
    if (!arr) {
        free(buf);
        return 0;
    }
    const char *cur = arr + strlen("\"proposals\":[");
    while (*cur && out->count < SYNAPSE_AGENT_MAX_STAGED) {
        const char *ob = strchr(cur, '{');
        if (!ob) break;
        const char *oe = strchr(ob, '}');
        if (!oe) break;

        synapse_agent_proposal p;
        memset(&p, 0, sizeof(p));
        int64_t created = 0, expires = 0;
        if (extract_json_str(ob, oe, "id", p.id, sizeof(p.id)) &&
            extract_json_str(ob, oe, "peerId", p.peer_id, sizeof(p.peer_id)) &&
            extract_json_str(ob, oe, "agentId", p.agent_id, sizeof(p.agent_id)) &&
            extract_json_str(ob, oe, "appId", p.app_id, sizeof(p.app_id)) &&
            extract_json_str(ob, oe, "uri", p.uri, sizeof(p.uri)) &&
            extract_json_str(ob, oe, "status", p.status, sizeof(p.status))) {
            (void)extract_json_str(ob, oe, "revision", p.revision, sizeof(p.revision));
            (void)extract_json_str(ob, oe, "summary", p.summary, sizeof(p.summary));
            (void)extract_json_i64(ob, oe, "line", &p.line);
            (void)extract_json_i64(ob, oe, "column", &p.column);
            if (extract_json_i64(ob, oe, "createdAt", &created) && created > 0) p.created_at = (uint64_t)created;
            if (extract_json_i64(ob, oe, "expiresAt", &expires) && expires > 0) p.expires_at = (uint64_t)expires;
            (void)extract_json_bool(ob, oe, "humanApproved", &p.human_approved);
            out->items[out->count++] = p;
        }
        cur = oe + 1;
    }

    free(buf);
    return 0;
}

int synapse_agent_store_save(const char *state_dir, const synapse_agent_store *store) {
    if (!state_dir || !store) return -1;
    if (!mkdir_p_private(state_dir)) return -1;
    char path[1024], tmp[1088];
    if (!store_path(state_dir, path, sizeof(path))) return -1;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

#if defined(_WIN32)
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return -1;
#else
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    FILE *fp = fdopen(fd, "wb");
    if (!fp) { close(fd); unlink(tmp); return -1; }
#endif

    fputs("{\"schema\":", fp);
    json_esc(fp, SYNAPSE_AGENT_STAGED_SCHEMA_V1);
    fprintf(fp, ",\"seq\":%llu,\"clipboardReadable\":false,\"requiresHumanApproval\":true,\"proposals\":[",
            (unsigned long long)store->seq);
    for (size_t i = 0U; i < store->count; ++i) {
        const synapse_agent_proposal *p = &store->items[i];
        if (i > 0U) fputc(',', fp);
        fputs("{\"id\":", fp); json_esc(fp, p->id);
        fputs(",\"peerId\":", fp); json_esc(fp, p->peer_id);
        fputs(",\"agentId\":", fp); json_esc(fp, p->agent_id);
        fputs(",\"appId\":", fp); json_esc(fp, p->app_id);
        fputs(",\"uri\":", fp); json_esc(fp, p->uri);
        fputs(",\"revision\":", fp); json_esc(fp, p->revision);
        fputs(",\"summary\":", fp); json_esc(fp, p->summary);
        fprintf(fp, ",\"line\":%lld,\"column\":%lld,\"createdAt\":%llu,\"expiresAt\":%llu,\"status\":",
                (long long)p->line, (long long)p->column,
                (unsigned long long)p->created_at, (unsigned long long)p->expires_at);
        json_esc(fp, p->status);
        fprintf(fp, ",\"humanApproved\":%s}", p->human_approved ? "true" : "false");
    }
    fputs("]}\n", fp);
    bool io_err = ferror(fp) != 0;
    if (fclose(fp) != 0 || io_err) {
        (void)remove(tmp);
        return -1;
    }
#if defined(_WIN32)
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        (void)remove(tmp);
        return -1;
    }
#else
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return -1;
    }
#endif
    return 0;
}

int synapse_agent_stage_handoff(const char *state_dir,
                                const char *peer_id,
                                const char *agent_id,
                                const char *app_id,
                                const char *uri,
                                int64_t line,
                                int64_t column,
                                const char *revision,
                                const char *summary,
                                uint64_t ttl_seconds,
                                uint64_t now_epoch,
                                synapse_agent_proposal *out_proposal,
                                char *reason_out,
                                size_t reason_cap) {
    if (reason_out && reason_cap > 0U) reason_out[0] = '\0';
    if (!state_dir || !valid_peer_id(peer_id)) {
        copy_trunc(reason_out, reason_cap, "invalid-peer-id");
        return -1;
    }
    if (!valid_ident(agent_id, 64U)) {
        copy_trunc(reason_out, reason_cap, "invalid-agent-id");
        return -1;
    }
    if (!valid_ident(app_id, 96U)) {
        copy_trunc(reason_out, reason_cap, "invalid-app-id");
        return -1;
    }
    if (!valid_allowlisted_uri(uri)) {
        copy_trunc(reason_out, reason_cap, "uri-not-allowlisted");
        return -1;
    }
    if (!valid_safe_text(revision, 96U) || !valid_safe_text(summary, 160U)) {
        copy_trunc(reason_out, reason_cap, "invalid-metadata");
        return -1;
    }

    const char *grant_reason = NULL;
    if (!continuity_grants_check(state_dir, peer_id, CONTINUITY_SCOPE_AI_AGENT, now_epoch, &grant_reason)) {
        copy_trunc(reason_out, reason_cap, grant_reason ? grant_reason : "grant-denied-ai-agent");
        return -1;
    }

    synapse_agent_store store;
    if (synapse_agent_store_load(state_dir, &store) != 0) {
        copy_trunc(reason_out, reason_cap, "store-load-failed");
        return -1;
    }

    /* Evict expired entries first if store is full */
    if (store.count >= SYNAPSE_AGENT_MAX_STAGED) {
        size_t w = 0U;
        for (size_t i = 0U; i < store.count; ++i) {
            if (store.items[i].expires_at == 0U || store.items[i].expires_at > now_epoch) {
                store.items[w++] = store.items[i];
            }
        }
        store.count = w;
        if (store.count >= SYNAPSE_AGENT_MAX_STAGED) {
            memmove(&store.items[0], &store.items[1],
                    (SYNAPSE_AGENT_MAX_STAGED - 1U) * sizeof(store.items[0]));
            store.count = SYNAPSE_AGENT_MAX_STAGED - 1U;
        }
    }

    uint64_t ttl = ttl_seconds;
    if (ttl == 0U) ttl = 900U;
    if (ttl < 60U) ttl = 60U;
    if (ttl > 3600U) ttl = 3600U;

    store.seq++;
    synapse_agent_proposal p;
    memset(&p, 0, sizeof(p));
    snprintf(p.id, sizeof(p.id), "agp-%08llx-%04llu",
             (unsigned long long)(now_epoch & 0xFFFFFFFFULL),
             (unsigned long long)(store.seq & 0xFFFFULL));
    copy_trunc(p.peer_id, sizeof(p.peer_id), peer_id);
    copy_trunc(p.agent_id, sizeof(p.agent_id), agent_id);
    copy_trunc(p.app_id, sizeof(p.app_id), app_id);
    copy_trunc(p.uri, sizeof(p.uri), uri);
    copy_trunc(p.revision, sizeof(p.revision), revision ? revision : "");
    copy_trunc(p.summary, sizeof(p.summary), summary ? summary : "");
    p.line = line > 0 ? line : 0;
    p.column = column > 0 ? column : 0;
    p.created_at = now_epoch;
    p.expires_at = now_epoch + ttl;
    copy_trunc(p.status, sizeof(p.status), "awaiting-human-consent");
    p.human_approved = false;

    store.items[store.count++] = p;
    if (synapse_agent_store_save(state_dir, &store) != 0) {
        copy_trunc(reason_out, reason_cap, "store-save-failed");
        return -1;
    }
    if (out_proposal) *out_proposal = p;
    copy_trunc(reason_out, reason_cap, "staged-awaiting-consent");
    return 0;
}

int synapse_agent_decide(const char *state_dir,
                         const char *proposal_id,
                         bool approve,
                         uint64_t now_epoch,
                         synapse_agent_proposal *out_proposal,
                         char *reason_out,
                         size_t reason_cap) {
    if (reason_out && reason_cap > 0U) reason_out[0] = '\0';
    if (!state_dir || !valid_ident(proposal_id, 40U)) {
        copy_trunc(reason_out, reason_cap, "invalid-proposal-id");
        return -1;
    }

    synapse_agent_store store;
    if (synapse_agent_store_load(state_dir, &store) != 0) {
        copy_trunc(reason_out, reason_cap, "store-load-failed");
        return -1;
    }

    for (size_t i = 0U; i < store.count; ++i) {
        synapse_agent_proposal *p = &store.items[i];
        if (strcmp(p->id, proposal_id) != 0) continue;

        if (p->expires_at > 0U && now_epoch >= p->expires_at) {
            copy_trunc(p->status, sizeof(p->status), "expired");
            p->human_approved = false;
            (void)synapse_agent_store_save(state_dir, &store);
            copy_trunc(reason_out, reason_cap, "proposal-expired");
            return -1;
        }

        if (approve) {
            const char *grant_reason = NULL;
            if (!continuity_grants_check(state_dir, p->peer_id, CONTINUITY_SCOPE_AI_AGENT,
                                         now_epoch, &grant_reason)) {
                copy_trunc(reason_out, reason_cap, grant_reason ? grant_reason : "grant-revoked");
                return -1;
            }
            p->human_approved = true;
            copy_trunc(p->status, sizeof(p->status), "approved-ready-for-handoff");
            copy_trunc(reason_out, reason_cap, "approved");
        } else {
            p->human_approved = false;
            copy_trunc(p->status, sizeof(p->status), "rejected");
            copy_trunc(reason_out, reason_cap, "rejected");
        }

        if (synapse_agent_store_save(state_dir, &store) != 0) {
            copy_trunc(reason_out, reason_cap, "store-save-failed");
            return -1;
        }
        if (out_proposal) *out_proposal = *p;
        return 0;
    }

    copy_trunc(reason_out, reason_cap, "proposal-not-found");
    return -1;
}

static const char *effective_status(const synapse_agent_proposal *p, uint64_t now_epoch) {
    if (p->expires_at > 0U && now_epoch >= p->expires_at &&
        strcmp(p->status, "rejected") != 0) {
        return "expired";
    }
    return p->status;
}

int synapse_agent_proposal_write_json(FILE *out, const synapse_agent_proposal *p, uint64_t now_epoch) {
    if (!out || !p) return -1;
    const char *st = effective_status(p, now_epoch);
    fputs("{\"schema\":", out); json_esc(out, SYNAPSE_AGENT_STAGED_SCHEMA_V1);
    fputs(",\"clipboardReadable\":false,\"requiresHumanApproval\":true,\"proposal\":{\"id\":", out);
    json_esc(out, p->id);
    fputs(",\"peerId\":", out); json_esc(out, p->peer_id);
    fputs(",\"agentId\":", out); json_esc(out, p->agent_id);
    fputs(",\"appId\":", out); json_esc(out, p->app_id);
    fputs(",\"uri\":", out); json_esc(out, p->uri);
    fputs(",\"revision\":", out); json_esc(out, p->revision);
    fputs(",\"summary\":", out); json_esc(out, p->summary);
    fprintf(out, ",\"line\":%lld,\"column\":%lld,\"createdAt\":%llu,\"expiresAt\":%llu,\"status\":",
            (long long)p->line, (long long)p->column,
            (unsigned long long)p->created_at, (unsigned long long)p->expires_at);
    json_esc(out, st);
    fprintf(out, ",\"humanApproved\":%s}}\n", p->human_approved ? "true" : "false");
    return ferror(out) ? -1 : 0;
}

int synapse_agent_list_write_json(FILE *out, const synapse_agent_store *store, uint64_t now_epoch) {
    if (!out || !store) return -1;
    fputs("{\"schema\":", out); json_esc(out, SYNAPSE_AGENT_STAGED_SCHEMA_V1);
    fprintf(out, ",\"clipboardReadable\":false,\"requiresHumanApproval\":true,\"count\":%zu,\"proposals\":[",
            store->count);
    for (size_t i = 0U; i < store->count; ++i) {
        const synapse_agent_proposal *p = &store->items[i];
        const char *st = effective_status(p, now_epoch);
        if (i > 0U) fputc(',', out);
        fputs("{\"id\":", out); json_esc(out, p->id);
        fputs(",\"peerId\":", out); json_esc(out, p->peer_id);
        fputs(",\"agentId\":", out); json_esc(out, p->agent_id);
        fputs(",\"appId\":", out); json_esc(out, p->app_id);
        fputs(",\"uri\":", out); json_esc(out, p->uri);
        fputs(",\"revision\":", out); json_esc(out, p->revision);
        fputs(",\"summary\":", out); json_esc(out, p->summary);
        fprintf(out, ",\"line\":%lld,\"column\":%lld,\"createdAt\":%llu,\"expiresAt\":%llu,\"status\":",
                (long long)p->line, (long long)p->column,
                (unsigned long long)p->created_at, (unsigned long long)p->expires_at);
        json_esc(out, st);
        fprintf(out, ",\"humanApproved\":%s}", p->human_approved ? "true" : "false");
    }
    fputs("]}\n", out);
    return ferror(out) ? -1 : 0;
}

int synapse_agent_list_write_text(FILE *out, const synapse_agent_store *store, uint64_t now_epoch) {
    if (!out || !store) return -1;
    fprintf(out, "Staged AI/Automation Continuity Proposals (%zu, clipboardReadable=false)\n", store->count);
    for (size_t i = 0U; i < store->count; ++i) {
        const synapse_agent_proposal *p = &store->items[i];
        fprintf(out, "  %s peer=%s agent=%s app=%s status=%s uri=%s\n",
                p->id, p->peer_id, p->agent_id, p->app_id, effective_status(p, now_epoch), p->uri);
    }
    return ferror(out) ? -1 : 0;
}
