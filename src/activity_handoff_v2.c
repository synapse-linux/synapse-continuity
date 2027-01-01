// SPDX-License-Identifier: MIT
// M07: Pure-C17 Cross-Platform Application Activity Handoff v2 & Conflict Resolver.
// Zero OpenSSL / json-c / POSIX-only dependencies; compiles identically on Linux,
// Windows 10/11 (MinGW-w64), and macOS.
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "synapse/continuity_handoff_sdk.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define ACTIVITIES_FILENAME "activity-handoffs-v2.json"
#define HANDLERS_FILENAME   "activity-handlers.json"

/* ---- Streaming FIPS 180-4 SHA-256 (constant O(1) RAM) ---- */
static const uint32_t AH_K256[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

typedef struct {
    uint32_t h[8];
    uint64_t total_len;
    uint8_t buf[64];
    size_t buf_len;
} ah_sha256_ctx;

static uint32_t ah_rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32U - n));
}

static void ah_sha256_init(ah_sha256_ctx *ctx) {
    ctx->h[0] = 0x6a09e667U; ctx->h[1] = 0xbb67ae85U;
    ctx->h[2] = 0x3c6ef372U; ctx->h[3] = 0xa54ff53aU;
    ctx->h[4] = 0x510e527fU; ctx->h[5] = 0x9b05688cU;
    ctx->h[6] = 0x1f83d9abU; ctx->h[7] = 0x5be0cd19U;
    ctx->total_len = 0U;
    ctx->buf_len = 0U;
}

static void ah_sha256_compress(ah_sha256_ctx *ctx, const uint8_t blk[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)blk[i * 4] << 24) |
               ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) |
               (uint32_t)blk[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = ah_rotr32(w[i - 15], 7) ^ ah_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ah_rotr32(w[i - 2], 17) ^ ah_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->h[0], b = ctx->h[1], c = ctx->h[2], d = ctx->h[3];
    uint32_t e = ctx->h[4], f = ctx->h[5], g = ctx->h[6], hh = ctx->h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = ah_rotr32(e, 6) ^ ah_rotr32(e, 11) ^ ah_rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + AH_K256[i] + w[i];
        uint32_t S0 = ah_rotr32(a, 2) ^ ah_rotr32(a, 13) ^ ah_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->h[0] += a; ctx->h[1] += b; ctx->h[2] += c; ctx->h[3] += d;
    ctx->h[4] += e; ctx->h[5] += f; ctx->h[6] += g; ctx->h[7] += hh;
}

static void ah_sha256_update(ah_sha256_ctx *ctx, const uint8_t *data, size_t len) {
    ctx->total_len += len;
    while (len > 0U) {
        size_t take = 64U - ctx->buf_len;
        if (take > len) take = len;
        memcpy(ctx->buf + ctx->buf_len, data, take);
        ctx->buf_len += take;
        data += take;
        len -= take;
        if (ctx->buf_len == 64U) {
            ah_sha256_compress(ctx, ctx->buf);
            ctx->buf_len = 0U;
        }
    }
}

static void ah_sha256_final(ah_sha256_ctx *ctx, uint8_t out[32]) {
    uint64_t bit_len = ctx->total_len * 8ULL;
    uint8_t pad = 0x80U;
    ah_sha256_update(ctx, &pad, 1U);
    uint8_t zero = 0x00U;
    while (ctx->buf_len != 56U) {
        ah_sha256_update(ctx, &zero, 1U);
    }
    uint8_t len_be[8];
    for (int i = 0; i < 8; ++i) {
        len_be[i] = (uint8_t)(bit_len >> (56 - i * 8));
    }
    /* Compress final block directly without mutating total_len further. */
    memcpy(ctx->buf + 56U, len_be, 8U);
    ah_sha256_compress(ctx, ctx->buf);
    for (int i = 0; i < 8; ++i) {
        out[i * 4]     = (uint8_t)(ctx->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(ctx->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(ctx->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(ctx->h[i]);
    }
}

int synapse_activity_hash_file_sha256(const char *path, char out_rev[96]) {
    if (!path || !path[0] || !out_rev) return -1;
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    ah_sha256_ctx ctx;
    ah_sha256_init(&ctx);
    uint8_t chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1U, sizeof(chunk), fp)) > 0U) {
        ah_sha256_update(&ctx, chunk, n);
    }
    bool io_err = ferror(fp) != 0;
    fclose(fp);
    if (io_err) return -1;
    uint8_t digest[32];
    ah_sha256_final(&ctx, digest);
    static const char hx[] = "0123456789abcdef";
    memcpy(out_rev, "sha256:", 7U);
    for (int i = 0; i < 32; ++i) {
        out_rev[7 + i * 2]     = hx[(digest[i] >> 4) & 0x0FU];
        out_rev[7 + i * 2 + 1] = hx[digest[i] & 0x0FU];
    }
    out_rev[71] = '\0';
    return 0;
}

/* ---- Helpers & Enum Conversions ---- */
static void ah_set_reason(char *out, size_t cap, const char *msg) {
    if (out && cap > 0U) snprintf(out, cap, "%s", msg ? msg : "error");
}

static bool ah_peer_id_valid(const char *s) {
    if (!s || strncmp(s, "peer-", 5) != 0) return false;
    size_t len = strlen(s);
    if (len < 6U || len >= 48U || s[len - 1U] == '-') return false;
    for (size_t i = 5U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

static const char *const FAMILY_NAMES[SYNAPSE_ACTIVITY_FAMILY_COUNT] = {
    "code-ide", "document", "media", "synapse-workspace", "web"
};

static const char *const OPEN_MODE_NAMES[SYNAPSE_OPEN_MODE_COUNT] = {
    "view", "edit", "resume-playback"
};

const char *synapse_activity_family_name(synapse_activity_family family) {
    if ((int)family < 0 || family >= SYNAPSE_ACTIVITY_FAMILY_COUNT) return "unknown";
    return FAMILY_NAMES[family];
}

bool synapse_activity_family_parse(const char *name, synapse_activity_family *out) {
    if (!name || !out) return false;
    for (int i = 0; i < (int)SYNAPSE_ACTIVITY_FAMILY_COUNT; ++i) {
        if (strcmp(name, FAMILY_NAMES[i]) == 0) {
            *out = (synapse_activity_family)i;
            return true;
        }
    }
    return false;
}

const char *synapse_activity_open_mode_name(synapse_activity_open_mode mode) {
    if ((int)mode < 0 || mode >= SYNAPSE_OPEN_MODE_COUNT) return "unknown";
    return OPEN_MODE_NAMES[mode];
}

bool synapse_activity_open_mode_parse(const char *name, synapse_activity_open_mode *out) {
    if (!name || !out) return false;
    for (int i = 0; i < (int)SYNAPSE_OPEN_MODE_COUNT; ++i) {
        if (strcmp(name, OPEN_MODE_NAMES[i]) == 0) {
            *out = (synapse_activity_open_mode)i;
            return true;
        }
    }
    return false;
}

const char *synapse_conflict_status_name(synapse_conflict_status status) {
    switch (status) {
        case SYNAPSE_CONFLICT_MATCHED:       return "matched";
        case SYNAPSE_CONFLICT_MISMATCH:      return "revision-mismatch";
        case SYNAPSE_CONFLICT_LOCAL_MISSING: return "local-missing";
        case SYNAPSE_CONFLICT_NONE:
        default:                             return "not-applicable";
    }
}

bool synapse_conflict_policy_parse(const char *name, synapse_conflict_policy *out) {
    if (!name || !out) return false;
    if (strcmp(name, "abort") == 0)                { *out = SYNAPSE_CONFLICT_POLICY_ABORT; return true; }
    if (strcmp(name, "open-local-at-anchor") == 0) { *out = SYNAPSE_CONFLICT_POLICY_OPEN_LOCAL; return true; }
    if (strcmp(name, "open-side-by-side") == 0)    { *out = SYNAPSE_CONFLICT_POLICY_SIDE_BY_SIDE; return true; }
    if (strcmp(name, "transfer-latest-first") == 0){ *out = SYNAPSE_CONFLICT_POLICY_TRANSFER_FIRST; return true; }
    return false;
}

/* ---- Strict Validators ---- */
static bool ah_no_ctrl(const char *s, size_t max_len) {
    if (!s) return false;
    size_t len = strnlen(s, max_len + 1U);
    if (len > max_len) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20U || c == 0x7FU) return false;
    }
    return true;
}

