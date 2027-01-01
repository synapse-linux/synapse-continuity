// SPDX-License-Identifier: MIT
// M05: Pure-C17 Constant-Memory Streaming Large-File & Directory Transfer v2.
// Reuses streaming SHA-256 from M07 (`synapse_activity_hash_file_sha256`).
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "file_stream_v2.h"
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
#include <sys/statvfs.h>
#include <unistd.h>
#endif

#define FSTR_STORE_FILE "file-streams-v2.json"
#define FSTR_SPOOL_DIR  "spool-v2"

static void fs_set_reason(char *out, size_t cap, const char *msg) {
    if (out && cap > 0U) snprintf(out, cap, "%s", msg ? msg : "error");
}

const char *synapse_fstr_state_name(synapse_stream_state state) {
    switch (state) {
        case SYNAPSE_STREAM_TRANSFERRING: return "transferring";
        case SYNAPSE_STREAM_PAUSED:       return "paused";
        case SYNAPSE_STREAM_READY:        return "ready-to-save";
        case SYNAPSE_STREAM_SAVED:        return "saved";
        case SYNAPSE_STREAM_CANCELLED:    return "cancelled";
        case SYNAPSE_STREAM_FAILED:
        default:                          return "failed";
    }
}

bool synapse_fstr_state_parse(const char *name, synapse_stream_state *out) {
    if (!name || !out) return false;
    if (strcmp(name, "transferring") == 0)  { *out = SYNAPSE_STREAM_TRANSFERRING; return true; }
    if (strcmp(name, "paused") == 0)        { *out = SYNAPSE_STREAM_PAUSED; return true; }
    if (strcmp(name, "ready-to-save") == 0) { *out = SYNAPSE_STREAM_READY; return true; }
    if (strcmp(name, "saved") == 0)         { *out = SYNAPSE_STREAM_SAVED; return true; }
    if (strcmp(name, "cancelled") == 0)     { *out = SYNAPSE_STREAM_CANCELLED; return true; }
    if (strcmp(name, "failed") == 0)        { *out = SYNAPSE_STREAM_FAILED; return true; }
    return false;
}

const char *synapse_fstr_dup_policy_name(synapse_dup_policy policy) {
    switch (policy) {
        case SYNAPSE_DUP_SKIP:      return "skip";
        case SYNAPSE_DUP_OVERWRITE: return "overwrite";
        case SYNAPSE_DUP_RENAME:
        default:                    return "rename";
    }
}

bool synapse_fstr_dup_policy_parse(const char *name, synapse_dup_policy *out) {
    if (!name || !out) return false;
    if (strcmp(name, "rename") == 0)    { *out = SYNAPSE_DUP_RENAME; return true; }
    if (strcmp(name, "skip") == 0)      { *out = SYNAPSE_DUP_SKIP; return true; }
    if (strcmp(name, "overwrite") == 0) { *out = SYNAPSE_DUP_OVERWRITE; return true; }
    return false;
}

