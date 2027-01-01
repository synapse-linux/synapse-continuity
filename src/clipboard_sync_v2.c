// SPDX-License-Identifier: MIT
// M06: Pure-C17 Universal Opt-In Multi-MIME Clipboard Sync v2.
#include "clipboard_sync_v2.h"
#include "synapse/continuity_handoff_sdk.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define cs_mkdir(p) _mkdir(p)
#define cs_chmod(p, m) ((void)0)
#else
#include <unistd.h>
#define cs_mkdir(p) mkdir((p), 0700)
#define cs_chmod(p, m) chmod((p), (m))
#endif

/* Built-in Base64 codec (RFC 4648 standard alphabet) */
static const char B64_TAB[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_encoded_len(size_t n) {
    return ((n + 2U) / 3U) * 4U;
}

static void b64_encode(const uint8_t *in, size_t n, char *out) {
    size_t j = 0;
    for (size_t i = 0; i < n; i += 3U) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1U < n) v |= (uint32_t)in[i + 1U] << 8;
        if (i + 2U < n) v |= (uint32_t)in[i + 2U];
        out[j++] = B64_TAB[(v >> 18) & 63U];
        out[j++] = B64_TAB[(v >> 12) & 63U];
        out[j++] = (i + 1U < n) ? B64_TAB[(v >> 6) & 63U] : '=';
        out[j++] = (i + 2U < n) ? B64_TAB[v & 63U] : '=';
    }
    out[j] = '\0';
}

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int b64_decode(const char *in, size_t in_len, uint8_t **out_buf, size_t *out_len) {
    if (!in || !out_buf || !out_len || (in_len % 4U) != 0U) return -1;
    size_t cap = (in_len / 4U) * 3U;
    uint8_t *buf = (uint8_t *)malloc(cap > 0U ? cap : 1U);
    if (!buf) return -1;
    size_t j = 0;
    for (size_t i = 0; i < in_len; i += 4U) {
        int a = b64_val((unsigned char)in[i]);
        int b = b64_val((unsigned char)in[i + 1U]);
        int c = (in[i + 2U] == '=') ? -2 : b64_val((unsigned char)in[i + 2U]);
        int d = (in[i + 3U] == '=') ? -2 : b64_val((unsigned char)in[i + 3U]);
        if (a < 0 || b < 0 || c == -1 || d == -1) {
            free(buf);
            return -1;
        }
        uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12) |
                     ((c >= 0 ? (uint32_t)c : 0U) << 6) | (d >= 0 ? (uint32_t)d : 0U);
        buf[j++] = (uint8_t)((v >> 16) & 0xFFU);
        if (c >= 0) buf[j++] = (uint8_t)((v >> 8) & 0xFFU);
        if (d >= 0) buf[j++] = (uint8_t)(v & 0xFFU);
    }
    *out_buf = buf;
    *out_len = j;
    return 0;
}

static void sha256_hex_buf(const uint8_t *data, size_t len, char out[65]) {
    static unsigned int seq = 0U;
    char tmp[128];
#ifdef _WIN32
    snprintf(tmp, sizeof(tmp), "synapse-cs2-hash-%u.tmp", ++seq);
#else
    snprintf(tmp, sizeof(tmp), "/tmp/synapse-cs2-hash-%lu-%u.tmp",
             (unsigned long)getpid(), ++seq);
#endif
    FILE *fp = fopen(tmp, "wb");
    if (!fp) { out[0] = '\0'; return; }
    if (data && len > 0U) (void)fwrite(data, 1U, len, fp);
    fclose(fp);
    char rev[96] = "";
    if (synapse_activity_hash_file_sha256(tmp, rev) == 0 && strncmp(rev, "sha256:", 7) == 0) {
        memcpy(out, rev + 7, 64U);
        out[64] = '\0';
    } else {
        out[0] = '\0';
    }
    remove(tmp);
}

static void make_item_id(const char *sha256_hex, uint64_t now_epoch, char out[48]) {
    snprintf(out, 48U, "cs2-%08llx-%.12s",
             (unsigned long long)(now_epoch & 0xFFFFFFFFULL),
             (sha256_hex && strlen(sha256_hex) >= 12U) ? sha256_hex : "000000000000");
}

static void json_escape(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; ++p) {
        if (*p == '"' || *p == '\\') { fputc('\\', out); fputc(*p, out); }
        else if (*p == '\n') fputs("\\n", out);
        else if (*p == '\r') fputs("\\r", out);
        else if (*p == '\t') fputs("\\t", out);
        else if (*p >= 0x20U) fputc(*p, out);
    }
    fputc('"', out);
}

static void set_reason(char *out, size_t cap, const char *msg) {
    if (out && cap > 0U) {
        snprintf(out, cap, "%s", msg ? msg : "error");
    }
}

static bool extract_json_str(const char *json, const char *key, char *out, size_t cap) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    size_t i = 0;
    while (*p && *p != '"' && i + 1U < cap) {
        if (*p == '\\' && p[1]) {
            ++p;
            if (*p == 'n') out[i++] = '\n';
            else if (*p == 'r') out[i++] = '\r';
            else if (*p == 't') out[i++] = '\t';
            else out[i++] = *p;
            ++p;
        } else {
            out[i++] = *p++;
        }
    }
    out[i] = '\0';
    return true;
}

static bool extract_json_u64(const char *json, const char *key, uint64_t *out) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') ++p;
    if (!isdigit((unsigned char)*p)) return false;
    *out = strtoull(p, NULL, 10);
    return true;
}

static char *read_entire_file(const char *path, size_t *len_out) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    size_t cap = 4096U, len = 0U;
    char *buf = (char *)malloc(cap);
    if (!buf) { fclose(fp); return NULL; }
    for (;;) {
        if (len + 1025U > cap) {
            cap *= 2U;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); fclose(fp); return NULL; }
            buf = nb;
        }
        size_t got = fread(buf + len, 1U, 1024U, fp);
        len += got;
        if (got < 1024U) break;
    }
    fclose(fp);
    buf[len] = '\0';
    if (len_out) *len_out = len;
    return buf;
}

static int atomic_write_0600(const char *path, const void *data, size_t len) {
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return -1;
    bool ok = (len == 0U) || (fwrite(data, 1U, len, fp) == len);
    if (fclose(fp) != 0 || !ok) {
        remove(tmp);
        return -1;
    }
    cs_chmod(tmp, 0600);
    remove(path);
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    cs_chmod(path, 0600);
    return 0;
}

static void mkdir_p_0700(const char *path) {
    if (!path || !path[0]) return;
    char tmp[1088];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    while (len > 1U && (tmp[len - 1U] == '/' || tmp[len - 1U] == '\\')) {
        tmp[--len] = '\0';
    }
    size_t start = 1U;
#ifdef _WIN32
    if (len >= 2U && isalpha((unsigned char)tmp[0]) && tmp[1] == ':') {
        start = 3U;
    }
#endif
    for (size_t i = start; i < len; ++i) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            char sep = tmp[i];
            tmp[i] = '\0';
            cs_mkdir(tmp);
            tmp[i] = sep;
        }
    }
    cs_mkdir(tmp);
}

static void ensure_spool_dir(const char *state_dir, char out[1024]) {
    mkdir_p_0700(state_dir);
    snprintf(out, 1024U, "%s/clipsync-v2", state_dir);
    mkdir_p_0700(out);
    cs_chmod(out, 0700);
}

const char *synapse_clipsync_dir_name(synapse_clipsync_direction dir) {
    switch (dir) {
    case SYNAPSE_CLIPDIR_SEND: return "send";
    case SYNAPSE_CLIPDIR_RECEIVE: return "receive";
    case SYNAPSE_CLIPDIR_BIDIRECTIONAL: return "bidirectional";
    case SYNAPSE_CLIPDIR_OFF:
    default: return "off";
    }
}

bool synapse_clipsync_dir_parse(const char *name, synapse_clipsync_direction *out) {
    if (!name || !out) return false;
    if (strcmp(name, "off") == 0) { *out = SYNAPSE_CLIPDIR_OFF; return true; }
    if (strcmp(name, "send") == 0) { *out = SYNAPSE_CLIPDIR_SEND; return true; }
    if (strcmp(name, "receive") == 0) { *out = SYNAPSE_CLIPDIR_RECEIVE; return true; }
    if (strcmp(name, "bidirectional") == 0) { *out = SYNAPSE_CLIPDIR_BIDIRECTIONAL; return true; }
    return false;
}