bool synapse_activity_app_id_valid(const char *app_id) {
    if (!app_id || !app_id[0]) return false;
    size_t len = strlen(app_id);
    if (len > 64U) return false;
    if (strcmp(app_id, "*") == 0) return true;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)app_id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool synapse_activity_token_valid(const char *token) {
    if (!token || strncmp(token, "act-", 4) != 0) return false;
    size_t len = strlen(token);
    if (len < 8U || len >= 48U) return false;
    for (size_t i = 4U; i < len; ++i) {
        unsigned char c = (unsigned char)token[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

bool synapse_activity_relative_path_valid(const char *rel_path) {
    if (!rel_path || !rel_path[0]) return true; /* optional */
    if (!ah_no_ctrl(rel_path, 511U)) return false;
    if (rel_path[0] == '/' || rel_path[0] == '\\') return false;
    if (strchr(rel_path, ':') != NULL) return false; /* forbids Windows drive letters & URI schemes */
    const char *p = rel_path;
    while (*p) {
        const char *sep = p;
        while (*sep && *sep != '/' && *sep != '\\') ++sep;
        size_t seg = (size_t)(sep - p);
        if (seg == 2U && p[0] == '.' && p[1] == '.') return false;
        if (seg == 1U && p[0] == '.') return false;
        if (*sep == '\0') break;
        p = sep + 1;
    }
    return true;
}

bool synapse_activity_uri_valid(const char *uri) {
    if (!uri || !uri[0]) return true; /* optional when relative_path is set */
    if (!ah_no_ctrl(uri, 1024U)) return false;
    bool scheme_ok = strncmp(uri, "https://", 8) == 0 ||
                     strncmp(uri, "http://", 7) == 0 ||
                     strncmp(uri, "synapse://", 10) == 0 ||
                     strncmp(uri, "workspace://", 12) == 0;
    if (!scheme_ok) return false;
    for (size_t i = 0U; uri[i]; ++i) {
        unsigned char c = (unsigned char)uri[i];
        if (c == ' ' || c == '\t' || c == '<' || c == '>' || c == '"') return false;
    }
    return true;
}

bool synapse_activity_revision_valid(const char *rev) {
    if (!rev || !rev[0]) return true;
    size_t len = strlen(rev);
    if (len > 95U) return false;
    if (strncmp(rev, "sha256:", 7) == 0) {
        if (len != 71U) return false;
        for (size_t i = 7U; i < 71U; ++i) {
            char c = rev[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        }
        return true;
    }
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)rev[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == ':')) {
            return false;
        }
    }
    return true;
}

static const char *ah_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    return p;
}

static const char *ah_skip_json_str(const char *p) {
    if (*p != '"') return NULL;
    ++p;
    while (*p && *p != '"') {
        if (*p == '\\') {
            if (!p[1]) return NULL;
            p += 2;
            continue;
        }
        if ((unsigned char)*p < 0x20U) return NULL;
        ++p;
    }
    return *p == '"' ? p + 1 : NULL;
}

/* Accepts empty string or a flat JSON object { "k": string|number|bool|null, ... }. */
bool synapse_activity_logical_state_valid(const char *json) {
    if (!json || !json[0]) return true;
    if (!ah_no_ctrl(json, 1023U)) return false;
    const char *p = ah_ws(json);
    if (*p != '{') return false;
    p = ah_ws(p + 1);
    if (*p == '}') return *ah_ws(p + 1) == '\0';
    for (;;) {
        p = ah_skip_json_str(p);
        if (!p) return false;
        p = ah_ws(p);
        if (*p != ':') return false;
        p = ah_ws(p + 1);
        if (*p == '"') {
            p = ah_skip_json_str(p);
            if (!p) return false;
        } else if (strncmp(p, "true", 4) == 0) {
            p += 4;
        } else if (strncmp(p, "false", 5) == 0) {
            p += 5;
        } else if (strncmp(p, "null", 4) == 0) {
            p += 4;
        } else if (*p == '-' || isdigit((unsigned char)*p)) {
            if (*p == '-') ++p;
            if (!isdigit((unsigned char)*p)) return false;
            while (isdigit((unsigned char)*p)) ++p;
            if (*p == '.') {
                ++p;
                if (!isdigit((unsigned char)*p)) return false;
                while (isdigit((unsigned char)*p)) ++p;
            }
        } else {
            return false; /* forbids nested objects/arrays */
        }
        p = ah_ws(p);
        if (*p == ',') { p = ah_ws(p + 1); continue; }
        if (*p == '}') return *ah_ws(p + 1) == '\0';
        return false;
    }
}

static bool ah_abs_exec_valid(const char *exe) {
    if (!exe || !exe[0] || !ah_no_ctrl(exe, 511U)) return false;
#if defined(_WIN32)
    if (isalpha((unsigned char)exe[0]) && exe[1] == ':' && (exe[2] == '\\' || exe[2] == '/')) return true;
    return false;
#else
    return exe[0] == '/';
#endif
}

/* ---- Bounded JSON String Escaping & Field Extraction ---- */
static bool ah_buf_append(char *dst, size_t cap, size_t *used, const char *s) {
    size_t n = strlen(s);
    if (*used + n >= cap) return false;
    memcpy(dst + *used, s, n);
    *used += n;
    dst[*used] = '\0';
    return true;
}

static bool ah_buf_append_json_str(char *dst, size_t cap, size_t *used, const char *s) {
    if (!ah_buf_append(dst, cap, used, "\"")) return false;
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; ++p) {
        if (*p == '"' || *p == '\\') {
            char esc[3] = {'\\', (char)*p, '\0'};
            if (!ah_buf_append(dst, cap, used, esc)) return false;
        } else if (*p >= 0x20U) {
            if (*used + 1U >= cap) return false;
            dst[(*used)++] = (char)*p;
            dst[*used] = '\0';
        }
    }
    return ah_buf_append(dst, cap, used, "\"");
}

static void ah_fprint_json_str(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; ++p) {
        if (*p == '"' || *p == '\\') { fputc('\\', out); fputc((int)*p, out); }
        else if (*p >= 0x20U) fputc((int)*p, out);
    }
    fputc('"', out);
}

static const char *ah_find_key_in_range(const char *start, const char *end, const char *key) {
    char needle[96];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    size_t nlen = strlen(needle);
    const char *p = start;
    while (p < end) {
        const char *hit = strstr(p, needle);
        if (!hit || hit >= end) return NULL;
        const char *after = ah_ws(hit + nlen);
        if (after < end && *after == ':') return ah_ws(after + 1);
        p = hit + 1;
    }
    return NULL;
}

static bool ah_parse_json_str_val(const char *p, char *out, size_t cap) {
    if (!p || *p != '"') return false;
    ++p;
    size_t o = 0U;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            ++p;
            char ch = *p;
            if (ch == 'n') ch = '\n';
            else if (ch == 'r') ch = '\r';
            else if (ch == 't') ch = '\t';
            if (o + 1U < cap) out[o++] = ch;
            ++p;
            continue;
        }
        if (o + 1U < cap) out[o++] = *p;
        ++p;
    }
    if (*p != '"') return false;
    out[o] = '\0';
    return true;
}

static bool ah_parse_i64_val(const char *p, int64_t *out) {
    if (!p || (!isdigit((unsigned char)*p) && *p != '-')) return false;
    char *end = NULL;
    *out = (int64_t)strtoll(p, &end, 10);
    return end != p;
}