bool synapse_fstr_id_valid(const char *id) {
    if (!id || !id[0]) return false;
    size_t len = strlen(id);
    if (len < 4U || len >= 48U) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

bool synapse_fstr_rel_path_valid(const char *rel_path) {
    return synapse_activity_relative_path_valid(rel_path);
}

bool synapse_fstr_sha256_valid(const char *hex64) {
    if (!hex64 || strlen(hex64) != 64U) return false;
    for (size_t i = 0U; i < 64U; ++i) {
        char c = hex64[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

int synapse_fstr_file_size(const char *path, uint64_t *size_out) {
    if (!path || !path[0] || !size_out) return -1;
#if defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return -1;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return -1;
    *size_out = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    return 0;
#else
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) return -1;
    *size_out = (uint64_t)st.st_size;
    return 0;
#endif
}

static int fs_mkdir_private(const char *dir) {
#if defined(_WIN32)
    return (_mkdir(dir) == 0 || GetLastError() == ERROR_ALREADY_EXISTS) ? 0 : -1;
#else
    struct stat st;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    return mkdir(dir, 0700);
#endif
}

static int fs_mkdir_parents(const char *file_path) {
    char tmp[1024];
    size_t n = strnlen(file_path, sizeof(tmp));
    if (n == 0U || n >= sizeof(tmp)) return -1;
    memcpy(tmp, file_path, n + 1U);
    for (size_t i = 1U; i < n; ++i) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            char save = tmp[i];
            /* Skip Windows drive root like "Z:\" */
            if (i == 2U && tmp[1] == ':') continue;
            tmp[i] = '\0';
            (void)fs_mkdir_private(tmp);
            tmp[i] = save;
        }
    }
    return 0;
}

static bool fs_path_exists(const char *path) {
#if defined(_WIN32)
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return stat(path, &st) == 0;
#endif
}

static bool fs_is_dir(const char *path) {
#if defined(_WIN32)
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

int synapse_fstr_check_free_space(const char *dir,
                                  uint64_t required_bytes,
                                  uint64_t *available_out) {
    uint64_t avail = 0U;
    const char *test_cap = getenv("SYNAPSE_TEST_MAX_FREE_BYTES");
    if (test_cap && test_cap[0]) {
        char *endp = NULL;
        unsigned long long cap = strtoull(test_cap, &endp, 10);
        if (endp && *endp == '\0') {
            avail = (uint64_t)cap;
            if (available_out) *available_out = avail;
            return avail >= required_bytes ? 0 : -1;
        }
    }
#if defined(_WIN32)
    ULARGE_INTEGER free_avail;
    if (!GetDiskFreeSpaceExA(dir, &free_avail, NULL, NULL)) {
        if (available_out) *available_out = 0U;
        return -1;
    }
    avail = (uint64_t)free_avail.QuadPart;
#else
    struct statvfs vfs;
    if (statvfs(dir, &vfs) != 0) {
        if (available_out) *available_out = 0U;
        return -1;
    }
    avail = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
#endif
    if (available_out) *available_out = avail;
    return avail >= required_bytes ? 0 : -1;
}

int synapse_fstr_part_path(const char *state_dir,
                           const char *transfer_id,
                           char *out,
                           size_t cap) {
    if (!state_dir || !synapse_fstr_id_valid(transfer_id) || !out || cap < 64U) return -1;
    int n = snprintf(out, cap, "%s/%s/%s.part", state_dir, FSTR_SPOOL_DIR, transfer_id);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

/* ---- Lightweight JSON Helpers ---- */
static void fs_json_str(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; ++p) {
        if (*p == '"' || *p == '\\') { fputc('\\', out); fputc((int)*p, out); }
        else if (*p >= 0x20U) fputc((int)*p, out);
    }
    fputc('"', out);
}

static const char *fs_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    return p;
}

static const char *fs_find_key(const char *start, const char *end, const char *key) {
    char needle[64];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    size_t nlen = strlen(needle);
    const char *p = start;
    while (p < end) {
        const char *hit = strstr(p, needle);
        if (!hit || hit >= end) return NULL;
        const char *after = fs_ws(hit + nlen);
        if (after < end && *after == ':') return fs_ws(after + 1);
        p = hit + 1;
    }
    return NULL;
}

static bool fs_parse_str(const char *p, char *out, size_t cap) {
    if (!p || *p != '"') return false;
    ++p;
    size_t o = 0U;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) ++p;
        if (o + 1U < cap) out[o++] = *p;
        ++p;
    }
    if (*p != '"') return false;
    out[o] = '\0';
    return true;
}

static bool fs_parse_u64(const char *p, uint64_t *out) {
    if (!p || !isdigit((unsigned char)*p)) return false;
    char *end = NULL;
    *out = (uint64_t)strtoull(p, &end, 10);
    return end != p;
}