bool synapse_clipsync_mime_allowed(const char *mime) {
    if (!mime) return false;
    return strcmp(mime, "text/plain") == 0 ||
           strcmp(mime, "text/plain;charset=utf-8") == 0 ||
           strcmp(mime, "text/uri-list") == 0 ||
           strcmp(mime, "text/html") == 0 ||
           strcmp(mime, "image/png") == 0 ||
           strcmp(mime, SYNAPSE_CLIPSYNC_FILE_REFS_MIME) == 0;
}

bool synapse_clipsync_id_valid(const char *id) {
    if (!id) return false;
    size_t n = strlen(id);
    if (n < 6U || n >= 48U) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)id[i];
        if (!isalnum(c) && c != '-' && c != '_') return false;
    }
    return true;
}

static bool contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

bool synapse_clipsync_is_sensitive(const char *hint) {
    if (!hint || !hint[0]) return false;
    static const char *const SENSITIVE[] = {
        "passwordmanagerhint",
        "concealedtype",
        "transienttype",
        "excludeclipboardcontentfrommonitorprocessing",
        "password",
        "secret"
    };
    for (size_t i = 0; i < sizeof(SENSITIVE) / sizeof(SENSITIVE[0]); ++i) {
        if (contains_ci(hint, SENSITIVE[i])) return true;
    }
    return false;
}

static void cfg_path(const char *state_dir, char out[1024]) {
    snprintf(out, 1024U, "%s/clipboard-sync-v2.json", state_dir);
}

static void seen_path(const char *state_dir, char out[1024]) {
    snprintf(out, 1024U, "%s/clipsync-v2-seen.json", state_dir);
}

static void inbox_path(const char *state_dir, char out[1024]) {
    snprintf(out, 1024U, "%s/clipsync-v2-inbox.json", state_dir);
}

int synapse_clipsync_config_load(const char *state_dir, synapse_clipsync_config *out) {
    memset(out, 0, sizeof(*out));
    char path[1024];
    cfg_path(state_dir, path);
    char *raw = read_entire_file(path, NULL);
    if (!raw) return 0;

    extract_json_u64(raw, "pausedUntil", &out->paused_until);
    extract_json_str(raw, "sendOwner", out->send_owner, sizeof(out->send_owner));
    extract_json_str(raw, "receiveOwner", out->receive_owner, sizeof(out->receive_owner));

    const char *p = strstr(raw, "\"peers\":[");
    if (p) {
        p += 9;
        while (*p && *p != ']' && out->peer_count < SYNAPSE_CLIPSYNC_MAX_PEERS) {
            const char *obj = strchr(p, '{');
            if (!obj) break;
            const char *end = strchr(obj, '}');
            if (!end) break;
            size_t olen = (size_t)(end - obj + 1);
            char seg[384];
            if (olen >= sizeof(seg)) olen = sizeof(seg) - 1U;
            memcpy(seg, obj, olen);
            seg[olen] = '\0';
            synapse_clipsync_peer_cfg *pc = &out->peers[out->peer_count];
            char dname[24] = "off";
            uint64_t ttl = SYNAPSE_CLIPSYNC_DEFAULT_TTL;
            if (extract_json_str(seg, "peerId", pc->peer_id, sizeof(pc->peer_id)) && pc->peer_id[0]) {
                extract_json_str(seg, "direction", dname, sizeof(dname));
                synapse_clipsync_dir_parse(dname, &pc->direction);
                extract_json_u64(seg, "ttlSeconds", &ttl);
                if (ttl < SYNAPSE_CLIPSYNC_MIN_TTL || ttl > SYNAPSE_CLIPSYNC_MAX_TTL) {
                    ttl = SYNAPSE_CLIPSYNC_DEFAULT_TTL;
                }
                pc->ttl_seconds = (uint32_t)ttl;
                extract_json_u64(seg, "updatedAt", &pc->updated_at);
                ++out->peer_count;
            }
            p = end + 1;
        }
    }
    free(raw);
    return 0;
}

int synapse_clipsync_config_save(const char *state_dir, const synapse_clipsync_config *cfg) {
    cs_mkdir(state_dir);
    char path[1024];
    cfg_path(state_dir, path);
    char buf[16384];
    int n = snprintf(buf, sizeof(buf),
                     "{\"schema\":\"%s\",\"pausedUntil\":%llu,\"sendOwner\":\"%s\",\"receiveOwner\":\"%s\",\"peers\":[",
                     SYNAPSE_CLIPSYNC_CONFIG_SCHEMA_V2,
                     (unsigned long long)cfg->paused_until,
                     cfg->send_owner,
                     cfg->receive_owner);
    if (n < 0 || (size_t)n >= sizeof(buf)) return -1;
    size_t pos = (size_t)n;
    for (size_t i = 0; i < cfg->peer_count; ++i) {
        const synapse_clipsync_peer_cfg *pc = &cfg->peers[i];
        int m = snprintf(buf + pos, sizeof(buf) - pos,
                         "%s{\"peerId\":\"%s\",\"direction\":\"%s\",\"ttlSeconds\":%u,\"updatedAt\":%llu}",
                         i > 0U ? "," : "",
                         pc->peer_id,
                         synapse_clipsync_dir_name(pc->direction),
                         pc->ttl_seconds,
                         (unsigned long long)pc->updated_at);
        if (m < 0 || pos + (size_t)m >= sizeof(buf) - 4U) return -1;
        pos += (size_t)m;
    }
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "]}\n");
    return atomic_write_0600(path, buf, pos);
}

int synapse_clipsync_config_set_peer(const char *state_dir,
                                     const char *peer_id,
                                     synapse_clipsync_direction dir,
                                     uint32_t ttl_seconds,
                                     bool claim_owner,
                                     uint64_t now_epoch) {
    if (!peer_id || !peer_id[0]) return -1;
    if (ttl_seconds == 0U) ttl_seconds = SYNAPSE_CLIPSYNC_DEFAULT_TTL;
    if (ttl_seconds < SYNAPSE_CLIPSYNC_MIN_TTL || ttl_seconds > SYNAPSE_CLIPSYNC_MAX_TTL) return -1;

    synapse_clipsync_config cfg;
    synapse_clipsync_config_load(state_dir, &cfg);
    size_t idx = cfg.peer_count;
    for (size_t i = 0; i < cfg.peer_count; ++i) {
        if (strcmp(cfg.peers[i].peer_id, peer_id) == 0) { idx = i; break; }
    }
    if (idx == cfg.peer_count) {
        if (cfg.peer_count >= SYNAPSE_CLIPSYNC_MAX_PEERS) return -1;
        ++cfg.peer_count;
    }
    snprintf(cfg.peers[idx].peer_id, sizeof(cfg.peers[idx].peer_id), "%s", peer_id);
    cfg.peers[idx].direction = dir;
    cfg.peers[idx].ttl_seconds = ttl_seconds;
    cfg.peers[idx].updated_at = now_epoch;

    if (claim_owner) {
        if (dir == SYNAPSE_CLIPDIR_SEND || dir == SYNAPSE_CLIPDIR_BIDIRECTIONAL) {
            snprintf(cfg.send_owner, sizeof(cfg.send_owner), "%s", peer_id);
        }
        if (dir == SYNAPSE_CLIPDIR_RECEIVE || dir == SYNAPSE_CLIPDIR_BIDIRECTIONAL) {
            snprintf(cfg.receive_owner, sizeof(cfg.receive_owner), "%s", peer_id);
        }
    } else if (dir == SYNAPSE_CLIPDIR_OFF) {
        if (strcmp(cfg.send_owner, peer_id) == 0) cfg.send_owner[0] = '\0';
        if (strcmp(cfg.receive_owner, peer_id) == 0) cfg.receive_owner[0] = '\0';
    }
    return synapse_clipsync_config_save(state_dir, &cfg);
}