static bool ah_parse_u64_val(const char *p, uint64_t *out) {
    if (!p || !isdigit((unsigned char)*p)) return false;
    char *end = NULL;
    *out = (uint64_t)strtoull(p, &end, 10);
    return end != p;
}

static const char *ah_find_matching_brace(const char *open_brace, const char *end) {
    if (!open_brace || open_brace >= end || *open_brace != '{') return NULL;
    int depth = 0;
    bool in_str = false;
    for (const char *p = open_brace; p < end; ++p) {
        if (in_str) {
            if (*p == '\\' && p + 1 < end) { ++p; continue; }
            if (*p == '"') in_str = false;
            continue;
        }
        if (*p == '"') in_str = true;
        else if (*p == '{') ++depth;
        else if (*p == '}') {
            --depth;
            if (depth == 0) return p;
        }
    }
    return NULL;
}

/* ---- Wire JSON Serialization / Deserialization ---- */
static const char *ah_local_os_name(void) {
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#elif defined(__ANDROID__)
    return "android";
#else
    return "linux";
#endif
}

int synapse_activity_to_wire_json(const synapse_activity_v2 *item, char *out, size_t cap) {
    if (!item || !out || cap < 256U) return -1;
    if (!synapse_activity_app_id_valid(item->app_id) ||
        strcmp(item->app_id, "*") == 0 ||
        !synapse_activity_relative_path_valid(item->relative_path) ||
        !synapse_activity_uri_valid(item->uri) ||
        !synapse_activity_revision_valid(item->document_revision) ||
        !synapse_activity_logical_state_valid(item->logical_state_json)) {
        return -1;
    }
    if (!item->uri[0] && !item->relative_path[0] && !item->resource_id[0]) return -1;
    if (item->ttl_seconds < SYNAPSE_ACTIVITY_TTL_MIN_SEC ||
        item->ttl_seconds > SYNAPSE_ACTIVITY_TTL_MAX_SEC) {
        return -1;
    }

    size_t u = 0U;
    out[0] = '\0';
    if (!ah_buf_append(out, cap, &u, "{\"schema\":\"" SYNAPSE_ACTIVITY_WIRE_SCHEMA_V2 "\"")) return -1;
    if (!ah_buf_append(out, cap, &u, ",\"resourceId\":") ||
        !ah_buf_append_json_str(out, cap, &u, item->resource_id)) return -1;
    if (!ah_buf_append(out, cap, &u, ",\"appId\":") ||
        !ah_buf_append_json_str(out, cap, &u, item->app_id)) return -1;
    if (!ah_buf_append(out, cap, &u, ",\"family\":") ||
        !ah_buf_append_json_str(out, cap, &u, synapse_activity_family_name(item->family))) return -1;
    if (!ah_buf_append(out, cap, &u, ",\"uri\":") ||
        !ah_buf_append_json_str(out, cap, &u, item->uri)) return -1;
    if (!ah_buf_append(out, cap, &u, ",\"relativePath\":") ||
        !ah_buf_append_json_str(out, cap, &u, item->relative_path)) return -1;
    if (!ah_buf_append(out, cap, &u, ",\"documentRevision\":") ||
        !ah_buf_append_json_str(out, cap, &u, item->document_revision)) return -1;
    if (!ah_buf_append(out, cap, &u, ",\"title\":") ||
        !ah_buf_append_json_str(out, cap, &u, item->title)) return -1;
    if (!ah_buf_append(out, cap, &u, ",\"openMode\":") ||
        !ah_buf_append_json_str(out, cap, &u, synapse_activity_open_mode_name(item->open_mode))) return -1;
    if (!ah_buf_append(out, cap, &u, ",\"sourceOs\":") ||
        !ah_buf_append_json_str(out, cap, &u, item->source_os[0] ? item->source_os : ah_local_os_name())) return -1;

    char nums[384];
    int n = snprintf(nums, sizeof(nums),
                     ",\"page\":%d,\"cursorLine\":%d,\"cursorColumn\":%d,"
                     "\"selStartLine\":%d,\"selStartCol\":%d,\"selEndLine\":%d,\"selEndCol\":%d,"
                     "\"playbackPositionMs\":%" PRId64 ","
                     "\"createdAt\":%" PRIu64 ",\"expiresAt\":%" PRIu64 ",\"ttlSeconds\":%u",
                     item->page, item->cursor_line, item->cursor_column,
                     item->selection_start_line, item->selection_start_col,
                     item->selection_end_line, item->selection_end_col,
                     item->playback_position_ms,
                     item->created_at, item->expires_at, item->ttl_seconds);
    if (n < 0 || (size_t)n >= sizeof(nums) || !ah_buf_append(out, cap, &u, nums)) return -1;

    if (!ah_buf_append(out, cap, &u, ",\"logicalState\":")) return -1;
    if (!ah_buf_append(out, cap, &u, item->logical_state_json[0] ? item->logical_state_json : "{}")) return -1;
    if (!ah_buf_append(out, cap, &u, "}")) return -1;
    return 0;
}