static char *fs_read_store(const char *path, size_t *len_out) {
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

static void fs_fprint_record_json(FILE *out, const synapse_file_stream_record *r) {
    uint64_t pct = (r->total_bytes > 0U)
                       ? (r->received_bytes >= r->total_bytes
                              ? 100U
                              : (r->received_bytes * 100U) / r->total_bytes)
                       : 0U;
    fputs("{\"transferId\":", out); fs_json_str(out, r->transfer_id);
    fputs(",\"batchId\":", out); fs_json_str(out, r->batch_id);
    fputs(",\"peer\":", out); fs_json_str(out, r->peer);
    fputs(",\"relativePath\":", out); fs_json_str(out, r->relative_path);
    fputs(",\"fileName\":", out); fs_json_str(out, r->file_name);
    fputs(",\"sha256\":", out); fs_json_str(out, r->sha256);
    fprintf(out,
            ",\"totalBytes\":%" PRIu64 ",\"receivedBytes\":%" PRIu64
            ",\"progressPercent\":%" PRIu64 ",\"speedBps\":%" PRIu64
            ",\"etaSeconds\":%" PRIu64 ",\"fileIndex\":%u,\"fileCount\":%u",
            r->total_bytes, r->received_bytes, pct, r->speed_bps, r->eta_seconds,
            r->file_index, r->file_count);
    fputs(",\"state\":", out); fs_json_str(out, synapse_fstr_state_name(r->state));
    fputs(",\"duplicatePolicy\":", out); fs_json_str(out, synapse_fstr_dup_policy_name(r->dup_policy));
    fprintf(out, ",\"originProven\":%s,\"trust\":", r->origin_proven ? "true" : "false");
    fs_json_str(out, r->trust[0] ? r->trust : "unattested");
    fprintf(out, ",\"startedAt\":%" PRIu64 ",\"updatedAt\":%" PRIu64, r->started_at, r->updated_at);
    fputs(",\"partPath\":", out); fs_json_str(out, r->part_path);
    fputs(",\"savedPath\":", out); fs_json_str(out, r->saved_path);
    fputc('}', out);
}

static int fs_save_all(const char *state_dir, const synapse_file_stream_record *items, size_t count) {
    (void)fs_mkdir_private(state_dir);
    char dst[1024], tmp[1024];
#if defined(_WIN32)
    unsigned long pid = (unsigned long)GetCurrentProcessId();
#else
    unsigned long pid = (unsigned long)getpid();
#endif
    static unsigned seq = 0U;
    snprintf(dst, sizeof(dst), "%s/%s", state_dir, FSTR_STORE_FILE);
    snprintf(tmp, sizeof(tmp), "%s/.%s.tmp.%lu.%lu.%u",
             state_dir, FSTR_STORE_FILE, pid, (unsigned long)time(NULL), ++seq);
#if defined(_WIN32)
    FILE *fp = fopen(tmp, "wb");
#else
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    FILE *fp = fdopen(fd, "wb");
    if (!fp) { close(fd); unlink(tmp); return -1; }
#endif
    if (!fp) return -1;
    fputs("{\"schema\":\"" SYNAPSE_FILE_STREAM_STORE_SCHEMA_V2 "\",\"streams\":[", fp);
    for (size_t i = 0U; i < count; ++i) {
        if (i > 0U) fputc(',', fp);
        fs_fprint_record_json(fp, &items[i]);
    }
    fputs("]}\n", fp);
    bool ok = (ferror(fp) == 0 && fflush(fp) == 0);
#if !defined(_WIN32)
    if (ok) (void)fsync(fileno(fp));
#endif
    if (fclose(fp) != 0) ok = false;
    if (!ok) { remove(tmp); return -1; }
#if defined(_WIN32)
    if (!MoveFileExA(tmp, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        remove(tmp);
        return -1;
    }
#else
    if (rename(tmp, dst) != 0) { unlink(tmp); return -1; }
#endif
    return 0;
}

int synapse_fstr_load_all(const char *state_dir,
                          synapse_file_stream_record out_items[SYNAPSE_FILE_STREAM_MAX_RECORDS],
                          size_t *count_out) {
    if (!state_dir || !out_items || !count_out) return -1;
    *count_out = 0U;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", state_dir, FSTR_STORE_FILE);
    size_t len = 0U;
    char *raw = fs_read_store(path, &len);
    if (!raw) return 0;
    if (!strstr(raw, "\"" SYNAPSE_FILE_STREAM_STORE_SCHEMA_V2 "\"")) {
        free(raw);
        return -1;
    }
    const char *p = strstr(raw, "\"streams\"");
    if (!p) { free(raw); return 0; }
    p = strchr(p, '[');
    if (!p) { free(raw); return -1; }
    ++p;
    const char *end = raw + len;
    while (p < end && *count_out < SYNAPSE_FILE_STREAM_MAX_RECORDS) {
        p = fs_ws(p);
        if (*p == ']') break;
        if (*p == ',') { ++p; continue; }
        if (*p != '{') { free(raw); return -1; }
        const char *close = strchr(p, '}');
        if (!close) { free(raw); return -1; }
        synapse_file_stream_record r;
        memset(&r, 0, sizeof(r));
        const char *k;
        char st_s[32] = {0}, dp_s[32] = {0};
        uint64_t uv = 0U;
        if ((k = fs_find_key(p, close + 1, "transferId"))) (void)fs_parse_str(k, r.transfer_id, sizeof(r.transfer_id));
        if ((k = fs_find_key(p, close + 1, "batchId"))) (void)fs_parse_str(k, r.batch_id, sizeof(r.batch_id));
        if ((k = fs_find_key(p, close + 1, "peer"))) (void)fs_parse_str(k, r.peer, sizeof(r.peer));
        if ((k = fs_find_key(p, close + 1, "relativePath"))) (void)fs_parse_str(k, r.relative_path, sizeof(r.relative_path));
        if ((k = fs_find_key(p, close + 1, "fileName"))) (void)fs_parse_str(k, r.file_name, sizeof(r.file_name));
        if ((k = fs_find_key(p, close + 1, "sha256"))) (void)fs_parse_str(k, r.sha256, sizeof(r.sha256));
        if ((k = fs_find_key(p, close + 1, "trust"))) (void)fs_parse_str(k, r.trust, sizeof(r.trust));
        if ((k = fs_find_key(p, close + 1, "partPath"))) (void)fs_parse_str(k, r.part_path, sizeof(r.part_path));
        if ((k = fs_find_key(p, close + 1, "savedPath"))) (void)fs_parse_str(k, r.saved_path, sizeof(r.saved_path));
        if ((k = fs_find_key(p, close + 1, "state"))) (void)fs_parse_str(k, st_s, sizeof(st_s));
        if ((k = fs_find_key(p, close + 1, "duplicatePolicy"))) (void)fs_parse_str(k, dp_s, sizeof(dp_s));
        if ((k = fs_find_key(p, close + 1, "originProven"))) r.origin_proven = (strncmp(k, "true", 4) == 0);
        if ((k = fs_find_key(p, close + 1, "totalBytes")) && fs_parse_u64(k, &uv)) r.total_bytes = uv;
        if ((k = fs_find_key(p, close + 1, "receivedBytes")) && fs_parse_u64(k, &uv)) r.received_bytes = uv;
        if ((k = fs_find_key(p, close + 1, "speedBps")) && fs_parse_u64(k, &uv)) r.speed_bps = uv;
        if ((k = fs_find_key(p, close + 1, "etaSeconds")) && fs_parse_u64(k, &uv)) r.eta_seconds = uv;
        if ((k = fs_find_key(p, close + 1, "fileIndex")) && fs_parse_u64(k, &uv)) r.file_index = (uint32_t)uv;
        if ((k = fs_find_key(p, close + 1, "fileCount")) && fs_parse_u64(k, &uv)) r.file_count = (uint32_t)uv;
        if ((k = fs_find_key(p, close + 1, "startedAt")) && fs_parse_u64(k, &uv)) r.started_at = uv;
        if ((k = fs_find_key(p, close + 1, "updatedAt")) && fs_parse_u64(k, &uv)) r.updated_at = uv;
        (void)synapse_fstr_state_parse(st_s, &r.state);
        (void)synapse_fstr_dup_policy_parse(dp_s, &r.dup_policy);
        if (synapse_fstr_id_valid(r.transfer_id)) {
            out_items[(*count_out)++] = r;
        }
        p = close + 1;
    }
    free(raw);
    return 0;
}

int synapse_fstr_find(const char *state_dir,
                      const char *transfer_id,
                      synapse_file_stream_record *out_item) {
    if (!state_dir || !synapse_fstr_id_valid(transfer_id) || !out_item) return -1;
    synapse_file_stream_record items[SYNAPSE_FILE_STREAM_MAX_RECORDS];
    size_t count = 0U;
    if (synapse_fstr_load_all(state_dir, items, &count) != 0) return -1;
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(items[i].transfer_id, transfer_id) == 0) {
            *out_item = items[i];
            return 0;
        }
    }
    return -1;
}