int synapse_clipsync_set_pause(const char *state_dir, uint32_t seconds, uint64_t now_epoch) {
    synapse_clipsync_config cfg;
    synapse_clipsync_config_load(state_dir, &cfg);
    cfg.paused_until = (seconds == 0U) ? 0ULL : (now_epoch + (uint64_t)seconds);
    return synapse_clipsync_config_save(state_dir, &cfg);
}

bool synapse_clipsync_peer_can_send(const synapse_clipsync_config *cfg,
                                    const char *peer_id,
                                    uint64_t now_epoch,
                                    const char **reason_out) {
    if (cfg->paused_until > 0ULL && now_epoch < cfg->paused_until) {
        if (reason_out) *reason_out = "clipboard-sync-paused";
        return false;
    }
    if (cfg->send_owner[0] && strcmp(cfg->send_owner, peer_id) != 0) {
        if (reason_out) *reason_out = "send-owner-conflict";
        return false;
    }
    for (size_t i = 0; i < cfg->peer_count; ++i) {
        if (strcmp(cfg->peers[i].peer_id, peer_id) == 0) {
            if (cfg->peers[i].direction == SYNAPSE_CLIPDIR_SEND ||
                cfg->peers[i].direction == SYNAPSE_CLIPDIR_BIDIRECTIONAL) {
                return true;
            }
            if (reason_out) *reason_out = "direction-send-disabled";
            return false;
        }
    }
    if (reason_out) *reason_out = "opt-in-required";
    return false;
}

bool synapse_clipsync_peer_can_receive(const synapse_clipsync_config *cfg,
                                       const char *peer_id,
                                       uint64_t now_epoch,
                                       const char **reason_out) {
    if (cfg->paused_until > 0ULL && now_epoch < cfg->paused_until) {
        if (reason_out) *reason_out = "clipboard-sync-paused";
        return false;
    }
    if (cfg->receive_owner[0] && strcmp(cfg->receive_owner, peer_id) != 0) {
        if (reason_out) *reason_out = "receive-owner-conflict";
        return false;
    }
    for (size_t i = 0; i < cfg->peer_count; ++i) {
        if (strcmp(cfg->peers[i].peer_id, peer_id) == 0) {
            if (cfg->peers[i].direction == SYNAPSE_CLIPDIR_RECEIVE ||
                cfg->peers[i].direction == SYNAPSE_CLIPDIR_BIDIRECTIONAL) {
                return true;
            }
            if (reason_out) *reason_out = "direction-receive-disabled";
            return false;
        }
    }
    if (reason_out) *reason_out = "opt-in-required";
    return false;
}

bool synapse_clipsync_seen_has(const char *state_dir, const char *sha256_hex) {
    if (!sha256_hex || strlen(sha256_hex) != 64U) return false;
    char path[1024];
    seen_path(state_dir, path);
    char *raw = read_entire_file(path, NULL);
    if (!raw) return false;
    bool found = strstr(raw, sha256_hex) != NULL;
    free(raw);
    return found;
}

int synapse_clipsync_seen_add(const char *state_dir, const char *sha256_hex, uint64_t now_epoch) {
    if (!sha256_hex || strlen(sha256_hex) != 64U) return -1;
    char hashes[SYNAPSE_CLIPSYNC_SEEN_RING][65];
    size_t count = 0U;
    char path[1024];
    seen_path(state_dir, path);
    char *raw = read_entire_file(path, NULL);
    if (raw) {
        const char *p = strstr(raw, "\"hashes\":[");
        if (p) {
            p += 10;
            while (*p && *p != ']' && count < SYNAPSE_CLIPSYNC_SEEN_RING) {
                const char *q = strchr(p, '"');
                if (!q) break;
                const char *e = strchr(q + 1, '"');
                if (!e) break;
                if ((size_t)(e - (q + 1)) == 64U) {
                    memcpy(hashes[count], q + 1, 64U);
                    hashes[count][64] = '\0';
                    if (strcmp(hashes[count], sha256_hex) == 0) {
                        free(raw);
                        return 0;
                    }
                    ++count;
                }
                p = e + 1;
            }
        }
        free(raw);
    }
    if (count >= SYNAPSE_CLIPSYNC_SEEN_RING) {
        for (size_t i = 1; i < count; ++i) memcpy(hashes[i - 1], hashes[i], 65U);
        count = SYNAPSE_CLIPSYNC_SEEN_RING - 1U;
    }
    memcpy(hashes[count++], sha256_hex, 65U);
    char buf[4096];
    int n = snprintf(buf, sizeof(buf), "{\"updatedAt\":%llu,\"hashes\":[",
                     (unsigned long long)now_epoch);
    size_t pos = (size_t)n;
    for (size_t i = 0; i < count; ++i) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "%s\"%s\"", i > 0U ? "," : "", hashes[i]);
    }
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "]}\n");
    return atomic_write_0600(path, buf, pos);
}

static int inbox_save(const char *state_dir,
                      const synapse_clipsync_item *items,
                      size_t count) {
    char path[1024];
    inbox_path(state_dir, path);
    size_t cap = 65536U;
    char *buf = (char *)malloc(cap);
    if (!buf) return -1;
    size_t pos = (size_t)snprintf(buf, cap, "{\"schema\":\"%s\",\"items\":[",
                                  SYNAPSE_CLIPSYNC_INBOX_SCHEMA_V2);
    for (size_t i = 0; i < count; ++i) {
        const synapse_clipsync_item *it = &items[i];
        int m = snprintf(buf + pos, cap - pos,
                         "%s{\"id\":\"%s\",\"peer\":\"%s\",\"originPeer\":\"%s\",\"mime\":\"%s\","
                         "\"sha256\":\"%s\",\"bytes\":%llu,\"representationCount\":%u,"
                         "\"ttlSeconds\":%u,\"createdAt\":%llu,\"expiresAt\":%llu,"
                         "\"originProven\":%s,\"trust\":\"%s\",\"spoolPath\":\"%s\"}",
                         i > 0U ? "," : "",
                         it->id, it->peer, it->origin_peer, it->mime, it->sha256,
                         (unsigned long long)it->bytes, it->rep_count, it->ttl_seconds,
                         (unsigned long long)it->created_at, (unsigned long long)it->expires_at,
                         it->origin_proven ? "true" : "false", it->trust, it->spool_path);
        if (m < 0 || pos + (size_t)m >= cap - 16U) { free(buf); return -1; }
        pos += (size_t)m;
    }
    pos += (size_t)snprintf(buf + pos, cap - pos, "]}\n");
    int rc = atomic_write_0600(path, buf, pos);
    free(buf);
    return rc;
}

static int inbox_load_raw(const char *state_dir,
                          uint64_t now_epoch,
                          synapse_clipsync_item out_items[SYNAPSE_CLIPSYNC_MAX_INBOX],
                          size_t *count_out,
                          bool *pruned_out) {
    *count_out = 0U;
    if (pruned_out) *pruned_out = false;
    char path[1024];
    inbox_path(state_dir, path);
    char *raw = read_entire_file(path, NULL);
    if (!raw) return 0;
    const char *p = strstr(raw, "\"items\":[");
    if (p) {
        p += 9;
        while (*p && *p != ']' && *count_out < SYNAPSE_CLIPSYNC_MAX_INBOX) {
            const char *obj = strchr(p, '{');
            if (!obj) break;
            const char *end = strchr(obj, '}');
            if (!end) break;
            size_t olen = (size_t)(end - obj + 1);
            char seg[2048];
            if (olen >= sizeof(seg)) olen = sizeof(seg) - 1U;
            memcpy(seg, obj, olen);
            seg[olen] = '\0';
            synapse_clipsync_item it;
            memset(&it, 0, sizeof(it));
            uint64_t rep_c = 1U, ttl = SYNAPSE_CLIPSYNC_DEFAULT_TTL;
            extract_json_str(seg, "id", it.id, sizeof(it.id));
            extract_json_str(seg, "peer", it.peer, sizeof(it.peer));
            extract_json_str(seg, "originPeer", it.origin_peer, sizeof(it.origin_peer));
            extract_json_str(seg, "mime", it.mime, sizeof(it.mime));
            extract_json_str(seg, "sha256", it.sha256, sizeof(it.sha256));
            extract_json_u64(seg, "bytes", &it.bytes);
            extract_json_u64(seg, "representationCount", &rep_c);
            extract_json_u64(seg, "ttlSeconds", &ttl);
            extract_json_u64(seg, "createdAt", &it.created_at);
            extract_json_u64(seg, "expiresAt", &it.expires_at);
            extract_json_str(seg, "trust", it.trust, sizeof(it.trust));
            extract_json_str(seg, "spoolPath", it.spool_path, sizeof(it.spool_path));
            it.origin_proven = (strstr(seg, "\"originProven\":true") != NULL);
            it.rep_count = (uint32_t)rep_c;
            it.ttl_seconds = (uint32_t)ttl;
            if (it.expires_at > 0ULL && now_epoch > it.expires_at) {
                if (it.spool_path[0]) remove(it.spool_path);
                if (pruned_out) *pruned_out = true;
            } else if (it.id[0]) {
                out_items[(*count_out)++] = it;
            }
            p = end + 1;
        }
    }
    free(raw);
    return 0;
}