static int ah_parse_activity_object(const char *obj_start,
                                    const char *obj_end,
                                    synapse_activity_v2 *out,
                                    bool require_wire_schema,
                                    char *reason_out,
                                    size_t reason_cap) {
    memset(out, 0, sizeof(*out));
    snprintf(out->trust, sizeof(out->trust), "%s", "unattested");

    if (require_wire_schema) {
        const char *sc = ah_find_key_in_range(obj_start, obj_end, "schema");
        char schema_val[80] = {0};
        if (!ah_parse_json_str_val(sc, schema_val, sizeof(schema_val)) ||
            strcmp(schema_val, SYNAPSE_ACTIVITY_WIRE_SCHEMA_V2) != 0) {
            ah_set_reason(reason_out, reason_cap, "activity-schema");
            return -1;
        }
    }

    const char *p;
    char fam_s[32] = {0}, mode_s[32] = {0};
    if ((p = ah_find_key_in_range(obj_start, obj_end, "id"))) (void)ah_parse_json_str_val(p, out->id, sizeof(out->id));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "peer"))) (void)ah_parse_json_str_val(p, out->peer, sizeof(out->peer));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "trust"))) (void)ah_parse_json_str_val(p, out->trust, sizeof(out->trust));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "originProven"))) out->origin_proven = (strncmp(p, "true", 4) == 0);
    if ((p = ah_find_key_in_range(obj_start, obj_end, "resourceId"))) (void)ah_parse_json_str_val(p, out->resource_id, sizeof(out->resource_id));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "appId"))) (void)ah_parse_json_str_val(p, out->app_id, sizeof(out->app_id));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "family"))) (void)ah_parse_json_str_val(p, fam_s, sizeof(fam_s));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "uri"))) (void)ah_parse_json_str_val(p, out->uri, sizeof(out->uri));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "relativePath"))) (void)ah_parse_json_str_val(p, out->relative_path, sizeof(out->relative_path));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "documentRevision"))) (void)ah_parse_json_str_val(p, out->document_revision, sizeof(out->document_revision));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "title"))) (void)ah_parse_json_str_val(p, out->title, sizeof(out->title));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "openMode"))) (void)ah_parse_json_str_val(p, mode_s, sizeof(mode_s));
    if ((p = ah_find_key_in_range(obj_start, obj_end, "sourceOs"))) (void)ah_parse_json_str_val(p, out->source_os, sizeof(out->source_os));

    if (!synapse_activity_app_id_valid(out->app_id) || strcmp(out->app_id, "*") == 0) {
        ah_set_reason(reason_out, reason_cap, "activity-app-id");
        return -1;
    }
    if (!synapse_activity_family_parse(fam_s, &out->family)) {
        ah_set_reason(reason_out, reason_cap, "activity-family");
        return -1;
    }
    if (!synapse_activity_open_mode_parse(mode_s[0] ? mode_s : "view", &out->open_mode)) {
        ah_set_reason(reason_out, reason_cap, "activity-open-mode");
        return -1;
    }
    if (!synapse_activity_uri_valid(out->uri)) {
        ah_set_reason(reason_out, reason_cap, "activity-uri");
        return -1;
    }
    if (!synapse_activity_relative_path_valid(out->relative_path)) {
        ah_set_reason(reason_out, reason_cap, "activity-relative-path");
        return -1;
    }
    if (!synapse_activity_revision_valid(out->document_revision)) {
        ah_set_reason(reason_out, reason_cap, "activity-revision");
        return -1;
    }
    if (!out->uri[0] && !out->relative_path[0] && !out->resource_id[0]) {
        ah_set_reason(reason_out, reason_cap, "activity-target-missing");
        return -1;
    }

    int64_t iv = 0;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "page")) && ah_parse_i64_val(p, &iv) && iv >= 0) out->page = (int32_t)iv;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "cursorLine")) && ah_parse_i64_val(p, &iv) && iv >= 0) out->cursor_line = (int32_t)iv;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "cursorColumn")) && ah_parse_i64_val(p, &iv) && iv >= 0) out->cursor_column = (int32_t)iv;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "selStartLine")) && ah_parse_i64_val(p, &iv) && iv >= 0) out->selection_start_line = (int32_t)iv;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "selStartCol")) && ah_parse_i64_val(p, &iv) && iv >= 0) out->selection_start_col = (int32_t)iv;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "selEndLine")) && ah_parse_i64_val(p, &iv) && iv >= 0) out->selection_end_line = (int32_t)iv;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "selEndCol")) && ah_parse_i64_val(p, &iv) && iv >= 0) out->selection_end_col = (int32_t)iv;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "playbackPositionMs")) && ah_parse_i64_val(p, &iv) && iv >= 0) out->playback_position_ms = iv;

    uint64_t uv = 0U;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "createdAt")) && ah_parse_u64_val(p, &uv)) out->created_at = uv;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "expiresAt")) && ah_parse_u64_val(p, &uv)) out->expires_at = uv;
    if ((p = ah_find_key_in_range(obj_start, obj_end, "ttlSeconds")) && ah_parse_u64_val(p, &uv)) out->ttl_seconds = (uint32_t)uv;

    if (out->ttl_seconds < SYNAPSE_ACTIVITY_TTL_MIN_SEC || out->ttl_seconds > SYNAPSE_ACTIVITY_TTL_MAX_SEC) {
        ah_set_reason(reason_out, reason_cap, "activity-ttl");
        return -1;
    }

    if ((p = ah_find_key_in_range(obj_start, obj_end, "logicalState"))) {
        if (*p == '{') {
            const char *close = ah_find_matching_brace(p, obj_end);
            if (!close) { ah_set_reason(reason_out, reason_cap, "activity-logical-state"); return -1; }
            size_t slen = (size_t)(close - p + 1);
            if (slen >= sizeof(out->logical_state_json)) {
                ah_set_reason(reason_out, reason_cap, "activity-logical-state-size");
                return -1;
            }
            memcpy(out->logical_state_json, p, slen);
            out->logical_state_json[slen] = '\0';
            if (!synapse_activity_logical_state_valid(out->logical_state_json)) {
                ah_set_reason(reason_out, reason_cap, "activity-logical-state");
                return -1;
            }
        }
    }
    if (!out->logical_state_json[0]) {
        snprintf(out->logical_state_json, sizeof(out->logical_state_json), "%s", "{}");
    }
    ah_set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_activity_from_wire_json(const char *doc,
                                    size_t len,
                                    synapse_activity_v2 *out,
                                    char *reason_out,
                                    size_t reason_cap) {
    if (!doc || !out || len == 0U || len > SYNAPSE_ACTIVITY_DOC_MAX) {
        ah_set_reason(reason_out, reason_cap, "activity-bounds");
        return -1;
    }
    const char *start = ah_ws(doc);
    const char *end = doc + len;
    if (start >= end || *start != '{') {
        ah_set_reason(reason_out, reason_cap, "activity-json");
        return -1;
    }
    const char *close = ah_find_matching_brace(start, end);
    if (!close) {
        ah_set_reason(reason_out, reason_cap, "activity-json");
        return -1;
    }
    return ah_parse_activity_object(start, close + 1, out, true, reason_out, reason_cap);
}

/* ---- Atomic Private Persistence Helpers ---- */
static int ah_mkdir_private(const char *dir) {
#if defined(_WIN32)
    return (_mkdir(dir) == 0 || GetLastError() == ERROR_ALREADY_EXISTS) ? 0 : -1;
#else
    struct stat st;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    return mkdir(dir, 0700);
#endif
}

static char *ah_read_file(const char *path, size_t *len_out) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || sz > 524288L || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1U);
    if (!buf) { fclose(fp); return NULL; }
    size_t rd = sz > 0 ? fread(buf, 1U, (size_t)sz, fp) : 0U;
    fclose(fp);
    buf[rd] = '\0';
    if (len_out) *len_out = rd;
    return buf;
}