int synapse_fstr_upsert(const char *state_dir, const synapse_file_stream_record *rec) {
    if (!state_dir || !rec || !synapse_fstr_id_valid(rec->transfer_id)) return -1;
    synapse_file_stream_record items[SYNAPSE_FILE_STREAM_MAX_RECORDS];
    size_t count = 0U;
    if (synapse_fstr_load_all(state_dir, items, &count) != 0) return -1;
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(items[i].transfer_id, rec->transfer_id) == 0) {
            items[i] = *rec;
            return fs_save_all(state_dir, items, count);
        }
    }
    if (count >= SYNAPSE_FILE_STREAM_MAX_RECORDS) {
        /* Evict oldest completed/cancelled/failed record if store is full. */
        size_t evict = SYNAPSE_FILE_STREAM_MAX_RECORDS;
        for (size_t i = 0U; i < count; ++i) {
            if (items[i].state == SYNAPSE_STREAM_SAVED ||
                items[i].state == SYNAPSE_STREAM_CANCELLED ||
                items[i].state == SYNAPSE_STREAM_FAILED) {
                evict = i;
                break;
            }
        }
        if (evict >= count) return -1;
        memmove(&items[evict], &items[evict + 1U], (count - evict - 1U) * sizeof(items[0]));
        --count;
    }
    items[count++] = *rec;
    return fs_save_all(state_dir, items, count);
}