int synapse_clipsync_build_envelope(const char *origin_peer,
                                    const synapse_clipsync_rep_input *reps,
                                    size_t rep_count,
                                    uint32_t ttl_seconds,
                                    const char *sensitive_hint,
                                    uint64_t now_epoch,
                                    char *id_out,
                                    size_t id_cap,
                                    char *sha256_out,
                                    size_t sha256_cap,
                                    char **envelope_out,
                                    size_t *envelope_len_out,
                                    char *reason_out,
                                    size_t reason_cap) {
    if (!origin_peer || !reps || rep_count == 0U || rep_count > SYNAPSE_CLIPSYNC_MAX_REPS ||
        !envelope_out || !envelope_len_out) {
        set_reason(reason_out, reason_cap, "invalid-arguments");
        return -1;
    }
    if (synapse_clipsync_is_sensitive(sensitive_hint)) {
        set_reason(reason_out, reason_cap, "excluded-sensitive");
        return -1;
    }
    if (ttl_seconds == 0U) ttl_seconds = SYNAPSE_CLIPSYNC_DEFAULT_TTL;
    if (ttl_seconds < SYNAPSE_CLIPSYNC_MIN_TTL || ttl_seconds > SYNAPSE_CLIPSYNC_MAX_TTL) {
        set_reason(reason_out, reason_cap, "invalid-ttl");
        return -1;
    }

    size_t total_raw = 0U;
    size_t est_b64 = 0U;
    for (size_t i = 0; i < rep_count; ++i) {
        if (!synapse_clipsync_mime_allowed(reps[i].mime)) {
            set_reason(reason_out, reason_cap, "unsupported-mime");
            return -1;
        }
        if (reps[i].data_len == 0U || reps[i].data_len > SYNAPSE_CLIPSYNC_MAX_BYTES) {
            set_reason(reason_out, reason_cap, "payload-bounds");
            return -1;
        }
        total_raw += reps[i].data_len;
        if (total_raw > SYNAPSE_CLIPSYNC_MAX_BYTES) {
            set_reason(reason_out, reason_cap, "payload-bounds");
            return -1;
        }
        est_b64 += b64_encoded_len(reps[i].data_len) + 256U;
    }

    char primary_sha[65];
    sha256_hex_buf(reps[0].data, reps[0].data_len, primary_sha);
    char item_id[48];
    make_item_id(primary_sha, now_epoch, item_id);

    size_t cap = est_b64 + 1024U;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        set_reason(reason_out, reason_cap, "out-of-memory");
        return -1;
    }
    size_t pos = (size_t)snprintf(
        buf, cap,
        "{\"schema\":\"%s\",\"id\":\"%s\",\"originPeer\":\"%s\",\"mime\":\"%s\","
        "\"sha256\":\"%s\",\"bytes\":%llu,\"ttlSeconds\":%u,\"createdAt\":%llu,"
        "\"sensitiveHint\":\"\",\"representations\":[",
        SYNAPSE_CLIPSYNC_ENVELOPE_V2, item_id, origin_peer, reps[0].mime,
        primary_sha, (unsigned long long)reps[0].data_len, ttl_seconds,
        (unsigned long long)now_epoch);

    for (size_t i = 0; i < rep_count; ++i) {
        char rsha[65];
        sha256_hex_buf(reps[i].data, reps[i].data_len, rsha);
        size_t blen = b64_encoded_len(reps[i].data_len);
        char *b64 = (char *)malloc(blen + 1U);
        if (!b64) { free(buf); set_reason(reason_out, reason_cap, "out-of-memory"); return -1; }
        b64_encode(reps[i].data, reps[i].data_len, b64);
        int m = snprintf(buf + pos, cap - pos,
                         "%s{\"mime\":\"%s\",\"sha256\":\"%s\",\"bytes\":%llu,\"dataBase64\":\"%s\"}",
                         i > 0U ? "," : "", reps[i].mime, rsha,
                         (unsigned long long)reps[i].data_len, b64);
        free(b64);
        if (m < 0 || pos + (size_t)m >= cap - 8U) {
            free(buf);
            set_reason(reason_out, reason_cap, "encode-overflow");
            return -1;
        }
        pos += (size_t)m;
    }
    pos += (size_t)snprintf(buf + pos, cap - pos, "]}");
    if (id_out && id_cap > 0U) snprintf(id_out, id_cap, "%s", item_id);
    if (sha256_out && sha256_cap > 0U) snprintf(sha256_out, sha256_cap, "%s", primary_sha);
    *envelope_out = buf;
    *envelope_len_out = pos;
    set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_clipsync_receive(const char *state_dir,
                             const char *local_peer_id,
                             const char *remote_peer_id,
                             const char *envelope,
                             size_t envelope_len,
                             bool origin_proven,
                             const char *trust,
                             uint64_t now_epoch,
                             synapse_clipsync_item *out_item,
                             char *reason_out,
                             size_t reason_cap) {
    if (!state_dir || !remote_peer_id || !envelope || envelope_len == 0U) {
        set_reason(reason_out, reason_cap, "invalid-envelope");
        return -1;
    }

    /* 1. Opt-in directional policy + pause + single-owner lease */
    synapse_clipsync_config cfg;
    synapse_clipsync_config_load(state_dir, &cfg);
    const char *policy_reason = "opt-in-required";
    if (!synapse_clipsync_peer_can_receive(&cfg, remote_peer_id, now_epoch, &policy_reason)) {
        set_reason(reason_out, reason_cap, policy_reason);
        return -1;
    }

    /* 2. Sensitive-content exclusion */
    char hint[128] = "";
    extract_json_str(envelope, "sensitiveHint", hint, sizeof(hint));
    if (synapse_clipsync_is_sensitive(hint)) {
        set_reason(reason_out, reason_cap, "excluded-sensitive");
        return -1;
    }

    char schema[64] = "", item_id[48] = "", origin_peer[48] = "", mime[96] = "", sha[65] = "";
    uint64_t ttl = SYNAPSE_CLIPSYNC_DEFAULT_TTL, created_at = now_epoch;
    if (!extract_json_str(envelope, "schema", schema, sizeof(schema)) ||
        strcmp(schema, SYNAPSE_CLIPSYNC_ENVELOPE_V2) != 0) {
        set_reason(reason_out, reason_cap, "invalid-schema");
        return -1;
    }
    if (!extract_json_str(envelope, "id", item_id, sizeof(item_id)) ||
        !synapse_clipsync_id_valid(item_id)) {
        set_reason(reason_out, reason_cap, "invalid-id");
        return -1;
    }
    extract_json_str(envelope, "originPeer", origin_peer, sizeof(origin_peer));
    if (local_peer_id && local_peer_id[0] && strcmp(origin_peer, local_peer_id) == 0) {
        set_reason(reason_out, reason_cap, "duplicate-loop-suppressed");
        return -1;
    }
    if (!extract_json_str(envelope, "mime", mime, sizeof(mime)) ||
        !synapse_clipsync_mime_allowed(mime)) {
        set_reason(reason_out, reason_cap, "unsupported-mime");
        return -1;
    }
    if (!extract_json_str(envelope, "sha256", sha, sizeof(sha)) || strlen(sha) != 64U) {
        set_reason(reason_out, reason_cap, "invalid-sha256");
        return -1;
    }
    extract_json_u64(envelope, "ttlSeconds", &ttl);
    extract_json_u64(envelope, "createdAt", &created_at);
    if (ttl < SYNAPSE_CLIPSYNC_MIN_TTL || ttl > SYNAPSE_CLIPSYNC_MAX_TTL) {
        set_reason(reason_out, reason_cap, "invalid-ttl");
        return -1;
    }

    /* 3. Anti-loop / SHA-256 deduplication */
    if (synapse_clipsync_seen_has(state_dir, sha)) {
        set_reason(reason_out, reason_cap, "duplicate-loop-suppressed");
        return -1;
    }

    /* 4. Extract & verify primary representation payload */
    const char *reps_pos = strstr(envelope, "\"representations\":[");
    if (!reps_pos) {
        set_reason(reason_out, reason_cap, "missing-representations");
        return -1;
    }
    const char *b64_key = strstr(reps_pos, "\"dataBase64\":\"");
    if (!b64_key) {
        set_reason(reason_out, reason_cap, "missing-payload");
        return -1;
    }
    b64_key += 14;
    const char *b64_end = strchr(b64_key, '"');
    if (!b64_end) {
        set_reason(reason_out, reason_cap, "invalid-base64");
        return -1;
    }
    uint8_t *decoded = NULL;
    size_t decoded_len = 0U;
    if (b64_decode(b64_key, (size_t)(b64_end - b64_key), &decoded, &decoded_len) != 0 ||
        decoded_len == 0U || decoded_len > SYNAPSE_CLIPSYNC_MAX_BYTES) {
        free(decoded);
        set_reason(reason_out, reason_cap, "invalid-base64");
        return -1;
    }
    char actual_sha[65];
    sha256_hex_buf(decoded, decoded_len, actual_sha);
    if (strcmp(actual_sha, sha) != 0) {
        free(decoded);
        set_reason(reason_out, reason_cap, "sha256-mismatch");
        return -1;
    }

    /* Count representations */
    uint32_t rep_count = 0U;
    const char *rc_p = reps_pos;
    while ((rc_p = strstr(rc_p, "\"dataBase64\":\"")) != NULL) {
        ++rep_count;
        rc_p += 14;
    }
    if (rep_count == 0U) rep_count = 1U;

    /* 5. Write private 0600 spool */
    char spool_dir[1024], spool_file[1088];
    ensure_spool_dir(state_dir, spool_dir);
    snprintf(spool_file, sizeof(spool_file), "%s/%s.bin", spool_dir, item_id);
    if (atomic_write_0600(spool_file, decoded, decoded_len) != 0) {
        free(decoded);
        set_reason(reason_out, reason_cap, "spool-write-failed");
        return -1;
    }
    /* Mirror authorized cross-device item into unified multimedia history */
    (void)synapse_cliphist_record(state_dir,
                                  origin_peer[0] ? origin_peer : remote_peer_id,
                                  remote_peer_id,
                                  mime,
                                  decoded,
                                  decoded_len,
                                  hint,
                                  now_epoch,
                                  NULL,
                                  NULL,
                                  0U);
    free(decoded);

    synapse_clipsync_item items[SYNAPSE_CLIPSYNC_MAX_INBOX];
    size_t count = 0U;
    bool pruned = false;
    inbox_load_raw(state_dir, now_epoch, items, &count, &pruned);
    if (count >= SYNAPSE_CLIPSYNC_MAX_INBOX) {
        if (items[0].spool_path[0]) remove(items[0].spool_path);
        for (size_t i = 1; i < count; ++i) items[i - 1] = items[i];
        count = SYNAPSE_CLIPSYNC_MAX_INBOX - 1U;
    }

    synapse_clipsync_item rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.id, sizeof(rec.id), "%s", item_id);
    snprintf(rec.peer, sizeof(rec.peer), "%s", remote_peer_id);
    snprintf(rec.origin_peer, sizeof(rec.origin_peer), "%s", origin_peer[0] ? origin_peer : remote_peer_id);
    snprintf(rec.mime, sizeof(rec.mime), "%s", mime);
    snprintf(rec.sha256, sizeof(rec.sha256), "%s", sha);
    rec.bytes = (uint64_t)decoded_len;
    rec.rep_count = rep_count;
    rec.ttl_seconds = (uint32_t)ttl;
    rec.created_at = created_at;
    rec.expires_at = now_epoch + ttl;
    rec.origin_proven = origin_proven;
    snprintf(rec.trust, sizeof(rec.trust), "%s", (trust && trust[0]) ? trust : "unattested");
    snprintf(rec.spool_path, sizeof(rec.spool_path), "%.1023s", spool_file);

    items[count++] = rec;
    if (inbox_save(state_dir, items, count) != 0) {
        remove(spool_file);
        set_reason(reason_out, reason_cap, "inbox-save-failed");
        return -1;
    }
    synapse_clipsync_seen_add(state_dir, sha, now_epoch);
    if (out_item) *out_item = rec;
    set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_clipsync_list(const char *state_dir,
                          uint64_t now_epoch,
                          synapse_clipsync_item out_items[SYNAPSE_CLIPSYNC_MAX_INBOX],
                          size_t *count_out) {
    bool pruned = false;
    int rc = inbox_load_raw(state_dir, now_epoch, out_items, count_out, &pruned);
    if (rc == 0 && pruned) inbox_save(state_dir, out_items, *count_out);
    return rc;
}