static FILE *ah_open_tmp_private(const char *state_dir, const char *name, char *tmp_out, size_t tmp_cap) {
    (void)ah_mkdir_private(state_dir);
#if defined(_WIN32)
    unsigned long pid = (unsigned long)GetCurrentProcessId();
#else
    unsigned long pid = (unsigned long)getpid();
#endif
    static unsigned counter = 0U;
    snprintf(tmp_out, tmp_cap, "%s/.%s.tmp.%lu.%lu.%u",
             state_dir, name, pid, (unsigned long)time(NULL), ++counter);
#if defined(_WIN32)
    return fopen(tmp_out, "wb");
#else
    int fd = open(tmp_out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return NULL;
    FILE *fp = fdopen(fd, "wb");
    if (!fp) { close(fd); unlink(tmp_out); return NULL; }
    return fp;
#endif
}

static int ah_commit_tmp_private(FILE *fp, const char *tmp_path, const char *dst_path, bool ok) {
    if (fp) {
        if (fflush(fp) != 0) ok = false;
#if !defined(_WIN32)
        if (ok) (void)fsync(fileno(fp));
#endif
        if (fclose(fp) != 0) ok = false;
    }
    if (!ok) {
        remove(tmp_path);
        return -1;
    }
#if defined(_WIN32)
    if (!MoveFileExA(tmp_path, dst_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        remove(tmp_path);
        return -1;
    }
#else
    if (rename(tmp_path, dst_path) != 0) {
        unlink(tmp_path);
        return -1;
    }
#endif
    return 0;
}

/* ---- Activity Store ---- */
static void ah_fprint_activity_json(FILE *out, const synapse_activity_v2 *h, uint64_t now_epoch) {
    bool expired = (now_epoch > 0U && h->expires_at > 0U && now_epoch >= h->expires_at);
    fputs("{\"id\":", out); ah_fprint_json_str(out, h->id);
    fputs(",\"peer\":", out); ah_fprint_json_str(out, h->peer);
    fputs(",\"sourceOs\":", out); ah_fprint_json_str(out, h->source_os);
    fputs(",\"resourceId\":", out); ah_fprint_json_str(out, h->resource_id);
    fputs(",\"appId\":", out); ah_fprint_json_str(out, h->app_id);
    fputs(",\"family\":", out); ah_fprint_json_str(out, synapse_activity_family_name(h->family));
    fputs(",\"uri\":", out); ah_fprint_json_str(out, h->uri);
    fputs(",\"relativePath\":", out); ah_fprint_json_str(out, h->relative_path);
    fputs(",\"documentRevision\":", out); ah_fprint_json_str(out, h->document_revision);
    fputs(",\"title\":", out); ah_fprint_json_str(out, h->title);
    fputs(",\"openMode\":", out); ah_fprint_json_str(out, synapse_activity_open_mode_name(h->open_mode));
    fprintf(out,
            ",\"page\":%d,\"cursorLine\":%d,\"cursorColumn\":%d,"
            "\"selStartLine\":%d,\"selStartCol\":%d,\"selEndLine\":%d,\"selEndCol\":%d,"
            "\"playbackPositionMs\":%" PRId64 ","
            "\"createdAt\":%" PRIu64 ",\"expiresAt\":%" PRIu64 ",\"ttlSeconds\":%u,"
            "\"expired\":%s,\"originProven\":%s,\"trust\":",
            h->page, h->cursor_line, h->cursor_column,
            h->selection_start_line, h->selection_start_col,
            h->selection_end_line, h->selection_end_col,
            h->playback_position_ms,
            h->created_at, h->expires_at, h->ttl_seconds,
            expired ? "true" : "false",
            h->origin_proven ? "true" : "false");
    ah_fprint_json_str(out, h->trust[0] ? h->trust : "unattested");
    fputs(",\"logicalState\":", out);
    fputs(h->logical_state_json[0] ? h->logical_state_json : "{}", out);
    fputc('}', out);
}

static int ah_save_activities(const char *state_dir, const synapse_activity_v2 *items, size_t count) {
    char dst[2048], tmp[2048];
    snprintf(dst, sizeof(dst), "%s/%s", state_dir, ACTIVITIES_FILENAME);
    FILE *fp = ah_open_tmp_private(state_dir, ACTIVITIES_FILENAME, tmp, sizeof(tmp));
    if (!fp) return -1;
    fputs("{\"schema\":\"" SYNAPSE_ACTIVITY_STORE_SCHEMA_V2 "\",\"items\":[", fp);
    for (size_t i = 0U; i < count; ++i) {
        if (i > 0U) fputc(',', fp);
        ah_fprint_activity_json(fp, &items[i], 0U);
    }
    fputs("]}\n", fp);
    return ah_commit_tmp_private(fp, tmp, dst, ferror(fp) == 0);
}

int synapse_activity_load_all(const char *state_dir,
                              synapse_activity_v2 out_items[SYNAPSE_ACTIVITY_MAX_RECORDS],
                              size_t *count_out) {
    if (!state_dir || !out_items || !count_out) return -1;
    *count_out = 0U;
    char path[2048];
    snprintf(path, sizeof(path), "%s/%s", state_dir, ACTIVITIES_FILENAME);
    size_t len = 0U;
    char *raw = ah_read_file(path, &len);
    if (!raw) return 0;
    if (!strstr(raw, "\"" SYNAPSE_ACTIVITY_STORE_SCHEMA_V2 "\"")) {
        free(raw);
        return -1;
    }
    const char *p = strstr(raw, "\"items\"");
    if (!p) { free(raw); return 0; }
    p = strchr(p, '[');
    if (!p) { free(raw); return -1; }
    ++p;
    const char *end = raw + len;
    while (p < end && *count_out < SYNAPSE_ACTIVITY_MAX_RECORDS) {
        p = ah_ws(p);
        if (*p == ']') break;
        if (*p == ',') { ++p; continue; }
        if (*p != '{') { free(raw); return -1; }
        const char *close = ah_find_matching_brace(p, end);
        if (!close) { free(raw); return -1; }
        char r[64];
        if (ah_parse_activity_object(p, close + 1, &out_items[*count_out], false, r, sizeof(r)) == 0) {
            ++(*count_out);
        }
        p = close + 1;
    }
    free(raw);
    return 0;
}

int synapse_activity_record(const char *state_dir,
                            const char *peer_id,
                            const char *doc,
                            size_t len,
                            bool origin_proven,
                            const char *trust,
                            uint64_t now_epoch,
                            synapse_activity_v2 *out_item,
                            char *reason_out,
                            size_t reason_cap) {
    if (!state_dir || !ah_peer_id_valid(peer_id) || !doc) {
        ah_set_reason(reason_out, reason_cap, "activity-arguments");
        return -1;
    }
    synapse_activity_v2 item;
    if (synapse_activity_from_wire_json(doc, len, &item, reason_out, reason_cap) != 0) {
        return -1;
    }
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    bool verified = origin_proven && trust && strcmp(trust, "verified") == 0;
    snprintf(item.peer, sizeof(item.peer), "%s", peer_id);
    item.origin_proven = verified;
    snprintf(item.trust, sizeof(item.trust), "%s", verified ? "verified" : "unattested");
    if (item.created_at == 0U) item.created_at = now;
    item.expires_at = now + item.ttl_seconds;

    static unsigned seq = 0U;
    snprintf(item.id, sizeof(item.id), "act-%" PRIu64 "-%04x", now, (unsigned)((now ^ (++seq) ^ (len << 4)) & 0xFFFFU));

    synapse_activity_v2 items[SYNAPSE_ACTIVITY_MAX_RECORDS];
    size_t count = 0U;
    if (synapse_activity_load_all(state_dir, items, &count) != 0) {
        ah_set_reason(reason_out, reason_cap, "activity-store-load");
        return -1;
    }
    if (count >= SYNAPSE_ACTIVITY_MAX_RECORDS) {
        size_t w = 0U;
        for (size_t i = 0U; i < count; ++i) {
            if (items[i].expires_at > now) items[w++] = items[i];
        }
        count = w;
    }
    if (count >= SYNAPSE_ACTIVITY_MAX_RECORDS) {
        ah_set_reason(reason_out, reason_cap, "activity-capacity");
        return -1;
    }
    items[count++] = item;
    if (ah_save_activities(state_dir, items, count) != 0) {
        ah_set_reason(reason_out, reason_cap, "activity-store-save");
        return -1;
    }
    if (out_item) *out_item = item;
    ah_set_reason(reason_out, reason_cap, "recorded");
    return 0;
}

int synapse_activity_find(const char *state_dir, const char *id, synapse_activity_v2 *out_item) {
    if (!state_dir || !synapse_activity_token_valid(id) || !out_item) return -1;
    synapse_activity_v2 items[SYNAPSE_ACTIVITY_MAX_RECORDS];
    size_t count = 0U;
    if (synapse_activity_load_all(state_dir, items, &count) != 0) return -1;
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(items[i].id, id) == 0) {
            *out_item = items[i];
            return 0;
        }
    }
    return -1;
}

int synapse_activity_remove(const char *state_dir, const char *id, char *reason_out, size_t reason_cap) {
    if (!state_dir || !synapse_activity_token_valid(id)) {
        ah_set_reason(reason_out, reason_cap, "invalid-token");
        return -1;
    }
    synapse_activity_v2 items[SYNAPSE_ACTIVITY_MAX_RECORDS];
    size_t count = 0U;
    if (synapse_activity_load_all(state_dir, items, &count) != 0) {
        ah_set_reason(reason_out, reason_cap, "activity-store-load");
        return -1;
    }
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(items[i].id, id) == 0) {
            memmove(&items[i], &items[i + 1U], (count - i - 1U) * sizeof(items[0]));
            --count;
            if (ah_save_activities(state_dir, items, count) != 0) {
                ah_set_reason(reason_out, reason_cap, "activity-store-save");
                return -1;
            }
            ah_set_reason(reason_out, reason_cap, "removed");
            return 0;
        }
    }
    ah_set_reason(reason_out, reason_cap, "unknown-activity");
    return -1;
}

int synapse_activity_write_list_json(FILE *out,
                                     const synapse_activity_v2 *items,
                                     size_t count,
                                     uint64_t now_epoch) {
    if (!out) return -1;
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    fprintf(out, "{\"schema\":\"" SYNAPSE_ACTIVITY_LIST_SCHEMA_V2 "\",\"count\":%zu,\"activities\":[", count);
    for (size_t i = 0U; i < count; ++i) {
        if (i > 0U) fputc(',', out);
        ah_fprint_activity_json(out, &items[i], now);
    }
    fputs("]}\n", out);
    return ferror(out) ? -1 : 0;
}