int synapse_fstr_remove(const char *state_dir, const char *transfer_id) {
    if (!state_dir || !synapse_fstr_id_valid(transfer_id)) return -1;
    synapse_file_stream_record items[SYNAPSE_FILE_STREAM_MAX_RECORDS];
    size_t count = 0U;
    if (synapse_fstr_load_all(state_dir, items, &count) != 0) return -1;
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(items[i].transfer_id, transfer_id) == 0) {
            memmove(&items[i], &items[i + 1U], (count - i - 1U) * sizeof(items[0]));
            return fs_save_all(state_dir, items, count - 1U);
        }
    }
    return -1;
}

int synapse_fstr_prepare_receive(const char *state_dir,
                                 const char *peer_id,
                                 const synapse_file_stream_record *offer,
                                 bool origin_proven,
                                 const char *trust,
                                 uint64_t now_epoch,
                                 uint64_t *resume_offset_out,
                                 synapse_file_stream_record *record_out,
                                 char *reason_out,
                                 size_t reason_cap) {
    if (!state_dir || !peer_id || !offer || !resume_offset_out) {
        fs_set_reason(reason_out, reason_cap, "stream-arguments");
        return -1;
    }
    *resume_offset_out = 0U;
    if (!synapse_fstr_id_valid(offer->transfer_id) ||
        !synapse_fstr_rel_path_valid(offer->relative_path) ||
        !synapse_fstr_sha256_valid(offer->sha256) ||
        offer->total_bytes == 0U ||
        !offer->file_name[0]) {
        fs_set_reason(reason_out, reason_cap, "stream-offer-invalid");
        return -1;
    }

    char spool_dir[1024];
    snprintf(spool_dir, sizeof(spool_dir), "%s/%s", state_dir, FSTR_SPOOL_DIR);
    (void)fs_mkdir_private(state_dir);
    (void)fs_mkdir_private(spool_dir);

    char part[1024];
    if (synapse_fstr_part_path(state_dir, offer->transfer_id, part, sizeof(part)) != 0) {
        fs_set_reason(reason_out, reason_cap, "stream-part-path");
        return -1;
    }

    uint64_t resume = 0U;
    synapse_file_stream_record existing;
    if (synapse_fstr_find(state_dir, offer->transfer_id, &existing) == 0 &&
        strcmp(existing.peer, peer_id) == 0 &&
        strcmp(existing.sha256, offer->sha256) == 0 &&
        existing.total_bytes == offer->total_bytes &&
        (existing.state == SYNAPSE_STREAM_PAUSED || existing.state == SYNAPSE_STREAM_TRANSFERRING ||
         existing.state == SYNAPSE_STREAM_READY)) {
        uint64_t psize = 0U;
        if (synapse_fstr_file_size(part, &psize) == 0 && psize <= offer->total_bytes) {
            resume = psize;
        }
    }

    uint64_t remaining = offer->total_bytes - resume;
    uint64_t avail = 0U;
    if (synapse_fstr_check_free_space(spool_dir, remaining, &avail) != 0) {
        fs_set_reason(reason_out, reason_cap, "insufficient-disk-space");
        return -1;
    }

    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    synapse_file_stream_record rec = *offer;
    snprintf(rec.peer, sizeof(rec.peer), "%s", peer_id);
    rec.received_bytes = resume;
    rec.state = SYNAPSE_STREAM_TRANSFERRING;
    rec.origin_proven = origin_proven && trust && strcmp(trust, "verified") == 0;
    snprintf(rec.trust, sizeof(rec.trust), "%s", rec.origin_proven ? "verified" : "unattested");
    if (rec.started_at == 0U) rec.started_at = now;
    rec.updated_at = now;
    snprintf(rec.part_path, sizeof(rec.part_path), "%s", part);
    rec.saved_path[0] = '\0';

    if (synapse_fstr_upsert(state_dir, &rec) != 0) {
        fs_set_reason(reason_out, reason_cap, "stream-store-save");
        return -1;
    }
    *resume_offset_out = resume;
    if (record_out) *record_out = rec;
    fs_set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_fstr_update_progress(const char *state_dir,
                                 const char *transfer_id,
                                 uint64_t received_bytes,
                                 uint64_t speed_bps,
                                 uint64_t eta_seconds,
                                 synapse_stream_state state,
                                 uint64_t now_epoch) {
    synapse_file_stream_record rec;
    if (synapse_fstr_find(state_dir, transfer_id, &rec) != 0) return -1;
    rec.received_bytes = received_bytes;
    rec.speed_bps = speed_bps;
    rec.eta_seconds = eta_seconds;
    rec.state = state;
    rec.updated_at = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    return synapse_fstr_upsert(state_dir, &rec);
}

int synapse_fstr_finalize_receive(const char *state_dir,
                                  const char *transfer_id,
                                  uint64_t now_epoch,
                                  synapse_file_stream_record *record_out,
                                  char *reason_out,
                                  size_t reason_cap) {
    synapse_file_stream_record rec;
    if (synapse_fstr_find(state_dir, transfer_id, &rec) != 0) {
        fs_set_reason(reason_out, reason_cap, "unknown-stream");
        return -1;
    }
    char rev[96] = {0};
    if (synapse_activity_hash_file_sha256(rec.part_path, rev) != 0 ||
        strncmp(rev, "sha256:", 7) != 0) {
        rec.state = SYNAPSE_STREAM_FAILED;
        rec.updated_at = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
        (void)synapse_fstr_upsert(state_dir, &rec);
        fs_set_reason(reason_out, reason_cap, "sha256-compute");
        return -1;
    }
    if (strcmp(rev + 7, rec.sha256) != 0) {
        remove(rec.part_path);
        rec.state = SYNAPSE_STREAM_FAILED;
        rec.received_bytes = 0U;
        rec.updated_at = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
        (void)synapse_fstr_upsert(state_dir, &rec);
        fs_set_reason(reason_out, reason_cap, "sha256-mismatch");
        return -1;
    }
    rec.received_bytes = rec.total_bytes;
    rec.eta_seconds = 0U;
    rec.state = SYNAPSE_STREAM_READY;
    rec.updated_at = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    if (synapse_fstr_upsert(state_dir, &rec) != 0) {
        fs_set_reason(reason_out, reason_cap, "stream-store-save");
        return -1;
    }
    if (record_out) *record_out = rec;
    fs_set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_fstr_pause_or_cancel(const char *state_dir,
                                 const char *transfer_id,
                                 bool cancel,
                                 char *reason_out,
                                 size_t reason_cap) {
    synapse_file_stream_record rec;
    if (synapse_fstr_find(state_dir, transfer_id, &rec) != 0) {
        fs_set_reason(reason_out, reason_cap, "unknown-stream");
        return -1;
    }
    if (cancel) {
        if (rec.part_path[0]) remove(rec.part_path);
        rec.state = SYNAPSE_STREAM_CANCELLED;
        rec.received_bytes = 0U;
    } else {
        rec.state = SYNAPSE_STREAM_PAUSED;
    }
    rec.updated_at = (uint64_t)time(NULL);
    if (synapse_fstr_upsert(state_dir, &rec) != 0) {
        fs_set_reason(reason_out, reason_cap, "stream-store-save");
        return -1;
    }
    fs_set_reason(reason_out, reason_cap, cancel ? "cancelled" : "paused");
    return 0;
}

static void fs_build_renamed_path(const char *orig, char *out, size_t cap) {
    const char *slash = strrchr(orig, '/');
    const char *bslash = strrchr(orig, '\\');
    const char *base = (bslash && (!slash || bslash > slash)) ? bslash + 1 : (slash ? slash + 1 : orig);
    const char *dot = strrchr(base, '.');
    size_t stem_len = dot && dot != base ? (size_t)(dot - orig) : strlen(orig);
    const char *ext = (dot && dot != base) ? dot : "";
    for (int i = 1; i <= 999; ++i) {
        snprintf(out, cap, "%.*s (%d)%s", (int)stem_len, orig, i, ext);
        if (!fs_path_exists(out)) return;
    }
    snprintf(out, cap, "%s", orig);
}

int synapse_fstr_save(const char *state_dir,
                      const char *transfer_id,
                      const char *out_path,
                      synapse_dup_policy policy,
                      char *final_path_out,
                      size_t final_cap,
                      char *action_out,
                      size_t action_cap,
                      char *reason_out,
                      size_t reason_cap) {
    synapse_file_stream_record rec;
    if (!out_path || !out_path[0] || synapse_fstr_find(state_dir, transfer_id, &rec) != 0) {
        fs_set_reason(reason_out, reason_cap, "unknown-stream");
        return -1;
    }
    if (rec.state != SYNAPSE_STREAM_READY) {
        fs_set_reason(reason_out, reason_cap, "stream-not-ready");
        return -1;
    }

    char rev[96] = {0};
    if (synapse_activity_hash_file_sha256(rec.part_path, rev) != 0 ||
        strncmp(rev, "sha256:", 7) != 0 ||
        strcmp(rev + 7, rec.sha256) != 0) {
        fs_set_reason(reason_out, reason_cap, "sha256-mismatch");
        return -1;
    }

    char target[1024];
    if (fs_is_dir(out_path)) {
        const char *rel = rec.relative_path[0] ? rec.relative_path : rec.file_name;
        if (!synapse_fstr_rel_path_valid(rel)) {
            fs_set_reason(reason_out, reason_cap, "unsafe-relative-path");
            return -1;
        }
        size_t olen = strlen(out_path);
#if defined(_WIN32)
        const char *sep = (olen > 0U && (out_path[olen - 1] == '/' || out_path[olen - 1] == '\\')) ? "" : "\\";
#else
        const char *sep = (olen > 0U && out_path[olen - 1] == '/') ? "" : "/";
#endif
        snprintf(target, sizeof(target), "%s%s%s", out_path, sep, rel);
#if defined(_WIN32)
        for (size_t i = 0U; target[i]; ++i) {
            if (target[i] == '/') target[i] = '\\';
        }
#endif
    } else {
        snprintf(target, sizeof(target), "%s", out_path);
    }
    (void)fs_mkdir_parents(target);

    if (fs_path_exists(target)) {
        if (policy == SYNAPSE_DUP_SKIP) {
            if (final_path_out && final_cap > 0U) snprintf(final_path_out, final_cap, "%s", target);
            fs_set_reason(action_out, action_cap, "skipped");
            fs_set_reason(reason_out, reason_cap, "ok");
            return 0;
        }
        if (policy == SYNAPSE_DUP_RENAME) {
            char renamed[1024];
            fs_build_renamed_path(target, renamed, sizeof(renamed));
            snprintf(target, sizeof(target), "%s", renamed);
        }
    }

    /* Stream-copy in 64 KiB constant buffer so cross-filesystem saves always succeed. */
    FILE *src = fopen(rec.part_path, "rb");
    FILE *dst = src ? fopen(target, "wb") : NULL;
    if (!src || !dst) {
        if (src) fclose(src);
        if (dst) fclose(dst);
        fs_set_reason(reason_out, reason_cap, "save-open-failed");
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc(SYNAPSE_FILE_STREAM_CHUNK_SIZE);
    bool copy_ok = (buf != NULL);
    size_t n;
    while (copy_ok && (n = fread(buf, 1U, SYNAPSE_FILE_STREAM_CHUNK_SIZE, src)) > 0U) {
        if (fwrite(buf, 1U, n, dst) != n) copy_ok = false;
    }
    if (ferror(src) != 0 || ferror(dst) != 0 || fflush(dst) != 0) copy_ok = false;
    free(buf);
    fclose(src);
    if (fclose(dst) != 0) copy_ok = false;
    if (!copy_ok) {
        remove(target);
        fs_set_reason(reason_out, reason_cap, "save-write-failed");
        return -1;
    }

    remove(rec.part_path);
    rec.state = SYNAPSE_STREAM_SAVED;
    snprintf(rec.saved_path, sizeof(rec.saved_path), "%s", target);
    rec.updated_at = (uint64_t)time(NULL);
    (void)synapse_fstr_upsert(state_dir, &rec);

    if (final_path_out && final_cap > 0U) snprintf(final_path_out, final_cap, "%s", target);
    fs_set_reason(action_out, action_cap, "saved");
    fs_set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_fstr_write_list_json(FILE *out,
                                 const synapse_file_stream_record *items,
                                 size_t count) {
    if (!out) return -1;
    fprintf(out, "{\"schema\":\"" SYNAPSE_FILE_STREAM_LIST_SCHEMA_V2 "\",\"count\":%zu,\"streams\":[", count);
    for (size_t i = 0U; i < count; ++i) {
        if (i > 0U) fputc(',', out);
        fs_fprint_record_json(out, &items[i]);
    }
    fputs("]}\n", out);
    return ferror(out) ? -1 : 0;
}

int synapse_fstr_write_list_text(FILE *out,
                                 const synapse_file_stream_record *items,
                                 size_t count) {
    if (!out) return -1;
    fprintf(out, "file streams (v2): %zu\n", count);
    for (size_t i = 0U; i < count; ++i) {
        const synapse_file_stream_record *r = &items[i];
        fprintf(out, "  %s [%s] %s %" PRIu64 "/%" PRIu64 " B (%" PRIu64 " B/s) peer=%s\n",
                r->transfer_id, synapse_fstr_state_name(r->state),
                r->relative_path[0] ? r->relative_path : r->file_name,
                r->received_bytes, r->total_bytes, r->speed_bps, r->peer);
    }
    return ferror(out) ? -1 : 0;
}