int synapse_clipsync_apply(const char *state_dir,
                           const char *id,
                           const char *out_path,
                           uint64_t now_epoch,
                           synapse_clipsync_item *out_item,
                           char *reason_out,
                           size_t reason_cap) {
    if (!state_dir || !synapse_clipsync_id_valid(id)) {
        set_reason(reason_out, reason_cap, "invalid-id");
        return -1;
    }
    synapse_clipsync_item items[SYNAPSE_CLIPSYNC_MAX_INBOX];
    size_t count = 0U;
    synapse_clipsync_list(state_dir, now_epoch, items, &count);
    size_t found = count;
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(items[i].id, id) == 0) { found = i; break; }
    }
    if (found == count) {
        set_reason(reason_out, reason_cap, "not-found-or-expired");
        return -1;
    }
    size_t plen = 0U;
    char *payload = read_entire_file(items[found].spool_path, &plen);
    if (!payload) {
        set_reason(reason_out, reason_cap, "spool-missing");
        return -1;
    }
    char actual_sha[65];
    sha256_hex_buf((const uint8_t *)payload, plen, actual_sha);
    if (strcmp(actual_sha, items[found].sha256) != 0) {
        free(payload);
        set_reason(reason_out, reason_cap, "sha256-mismatch");
        return -1;
    }
    if (out_path && out_path[0]) {
        if (atomic_write_0600(out_path, payload, plen) != 0) {
            free(payload);
            set_reason(reason_out, reason_cap, "output-write-failed");
            return -1;
        }
    }
    free(payload);
    synapse_clipsync_seen_add(state_dir, items[found].sha256, now_epoch);
    if (out_item) *out_item = items[found];
    if (items[found].spool_path[0]) remove(items[found].spool_path);
    for (size_t i = found + 1U; i < count; ++i) items[i - 1U] = items[i];
    inbox_save(state_dir, items, count - 1U);
    set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_clipsync_dismiss(const char *state_dir, const char *id) {
    synapse_clipsync_item items[SYNAPSE_CLIPSYNC_MAX_INBOX];
    size_t count = 0U;
    bool pruned = false;
    inbox_load_raw(state_dir, 0ULL, items, &count, &pruned);
    size_t found = count;
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(items[i].id, id) == 0) { found = i; break; }
    }
    if (found == count) return -1;
    if (items[found].spool_path[0]) remove(items[found].spool_path);
    for (size_t i = found + 1U; i < count; ++i) items[i - 1U] = items[i];
    return inbox_save(state_dir, items, count - 1U);
}