int synapse_activity_write_list_text(FILE *out,
                                     const synapse_activity_v2 *items,
                                     size_t count,
                                     uint64_t now_epoch) {
    if (!out) return -1;
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    fprintf(out, "pending activities (v2): %zu\n", count);
    for (size_t i = 0U; i < count; ++i) {
        const synapse_activity_v2 *h = &items[i];
        bool exp = (now > 0U && h->expires_at > 0U && now >= h->expires_at);
        fprintf(out, "  %s from %s app=%s family=%s target=%s line=%d:%d page=%d pos=%" PRId64 "ms rev=%s (%s)\n",
                h->id, h->peer, h->app_id, synapse_activity_family_name(h->family),
                h->relative_path[0] ? h->relative_path : (h->uri[0] ? h->uri : h->resource_id),
                h->cursor_line, h->cursor_column, h->page, h->playback_position_ms,
                h->document_revision[0] ? h->document_revision : "-",
                exp ? "expired" : "active");
    }
    return ferror(out) ? -1 : 0;
}

/* ---- Declarative Local Handler Registry ---- */
static int ah_save_handlers(const char *state_dir, const synapse_activity_handler *hs, size_t count) {
    char dst[2048], tmp[2048];
    snprintf(dst, sizeof(dst), "%s/%s", state_dir, HANDLERS_FILENAME);
    FILE *fp = ah_open_tmp_private(state_dir, HANDLERS_FILENAME, tmp, sizeof(tmp));
    if (!fp) return -1;
    int rc = synapse_activity_handlers_write_json(fp, hs, count);
    return ah_commit_tmp_private(fp, tmp, dst, rc == 0 && ferror(fp) == 0);
}

int synapse_activity_handler_load_all(const char *state_dir,
                                      synapse_activity_handler out_handlers[SYNAPSE_ACTIVITY_MAX_HANDLERS],
                                      size_t *count_out) {
    if (!state_dir || !out_handlers || !count_out) return -1;
    *count_out = 0U;
    char path[2048];
    snprintf(path, sizeof(path), "%s/%s", state_dir, HANDLERS_FILENAME);
    size_t len = 0U;
    char *raw = ah_read_file(path, &len);
    if (!raw) return 0;
    if (!strstr(raw, "\"" SYNAPSE_ACTIVITY_HANDLER_SCHEMA_V1 "\"")) {
        free(raw);
        return -1;
    }
    const char *p = strstr(raw, "\"handlers\"");
    if (!p) { free(raw); return 0; }
    p = strchr(p, '[');
    if (!p) { free(raw); return -1; }
    ++p;
    const char *end = raw + len;
    while (p < end && *count_out < SYNAPSE_ACTIVITY_MAX_HANDLERS) {
        p = ah_ws(p);
        if (*p == ']') break;
        if (*p == ',') { ++p; continue; }
        if (*p != '{') { free(raw); return -1; }
        const char *close = ah_find_matching_brace(p, end);
        if (!close) { free(raw); return -1; }
        synapse_activity_handler h;
        memset(&h, 0, sizeof(h));
        const char *k;
        char fam_s[32] = {0};
        if ((k = ah_find_key_in_range(p, close + 1, "appId"))) (void)ah_parse_json_str_val(k, h.app_id, sizeof(h.app_id));
        if ((k = ah_find_key_in_range(p, close + 1, "family"))) {
            (void)ah_parse_json_str_val(k, fam_s, sizeof(fam_s));
            if (synapse_activity_family_parse(fam_s, &h.family)) h.match_family = true;
        }
        if ((k = ah_find_key_in_range(p, close + 1, "executable"))) (void)ah_parse_json_str_val(k, h.executable, sizeof(h.executable));
        if ((k = ah_find_key_in_range(p, close + 1, "workspaceRoot"))) (void)ah_parse_json_str_val(k, h.workspace_root, sizeof(h.workspace_root));
        if ((k = ah_find_key_in_range(p, close + 1, "args")) && *k == '[') {
            const char *ap = k + 1;
            while (ap < close && h.arg_count < SYNAPSE_ACTIVITY_MAX_ARGS) {
                ap = ah_ws(ap);
                if (*ap == ']') break;
                if (*ap == ',') { ++ap; continue; }
                if (!ah_parse_json_str_val(ap, h.args[h.arg_count], sizeof(h.args[0]))) break;
                ++h.arg_count;
                ap = ah_skip_json_str(ap);
                if (!ap) break;
            }
        }
        if (synapse_activity_app_id_valid(h.app_id) && ah_abs_exec_valid(h.executable)) {
            out_handlers[(*count_out)++] = h;
        }
        p = close + 1;
    }
    free(raw);
    return 0;
}

int synapse_activity_handler_register(const char *state_dir,
                                      const synapse_activity_handler *handler,
                                      char *reason_out,
                                      size_t reason_cap) {
    if (!state_dir || !handler) {
        ah_set_reason(reason_out, reason_cap, "handler-arguments");
        return -1;
    }
    if (!synapse_activity_app_id_valid(handler->app_id)) {
        ah_set_reason(reason_out, reason_cap, "handler-app-id");
        return -1;
    }
    if (!ah_abs_exec_valid(handler->executable)) {
        ah_set_reason(reason_out, reason_cap, "handler-executable-must-be-absolute");
        return -1;
    }
    if (handler->workspace_root[0] && !ah_no_ctrl(handler->workspace_root, 511U)) {
        ah_set_reason(reason_out, reason_cap, "handler-workspace-root");
        return -1;
    }
    if (handler->arg_count > SYNAPSE_ACTIVITY_MAX_ARGS) {
        ah_set_reason(reason_out, reason_cap, "handler-arg-count");
        return -1;
    }
    for (size_t i = 0U; i < handler->arg_count; ++i) {
        if (!ah_no_ctrl(handler->args[i], 127U)) {
            ah_set_reason(reason_out, reason_cap, "handler-arg-invalid");
            return -1;
        }
    }
    synapse_activity_handler hs[SYNAPSE_ACTIVITY_MAX_HANDLERS];
    size_t count = 0U;
    if (synapse_activity_handler_load_all(state_dir, hs, &count) != 0) {
        ah_set_reason(reason_out, reason_cap, "handler-store-load");
        return -1;
    }
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(hs[i].app_id, handler->app_id) == 0 &&
            hs[i].match_family == handler->match_family &&
            (!hs[i].match_family || hs[i].family == handler->family)) {
            hs[i] = *handler;
            if (ah_save_handlers(state_dir, hs, count) != 0) {
                ah_set_reason(reason_out, reason_cap, "handler-store-save");
                return -1;
            }
            ah_set_reason(reason_out, reason_cap, "updated");
            return 0;
        }
    }
    if (count >= SYNAPSE_ACTIVITY_MAX_HANDLERS) {
        ah_set_reason(reason_out, reason_cap, "handler-capacity");
        return -1;
    }
    hs[count++] = *handler;
    if (ah_save_handlers(state_dir, hs, count) != 0) {
        ah_set_reason(reason_out, reason_cap, "handler-store-save");
        return -1;
    }
    ah_set_reason(reason_out, reason_cap, "registered");
    return 0;
}

int synapse_activity_handler_remove(const char *state_dir, const char *app_id) {
    if (!state_dir || !synapse_activity_app_id_valid(app_id)) return -1;
    synapse_activity_handler hs[SYNAPSE_ACTIVITY_MAX_HANDLERS];
    size_t count = 0U;
    if (synapse_activity_handler_load_all(state_dir, hs, &count) != 0) return -1;
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(hs[i].app_id, app_id) == 0) {
            memmove(&hs[i], &hs[i + 1U], (count - i - 1U) * sizeof(hs[0]));
            --count;
            return ah_save_handlers(state_dir, hs, count);
        }
    }
    return -1;
}

const synapse_activity_handler *synapse_activity_handler_match(
    const synapse_activity_handler *handlers,
    size_t count,
    const char *app_id,
    synapse_activity_family family) {
    if (!handlers || count == 0U || !app_id) return NULL;
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(handlers[i].app_id, app_id) == 0) return &handlers[i];
    }
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(handlers[i].app_id, "*") == 0 &&
            handlers[i].match_family && handlers[i].family == family) {
            return &handlers[i];
        }
    }
    return NULL;
}

int synapse_activity_handlers_write_json(FILE *out,
                                         const synapse_activity_handler *handlers,
                                         size_t count) {
    if (!out) return -1;
    fprintf(out, "{\"schema\":\"" SYNAPSE_ACTIVITY_HANDLER_SCHEMA_V1 "\",\"count\":%zu,\"handlers\":[", count);
    for (size_t i = 0U; i < count; ++i) {
        if (i > 0U) fputc(',', out);
        const synapse_activity_handler *h = &handlers[i];
        fputs("{\"appId\":", out); ah_fprint_json_str(out, h->app_id);
        if (h->match_family) {
            fputs(",\"family\":", out);
            ah_fprint_json_str(out, synapse_activity_family_name(h->family));
        }
        fputs(",\"executable\":", out); ah_fprint_json_str(out, h->executable);
        fputs(",\"workspaceRoot\":", out); ah_fprint_json_str(out, h->workspace_root);
        fputs(",\"args\":[", out);
        for (size_t j = 0U; j < h->arg_count; ++j) {
            if (j > 0U) fputc(',', out);
            ah_fprint_json_str(out, h->args[j]);
        }
        fputs("]}", out);
    }
    fputs("]}\n", out);
    return ferror(out) ? -1 : 0;
}

/* ---- Conflict Detection, Safe Placeholder Substitution & Non-Shell Launcher ---- */
static void ah_join_path(const char *root, const char *rel, char *out, size_t cap) {
    size_t rlen = strlen(root);
#if defined(_WIN32)
    char sep = '\\';
#else
    char sep = '/';
#endif
    bool need_sep = (rlen > 0U && root[rlen - 1U] != '/' && root[rlen - 1U] != '\\');
    snprintf(out, cap, "%s%s%s", root, need_sep ? (sep == '\\' ? "\\" : "/") : "", rel);
#if defined(_WIN32)
    for (size_t i = 0U; out[i]; ++i) {
        if (out[i] == '/') out[i] = '\\';
    }
#endif
}

static void ah_substitute_arg(const char *tmpl,
                              const synapse_activity_v2 *item,
                              const synapse_activity_resume_plan *plan,
                              char *out,
                              size_t cap) {
    size_t o = 0U;
    out[0] = '\0';
    for (size_t i = 0U; tmpl[i] && o + 1U < cap;) {
        if (tmpl[i] == '{') {
            const char *close = strchr(tmpl + i + 1, '}');
            if (close) {
                size_t klen = (size_t)(close - (tmpl + i + 1));
                const char *key = tmpl + i + 1;
                char numbuf[48];
                const char *rep = NULL;
                if (klen == 4U && strncmp(key, "file", 4) == 0) rep = plan->resolved_file;
                else if (klen == 3U && strncmp(key, "uri", 3) == 0) rep = item->uri;
                else if (klen == 4U && strncmp(key, "line", 4) == 0) { snprintf(numbuf, sizeof(numbuf), "%d", item->cursor_line); rep = numbuf; }
                else if (klen == 6U && strncmp(key, "column", 6) == 0) { snprintf(numbuf, sizeof(numbuf), "%d", item->cursor_column); rep = numbuf; }
                else if (klen == 4U && strncmp(key, "page", 4) == 0) { snprintf(numbuf, sizeof(numbuf), "%d", item->page); rep = numbuf; }
                else if (klen == 14U && strncmp(key, "sel_start_line", 14) == 0) { snprintf(numbuf, sizeof(numbuf), "%d", item->selection_start_line); rep = numbuf; }
                else if (klen == 13U && strncmp(key, "sel_start_col", 13) == 0) { snprintf(numbuf, sizeof(numbuf), "%d", item->selection_start_col); rep = numbuf; }
                else if (klen == 12U && strncmp(key, "sel_end_line", 12) == 0) { snprintf(numbuf, sizeof(numbuf), "%d", item->selection_end_line); rep = numbuf; }
                else if (klen == 11U && strncmp(key, "sel_end_col", 11) == 0) { snprintf(numbuf, sizeof(numbuf), "%d", item->selection_end_col); rep = numbuf; }
                else if (klen == 11U && strncmp(key, "position_ms", 11) == 0) { snprintf(numbuf, sizeof(numbuf), "%" PRId64, item->playback_position_ms); rep = numbuf; }
                else if (klen == 11U && strncmp(key, "resource_id", 11) == 0) rep = item->resource_id;
                else if (klen == 8U && strncmp(key, "revision", 8) == 0) rep = item->document_revision;
                else if (klen == 9U && strncmp(key, "open_mode", 9) == 0) rep = synapse_activity_open_mode_name(item->open_mode);
                else if (klen == 5U && strncmp(key, "title", 5) == 0) rep = item->title;
                else if (klen == 7U && strncmp(key, "sidecar", 7) == 0) rep = plan->sidecar_path;
                if (rep) {
                    size_t rlen = strlen(rep);
                    if (o + rlen >= cap) rlen = cap - o - 1U;
                    memcpy(out + o, rep, rlen);
                    o += rlen;
                    out[o] = '\0';
                    i = (size_t)(close - tmpl) + 1U;
                    continue;
                }
            }
        }
        out[o++] = tmpl[i++];
        out[o] = '\0';
    }
}

static int ah_write_conflict_sidecar(const char *state_dir,
                                     const synapse_activity_v2 *item,
                                     const synapse_activity_resume_plan *plan,
                                     char sidecar_out[1024]) {
    char cdir[900];
    snprintf(cdir, sizeof(cdir), "%s/conflicts", state_dir);
    (void)ah_mkdir_private(state_dir);
    (void)ah_mkdir_private(cdir);
    snprintf(sidecar_out, 1024, "%s/%s.json", cdir, item->id[0] ? item->id : "activity");
    char tmp[1152];
    FILE *fp = ah_open_tmp_private(cdir, "conflict", tmp, sizeof(tmp));
    if (!fp) return -1;
    fputs("{\"schema\":\"synapse.continuity.activity-conflict/v2\",\"activityId\":", fp);
    ah_fprint_json_str(fp, item->id);
    fputs(",\"resolvedFile\":", fp);
    ah_fprint_json_str(fp, plan->resolved_file);
    fputs(",\"localRevision\":", fp);
    ah_fprint_json_str(fp, plan->local_revision);
    fputs(",\"remoteRevision\":", fp);
    ah_fprint_json_str(fp, plan->remote_revision);
    fprintf(fp, ",\"cursorLine\":%d,\"cursorColumn\":%d,\"page\":%d}\n",
            item->cursor_line, item->cursor_column, item->page);
    return ah_commit_tmp_private(fp, tmp, sidecar_out, ferror(fp) == 0);
}