int synapse_clipsync_write_status_json(FILE *out, const char *state_dir, uint64_t now_epoch) {
    synapse_clipsync_config cfg;
    synapse_clipsync_config_load(state_dir, &cfg);
    synapse_clipsync_item items[SYNAPSE_CLIPSYNC_MAX_INBOX];
    size_t count = 0U;
    synapse_clipsync_list(state_dir, now_epoch, items, &count);
    bool paused = (cfg.paused_until > 0ULL && now_epoch < cfg.paused_until);
    fprintf(out,
            "{\"schema\":\"%s\",\"paused\":%s,\"pausedUntil\":%llu,"
            "\"sendOwner\":\"%s\",\"receiveOwner\":\"%s\","
            "\"inboxCount\":%zu,\"redacted\":true,\"peers\":[",
            SYNAPSE_CLIPSYNC_STATUS_SCHEMA_V2,
            paused ? "true" : "false",
            (unsigned long long)(paused ? cfg.paused_until : 0ULL),
            cfg.send_owner, cfg.receive_owner, count);
    for (size_t i = 0; i < cfg.peer_count; ++i) {
        const synapse_clipsync_peer_cfg *pc = &cfg.peers[i];
        fprintf(out, "%s{\"peerId\":", i > 0U ? "," : "");
        json_escape(out, pc->peer_id);
        fprintf(out, ",\"direction\":\"%s\",\"ttlSeconds\":%u,\"updatedAt\":%llu}",
                synapse_clipsync_dir_name(pc->direction), pc->ttl_seconds,
                (unsigned long long)pc->updated_at);
    }
    fputs("]}\n", out);
    return 0;
}

int synapse_clipsync_write_list_json(FILE *out, const char *state_dir, uint64_t now_epoch) {
    synapse_clipsync_item items[SYNAPSE_CLIPSYNC_MAX_INBOX];
    size_t count = 0U;
    synapse_clipsync_list(state_dir, now_epoch, items, &count);
    fprintf(out, "{\"schema\":\"%s\",\"redacted\":true,\"items\":[",
            SYNAPSE_CLIPSYNC_INBOX_SCHEMA_V2);
    for (size_t i = 0; i < count; ++i) {
        const synapse_clipsync_item *it = &items[i];
        fprintf(out, "%s{\"id\":\"%s\",\"peer\":\"%s\",\"originPeer\":\"%s\",\"mime\":\"%s\","
                     "\"bytes\":%llu,\"sha256\":\"%s\",\"representationCount\":%u,"
                     "\"createdAt\":%llu,\"expiresAt\":%llu,\"originProven\":%s,\"trust\":\"%s\"}",
                i > 0U ? "," : "", it->id, it->peer, it->origin_peer, it->mime,
                (unsigned long long)it->bytes, it->sha256, it->rep_count,
                (unsigned long long)it->created_at, (unsigned long long)it->expires_at,
                it->origin_proven ? "true" : "false", it->trust);
    }
    fputs("]}\n", out);
    return 0;
}

int synapse_clipsync_write_snapshot_summary_json(FILE *out, const char *state_dir, uint64_t now_epoch) {
    synapse_clipsync_config cfg;
    synapse_clipsync_config_load(state_dir, &cfg);
    synapse_clipsync_item items[SYNAPSE_CLIPSYNC_MAX_INBOX];
    size_t count = 0U;
    synapse_clipsync_list(state_dir, now_epoch, items, &count);
    bool paused = (cfg.paused_until > 0ULL && now_epoch < cfg.paused_until);
    fprintf(out,
            "{\"paused\":%s,\"inboxCount\":%zu,\"configuredPeers\":%zu,\"redacted\":true}",
            paused ? "true" : "false", count, cfg.peer_count);
    return 0;
}

/* ============================================================================
 * M06-UI: Multimedia Clipboard History & Quick Picker Store
 * ============================================================================ */
static void hist_meta_path(const char *state_dir, char out[1024]) {
    snprintf(out, 1024U, "%s/clipsync-v2-history.json", state_dir);
}

static bool is_hex_str(const char *s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (!isxdigit((unsigned char)s[i])) return false;
    }
    return true;
}