int synapse_activity_plan_resume(const char *state_dir,
                                 const synapse_activity_v2 *item,
                                 const char *local_file_override,
                                 synapse_conflict_policy policy,
                                 synapse_activity_resume_plan *out_plan) {
    if (!state_dir || !item || !out_plan) return -1;
    memset(out_plan, 0, sizeof(*out_plan));
    snprintf(out_plan->remote_revision, sizeof(out_plan->remote_revision), "%s", item->document_revision);

    synapse_activity_handler hs[SYNAPSE_ACTIVITY_MAX_HANDLERS];
    size_t hcount = 0U;
    (void)synapse_activity_handler_load_all(state_dir, hs, &hcount);
    const synapse_activity_handler *h = synapse_activity_handler_match(hs, hcount, item->app_id, item->family);

    if (local_file_override && local_file_override[0]) {
        snprintf(out_plan->resolved_file, sizeof(out_plan->resolved_file), "%s", local_file_override);
    } else if (h && h->workspace_root[0] && item->relative_path[0]) {
        ah_join_path(h->workspace_root, item->relative_path,
                     out_plan->resolved_file, sizeof(out_plan->resolved_file));
    }

    if (strncmp(item->document_revision, "sha256:", 7) == 0 && out_plan->resolved_file[0]) {
        if (synapse_activity_hash_file_sha256(out_plan->resolved_file, out_plan->local_revision) != 0) {
            out_plan->conflict_status = SYNAPSE_CONFLICT_LOCAL_MISSING;
            out_plan->requires_resolution = true;
            out_plan->keep_pending = true;
            out_plan->can_launch = false;
            snprintf(out_plan->reason, sizeof(out_plan->reason), "%s", "local-missing");
        } else if (strcmp(out_plan->local_revision, item->document_revision) == 0) {
            out_plan->conflict_status = SYNAPSE_CONFLICT_MATCHED;
            snprintf(out_plan->reason, sizeof(out_plan->reason), "%s", "revision-matched");
        } else {
            out_plan->conflict_status = SYNAPSE_CONFLICT_MISMATCH;
            switch (policy) {
                case SYNAPSE_CONFLICT_POLICY_OPEN_LOCAL:
                    out_plan->requires_resolution = false;
                    out_plan->keep_pending = false;
                    snprintf(out_plan->reason, sizeof(out_plan->reason), "%s", "resolved-open-local-at-anchor");
                    break;
                case SYNAPSE_CONFLICT_POLICY_SIDE_BY_SIDE:
                    if (ah_write_conflict_sidecar(state_dir, item, out_plan, out_plan->sidecar_path) != 0) {
                        out_plan->requires_resolution = true;
                        out_plan->keep_pending = true;
                        snprintf(out_plan->reason, sizeof(out_plan->reason), "%s", "sidecar-write-failed");
                    } else {
                        out_plan->requires_resolution = false;
                        out_plan->keep_pending = false;
                        snprintf(out_plan->reason, sizeof(out_plan->reason), "%s", "resolved-open-side-by-side");
                    }
                    break;
                case SYNAPSE_CONFLICT_POLICY_TRANSFER_FIRST:
                    out_plan->requires_resolution = true;
                    out_plan->keep_pending = true;
                    snprintf(out_plan->reason, sizeof(out_plan->reason), "%s", "transfer-latest-first");
                    break;
                case SYNAPSE_CONFLICT_POLICY_ABORT:
                default:
                    out_plan->requires_resolution = true;
                    out_plan->keep_pending = true;
                    snprintf(out_plan->reason, sizeof(out_plan->reason), "%s", "revision-mismatch");
                    break;
            }
        }
    } else {
        out_plan->conflict_status = SYNAPSE_CONFLICT_NONE;
        snprintf(out_plan->reason, sizeof(out_plan->reason), "%s", h ? "ready" : "no-handler-registered");
    }

    if (h) {
        snprintf(out_plan->handler_app_id, sizeof(out_plan->handler_app_id), "%s", h->app_id);
        snprintf(out_plan->executable, sizeof(out_plan->executable), "%s", h->executable);
        snprintf(out_plan->argv[0], sizeof(out_plan->argv[0]), "%s", h->executable);
        out_plan->argc = 1U;
        for (size_t i = 0U; i < h->arg_count && out_plan->argc <= SYNAPSE_ACTIVITY_MAX_ARGS; ++i) {
            ah_substitute_arg(h->args[i], item, out_plan,
                              out_plan->argv[out_plan->argc], sizeof(out_plan->argv[0]));
            ++out_plan->argc;
        }
        if (!out_plan->requires_resolution) {
            out_plan->can_launch = true;
        }
    } else {
        out_plan->can_launch = false;
    }
    return 0;
}

int synapse_activity_execute_plan(const synapse_activity_resume_plan *plan) {
    if (!plan || !plan->can_launch || !plan->executable[0] || !ah_abs_exec_valid(plan->executable)) {
        return -1;
    }
#if defined(_WIN32)
    /* Build safely quoted Windows command line without invoking cmd.exe. */
    char cmdline[8192];
    size_t u = 0U;
    cmdline[0] = '\0';
    for (size_t i = 0U; i < plan->argc; ++i) {
        if (i > 0U && !ah_buf_append(cmdline, sizeof(cmdline), &u, " ")) return -1;
        if (!ah_buf_append(cmdline, sizeof(cmdline), &u, "\"")) return -1;
        for (const char *s = plan->argv[i]; *s; ++s) {
            if (*s == '"') {
                if (!ah_buf_append(cmdline, sizeof(cmdline), &u, "\\\"")) return -1;
            } else if (u + 1U < sizeof(cmdline)) {
                cmdline[u++] = *s;
                cmdline[u] = '\0';
            } else {
                return -1;
            }
        }
        if (!ah_buf_append(cmdline, sizeof(cmdline), &u, "\"")) return -1;
    }
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    if (!CreateProcessA(plan->executable, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        return -1;
    }
    WaitForSingleObject(pi.hProcess, 5000U);
    DWORD exit_code = 1U;
    (void)GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exit_code == 0U ? 0 : -1;
#else
    char *argv_ptrs[SYNAPSE_ACTIVITY_MAX_ARGS + 2];
    for (size_t i = 0U; i < plan->argc; ++i) {
        argv_ptrs[i] = (char *)plan->argv[i];
    }
    argv_ptrs[plan->argc] = NULL;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execv(plan->executable, argv_ptrs);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
#endif
}

int synapse_activity_resume_plan_write_json(FILE *out,
                                            const synapse_activity_v2 *item,
                                            const synapse_activity_resume_plan *plan,
                                            bool consumed,
                                            bool launched) {
    if (!out || !item || !plan) return -1;
    fputs("{\"schema\":\"" SYNAPSE_ACTIVITY_RESUME_SCHEMA_V2 "\",\"id\":", out);
    ah_fprint_json_str(out, item->id);
    fputs(",\"appId\":", out); ah_fprint_json_str(out, item->app_id);
    fputs(",\"family\":", out); ah_fprint_json_str(out, synapse_activity_family_name(item->family));
    fputs(",\"conflictStatus\":", out); ah_fprint_json_str(out, synapse_conflict_status_name(plan->conflict_status));
    fprintf(out, ",\"requiresResolution\":%s,\"canLaunch\":%s,\"keepPending\":%s,\"consumed\":%s,\"launched\":%s",
            plan->requires_resolution ? "true" : "false",
            plan->can_launch ? "true" : "false",
            plan->keep_pending ? "true" : "false",
            consumed ? "true" : "false",
            launched ? "true" : "false");
    fputs(",\"localRevision\":", out); ah_fprint_json_str(out, plan->local_revision);
    fputs(",\"remoteRevision\":", out); ah_fprint_json_str(out, plan->remote_revision);
    fputs(",\"resolvedFile\":", out); ah_fprint_json_str(out, plan->resolved_file);
    fputs(",\"sidecarPath\":", out); ah_fprint_json_str(out, plan->sidecar_path);
    fputs(",\"handlerAppId\":", out); ah_fprint_json_str(out, plan->handler_app_id);
    fputs(",\"executable\":", out); ah_fprint_json_str(out, plan->executable);
    fputs(",\"reason\":", out); ah_fprint_json_str(out, plan->reason);
    fputs(",\"argv\":[", out);
    for (size_t i = 0U; i < plan->argc; ++i) {
        if (i > 0U) fputc(',', out);
        ah_fprint_json_str(out, plan->argv[i]);
    }
    fputs("]}\n", out);
    return ferror(out) ? -1 : 0;
}