void synapse_cliphist_classify(const char *mime,
                               const uint8_t *data,
                               size_t len,
                               char kind_out[16],
                               uint32_t *w_out,
                               uint32_t *h_out,
                               char color_out[16],
                               char preview_out[SYNAPSE_CLIPHIST_PREVIEW_MAX]) {
    if (w_out) *w_out = 0U;
    if (h_out) *h_out = 0U;
    color_out[0] = '\0';
    preview_out[0] = '\0';
    snprintf(kind_out, 16U, "text");

    if (mime && strcmp(mime, "image/png") == 0) {
        snprintf(kind_out, 16U, "image");
        /* Parse PNG IHDR width/height directly (big-endian uint32 at offsets 16, 20) */
        static const uint8_t PNG_SIG[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
        if (data && len >= 24U && memcmp(data, PNG_SIG, 8U) == 0) {
            uint32_t w = ((uint32_t)data[16] << 24) | ((uint32_t)data[17] << 16) |
                         ((uint32_t)data[18] << 8) | (uint32_t)data[19];
            uint32_t h = ((uint32_t)data[20] << 24) | ((uint32_t)data[21] << 16) |
                         ((uint32_t)data[22] << 8) | (uint32_t)data[23];
            if (w_out) *w_out = w;
            if (h_out) *h_out = h;
        }
        return;
    }

    if (mime && (strcmp(mime, SYNAPSE_CLIPSYNC_FILE_REFS_MIME) == 0 ||
                 strcmp(mime, "text/uri-list") == 0)) {
        bool looks_http = false;
        if (data && len >= 7U) {
            if (len >= 8U && memcmp(data, "https://", 8U) == 0) looks_http = true;
            else if (memcmp(data, "http://", 7U) == 0) looks_http = true;
        }
        snprintf(kind_out, 16U, "%s", looks_http ? "url" : "files");
    }

    if (!data || len == 0U) return;

    /* Trim leading/trailing whitespace for classification */
    size_t s = 0U, e = len;
    while (s < e && (data[s] == ' ' || data[s] == '\t' || data[s] == '\r' || data[s] == '\n')) ++s;
    while (e > s && (data[e - 1U] == ' ' || data[e - 1U] == '\t' || data[e - 1U] == '\r' || data[e - 1U] == '\n')) --e;
    size_t tlen = e - s;

    /* Single-line sanitized preview */
    size_t pi = 0U;
    for (size_t i = s; i < e && pi + 1U < SYNAPSE_CLIPHIST_PREVIEW_MAX; ++i) {
        unsigned char c = data[i];
        if (c == '\n' || c == '\r' || c == '\t') {
            if (pi > 0U && preview_out[pi - 1U] != ' ') preview_out[pi++] = ' ';
        } else if (c >= 0x20U && c != 0x7FU) {
            preview_out[pi++] = (char)c;
        }
    }
    preview_out[pi] = '\0';

    if (strcmp(kind_out, "text") != 0) return;

    /* #RGB or #RRGGBB color swatch detection */
    if ((tlen == 4U || tlen == 7U) && data[s] == '#') {
        char tmp[16];
        memcpy(tmp, data + s, tlen);
        tmp[tlen] = '\0';
        if (is_hex_str(tmp + 1, tlen - 1U)) {
            snprintf(kind_out, 16U, "color");
            for (size_t i = 0; i < tlen; ++i) tmp[i] = (char)toupper((unsigned char)tmp[i]);
            snprintf(color_out, 16U, "%s", tmp);
            return;
        }
    }

    /* Single URL detection */
    if (tlen >= 8U && tlen < 512U &&
        (memcmp(data + s, "https://", 8U) == 0 || memcmp(data + s, "http://", 7U) == 0)) {
        bool has_ws = false;
        for (size_t i = s; i < e; ++i) {
            if (data[i] == ' ' || data[i] == '\n' || data[i] == '\t') { has_ws = true; break; }
        }
        if (!has_ws) {
            snprintf(kind_out, 16U, "url");
            return;
        }
    }

    /* Lightweight code heuristic */
    if (mime && strcmp(mime, "text/html") == 0) {
        snprintf(kind_out, 16U, "code");
        return;
    }
    if (strstr(preview_out, "{") || strstr(preview_out, "};") ||
        strstr(preview_out, "def ") || strstr(preview_out, "function ") ||
        strstr(preview_out, "#include")) {
        snprintf(kind_out, 16U, "code");
    }
}

static int hist_save_all(const char *state_dir,
                         const synapse_cliphist_entry *items,
                         size_t count) {
    char path[1024], tmp[1088];
    hist_meta_path(state_dir, path);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return -1;
    fprintf(fp, "{\"schema\":\"%s\",\"items\":[", SYNAPSE_CLIPHIST_SCHEMA_V1);
    for (size_t i = 0; i < count; ++i) {
        const synapse_cliphist_entry *e = &items[i];
        fprintf(fp, "%s{\"id\":", i > 0U ? "," : "");
        json_escape(fp, e->id);
        fputs(",\"originPeer\":", fp); json_escape(fp, e->origin_peer);
        fputs(",\"originLabel\":", fp); json_escape(fp, e->origin_label);
        fputs(",\"mime\":", fp); json_escape(fp, e->mime);
        fputs(",\"kind\":", fp); json_escape(fp, e->kind);
        fputs(",\"sha256\":", fp); json_escape(fp, e->sha256);
        fprintf(fp, ",\"bytes\":%llu,\"pinned\":%s,\"createdAt\":%llu,"
                    "\"width\":%u,\"height\":%u,\"colorHex\":",
                (unsigned long long)e->bytes, e->pinned ? "true" : "false",
                (unsigned long long)e->created_at, e->width, e->height);
        json_escape(fp, e->color_hex);
        fputs(",\"preview\":", fp); json_escape(fp, e->preview);
        fputs(",\"spoolPath\":", fp); json_escape(fp, e->spool_path);
        fputc('}', fp);
    }
    fputs("]}\n", fp);
    int fer = ferror(fp);
    if (fclose(fp) != 0 || fer) { remove(tmp); return -1; }
    cs_chmod(tmp, 0600);
    remove(path);
    if (rename(tmp, path) != 0) { remove(tmp); return -1; }
    cs_chmod(path, 0600);
    return 0;
}

static int hist_load_raw(const char *state_dir,
                         synapse_cliphist_entry out_items[SYNAPSE_CLIPHIST_MAX_ITEMS],
                         size_t *count_out) {
    *count_out = 0U;
    char path[1024];
    hist_meta_path(state_dir, path);
    char *raw = read_entire_file(path, NULL);
    if (!raw) return 0;
    const char *p = strstr(raw, "\"items\":[");
    if (p) {
        p += 9;
        while (*p && *p != ']' && *count_out < SYNAPSE_CLIPHIST_MAX_ITEMS) {
            const char *obj = strchr(p, '{');
            if (!obj) break;
            const char *end = strchr(obj, '}');
            if (!end) break;
            size_t olen = (size_t)(end - obj + 1);
            char seg[2048];
            if (olen >= sizeof(seg)) olen = sizeof(seg) - 1U;
            memcpy(seg, obj, olen);
            seg[olen] = '\0';
            synapse_cliphist_entry e;
            memset(&e, 0, sizeof(e));
            uint64_t w = 0U, h = 0U;
            extract_json_str(seg, "id", e.id, sizeof(e.id));
            extract_json_str(seg, "originPeer", e.origin_peer, sizeof(e.origin_peer));
            extract_json_str(seg, "originLabel", e.origin_label, sizeof(e.origin_label));
            extract_json_str(seg, "mime", e.mime, sizeof(e.mime));
            extract_json_str(seg, "kind", e.kind, sizeof(e.kind));
            extract_json_str(seg, "sha256", e.sha256, sizeof(e.sha256));
            extract_json_u64(seg, "bytes", &e.bytes);
            e.pinned = (strstr(seg, "\"pinned\":true") != NULL);
            extract_json_u64(seg, "createdAt", &e.created_at);
            extract_json_u64(seg, "width", &w);
            extract_json_u64(seg, "height", &h);
            e.width = (uint32_t)w;
            e.height = (uint32_t)h;
            extract_json_str(seg, "colorHex", e.color_hex, sizeof(e.color_hex));
            extract_json_str(seg, "preview", e.preview, sizeof(e.preview));
            extract_json_str(seg, "spoolPath", e.spool_path, sizeof(e.spool_path));
            if (e.id[0]) out_items[(*count_out)++] = e;
            p = end + 1;
        }
    }
    free(raw);
    return 0;
}

int synapse_cliphist_record(const char *state_dir,
                            const char *origin_peer,
                            const char *origin_label,
                            const char *mime,
                            const uint8_t *data,
                            size_t len,
                            const char *sensitive_hint,
                            uint64_t now_epoch,
                            synapse_cliphist_entry *out_entry,
                            char *reason_out,
                            size_t reason_cap) {
    if (!state_dir || !mime || !data || len == 0U) {
        set_reason(reason_out, reason_cap, "invalid-arguments");
        return -1;
    }
    if (synapse_clipsync_is_sensitive(sensitive_hint)) {
        set_reason(reason_out, reason_cap, "excluded-sensitive");
        return -1;
    }
    if (!synapse_clipsync_mime_allowed(mime)) {
        set_reason(reason_out, reason_cap, "unsupported-mime");
        return -1;
    }
    if (len > SYNAPSE_CLIPSYNC_MAX_BYTES) {
        set_reason(reason_out, reason_cap, "payload-bounds");
        return -1;
    }

    char sha[65];
    sha256_hex_buf(data, len, sha);
    if (strlen(sha) != 64U) {
        set_reason(reason_out, reason_cap, "hash-failed");
        return -1;
    }

    synapse_cliphist_entry items[SYNAPSE_CLIPHIST_MAX_ITEMS];
    size_t count = 0U;
    hist_load_raw(state_dir, items, &count);

    /* Deduplicate by SHA-256: promote existing entry to top (updating timestamp) */
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(items[i].sha256, sha) == 0) {
            synapse_cliphist_entry dup = items[i];
            dup.created_at = now_epoch;
            if (origin_peer && origin_peer[0]) snprintf(dup.origin_peer, sizeof(dup.origin_peer), "%s", origin_peer);
            if (origin_label && origin_label[0]) snprintf(dup.origin_label, sizeof(dup.origin_label), "%s", origin_label);
            for (size_t j = i; j > 0U; --j) items[j] = items[j - 1U];
            items[0] = dup;
            hist_save_all(state_dir, items, count);
            if (out_entry) *out_entry = dup;
            set_reason(reason_out, reason_cap, "deduplicated-promoted");
            return 0;
        }
    }

    char spool_dir[1024], spool_file[1088];
    ensure_spool_dir(state_dir, spool_dir);
    char id[48];
    snprintf(id, sizeof(id), "ch1-%08llx-%.12s",
             (unsigned long long)(now_epoch & 0xFFFFFFFFULL), sha);
    const char *ext = (strcmp(mime, "image/png") == 0) ? "png" : "bin";
    snprintf(spool_file, sizeof(spool_file), "%s/%s.%s", spool_dir, id, ext);
    if (atomic_write_0600(spool_file, data, len) != 0) {
        set_reason(reason_out, reason_cap, "spool-write-failed");
        return -1;
    }

    /* Evict oldest unpinned entries if over item count or spool cap */
    uint64_t total_bytes = (uint64_t)len;
    for (size_t i = 0; i < count; ++i) total_bytes += items[i].bytes;
    while (count > 0U && (count >= SYNAPSE_CLIPHIST_MAX_ITEMS || total_bytes > SYNAPSE_CLIPHIST_MAX_SPOOL)) {
        size_t victim = count;
        for (size_t i = count; i > 0U; --i) {
            if (!items[i - 1U].pinned) { victim = i - 1U; break; }
        }
        if (victim == count) break;
        total_bytes -= items[victim].bytes;
        if (items[victim].spool_path[0]) remove(items[victim].spool_path);
        for (size_t j = victim + 1U; j < count; ++j) items[j - 1U] = items[j];
        --count;
    }
    if (count >= SYNAPSE_CLIPHIST_MAX_ITEMS) {
        remove(spool_file);
        set_reason(reason_out, reason_cap, "history-full-pinned");
        return -1;
    }

    synapse_cliphist_entry rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.id, sizeof(rec.id), "%s", id);
    snprintf(rec.origin_peer, sizeof(rec.origin_peer), "%s", (origin_peer && origin_peer[0]) ? origin_peer : "local");
    snprintf(rec.origin_label, sizeof(rec.origin_label), "%s", (origin_label && origin_label[0]) ? origin_label : rec.origin_peer);
    snprintf(rec.mime, sizeof(rec.mime), "%s", mime);
    snprintf(rec.sha256, sizeof(rec.sha256), "%s", sha);
    rec.bytes = (uint64_t)len;
    rec.pinned = false;
    rec.created_at = now_epoch;
    synapse_cliphist_classify(mime, data, len, rec.kind, &rec.width, &rec.height, rec.color_hex, rec.preview);
    snprintf(rec.spool_path, sizeof(rec.spool_path), "%.1023s", spool_file);

    for (size_t i = count; i > 0U; --i) items[i] = items[i - 1U];
    items[0] = rec;
    ++count;

    if (hist_save_all(state_dir, items, count) != 0) {
        remove(spool_file);
        set_reason(reason_out, reason_cap, "history-save-failed");
        return -1;
    }
    if (out_entry) *out_entry = rec;
    set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_cliphist_list(const char *state_dir,
                          const char *query,
                          const char *kind_filter,
                          synapse_cliphist_entry out_items[SYNAPSE_CLIPHIST_MAX_ITEMS],
                          size_t *count_out) {
    synapse_cliphist_entry raw[SYNAPSE_CLIPHIST_MAX_ITEMS];
    size_t n = 0U;
    hist_load_raw(state_dir, raw, &n);
    const char *kf = (kind_filter && kind_filter[0]) ? kind_filter : "all";
    const char *q = (query && query[0]) ? query : NULL;

    size_t out_n = 0U;
    /* Two passes: pinned first, then unpinned (both already newest-first) */
    for (int pass = 0; pass < 2; ++pass) {
        bool want_pinned = (pass == 0);
        for (size_t i = 0; i < n; ++i) {
            if (raw[i].pinned != want_pinned) continue;
            if (strcmp(kf, "pinned") == 0 && !raw[i].pinned) continue;
            if (strcmp(kf, "all") != 0 && strcmp(kf, "pinned") != 0) {
                if (strcmp(kf, "text") == 0) {
                    if (strcmp(raw[i].kind, "text") != 0 && strcmp(raw[i].kind, "code") != 0) continue;
                } else if (strcmp(raw[i].kind, kf) != 0) {
                    continue;
                }
            }
            if (q &&
                !contains_ci(raw[i].preview, q) &&
                !contains_ci(raw[i].mime, q) &&
                !contains_ci(raw[i].origin_label, q) &&
                !contains_ci(raw[i].color_hex, q) &&
                !contains_ci(raw[i].kind, q)) {
                continue;
            }
            out_items[out_n++] = raw[i];
        }
    }
    *count_out = out_n;
    return 0;
}

int synapse_cliphist_set_pin(const char *state_dir, const char *id, bool pinned) {
    if (!state_dir || !synapse_clipsync_id_valid(id)) return -1;
    synapse_cliphist_entry items[SYNAPSE_CLIPHIST_MAX_ITEMS];
    size_t count = 0U;
    hist_load_raw(state_dir, items, &count);
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(items[i].id, id) == 0) {
            items[i].pinned = pinned;
            return hist_save_all(state_dir, items, count);
        }
    }
    return -1;
}

int synapse_cliphist_delete(const char *state_dir, const char *id) {
    if (!state_dir || !synapse_clipsync_id_valid(id)) return -1;
    synapse_cliphist_entry items[SYNAPSE_CLIPHIST_MAX_ITEMS];
    size_t count = 0U;
    hist_load_raw(state_dir, items, &count);
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(items[i].id, id) == 0) {
            if (items[i].spool_path[0]) remove(items[i].spool_path);
            for (size_t j = i + 1U; j < count; ++j) items[j - 1U] = items[j];
            return hist_save_all(state_dir, items, count - 1U);
        }
    }
    return -1;
}

int synapse_cliphist_clear(const char *state_dir, bool include_pinned) {
    if (!state_dir) return -1;
    synapse_cliphist_entry items[SYNAPSE_CLIPHIST_MAX_ITEMS];
    synapse_cliphist_entry kept[SYNAPSE_CLIPHIST_MAX_ITEMS];
    size_t count = 0U, kcount = 0U;
    hist_load_raw(state_dir, items, &count);
    for (size_t i = 0; i < count; ++i) {
        if (!include_pinned && items[i].pinned) {
            kept[kcount++] = items[i];
        } else if (items[i].spool_path[0]) {
            remove(items[i].spool_path);
        }
    }
    return hist_save_all(state_dir, kept, kcount);
}

int synapse_cliphist_restore(const char *state_dir,
                             const char *id,
                             const char *out_path,
                             synapse_cliphist_entry *out_entry,
                             char *reason_out,
                             size_t reason_cap) {
    if (!state_dir || !synapse_clipsync_id_valid(id)) {
        set_reason(reason_out, reason_cap, "invalid-id");
        return -1;
    }
    synapse_cliphist_entry items[SYNAPSE_CLIPHIST_MAX_ITEMS];
    size_t count = 0U;
    hist_load_raw(state_dir, items, &count);
    size_t found = count;
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(items[i].id, id) == 0) { found = i; break; }
    }
    if (found == count) {
        set_reason(reason_out, reason_cap, "not-found");
        return -1;
    }
    size_t plen = 0U;
    char *payload = read_entire_file(items[found].spool_path, &plen);
    if (!payload) {
        set_reason(reason_out, reason_cap, "spool-missing");
        return -1;
    }
    char actual_sha[65];
    sha256_hex_buf((const uint8_t *)payload, plen, actual_sha);
    if (strcmp(actual_sha, items[found].sha256) != 0) {
        free(payload);
        set_reason(reason_out, reason_cap, "sha256-mismatch");
        return -1;
    }
    if (out_path && out_path[0]) {
        if (atomic_write_0600(out_path, payload, plen) != 0) {
            free(payload);
            set_reason(reason_out, reason_cap, "output-write-failed");
            return -1;
        }
    }
    free(payload);
    if (out_entry) *out_entry = items[found];
    set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_cliphist_write_json(FILE *out,
                                const char *state_dir,
                                const char *query,
                                const char *kind_filter,
                                bool include_preview) {
    synapse_cliphist_entry items[SYNAPSE_CLIPHIST_MAX_ITEMS];
    size_t count = 0U;
    synapse_cliphist_list(state_dir, query, kind_filter, items, &count);
    fprintf(out, "{\"schema\":\"%s\",\"items\":[", SYNAPSE_CLIPHIST_SCHEMA_V1);
    for (size_t i = 0; i < count; ++i) {
        const synapse_cliphist_entry *e = &items[i];
        fprintf(out, "%s{\"id\":", i > 0U ? "," : "");
        json_escape(out, e->id);
        fputs(",\"originPeer\":", out); json_escape(out, e->origin_peer);
        fputs(",\"originLabel\":", out); json_escape(out, e->origin_label);
        fputs(",\"mime\":", out); json_escape(out, e->mime);
        fputs(",\"kind\":", out); json_escape(out, e->kind);
        fputs(",\"sha256\":", out); json_escape(out, e->sha256);
        fprintf(out, ",\"bytes\":%llu,\"pinned\":%s,\"createdAt\":%llu,"
                     "\"width\":%u,\"height\":%u,\"colorHex\":",
                (unsigned long long)e->bytes, e->pinned ? "true" : "false",
                (unsigned long long)e->created_at, e->width, e->height);
        json_escape(out, e->color_hex);
        if (include_preview) {
            fputs(",\"preview\":", out);
            json_escape(out, e->preview);
        }
        fputs(",\"spoolPath\":", out); json_escape(out, e->spool_path);
        fputc('}', out);
    }
    fputs("]}\n", out);
    return 0;
}
