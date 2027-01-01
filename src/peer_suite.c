// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "peer_suite.h"
#include "trust.h"

#include <synapse/core.h>

#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PEER_MEDIA_STORE_FILE "peer-media.json"
#define PEER_MEDIA_STORE_SCHEMA "synapse.continuity.peer-media-store/v1"
#define HANDOFF_STORE_FILE "activity-handoffs.json"
#define HANDOFF_STORE_SCHEMA "synapse.continuity.handoff-store/v1"
#define RING_STORE_FILE "find-ring.json"
#define RING_STORE_SCHEMA "synapse.continuity.ring-store/v1"
#define SUITE_MAX_STORE_BYTES (512U * 1024U)

static void set_reason_out(char *reason, size_t cap, const char *value) {
    if (reason && cap > 0U) {
        (void)snprintf(reason, cap, "%s", value ? value : "failed");
    }
}

static bool copy_clean_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) return false;
    dst[0] = '\0';
    if (!src) return true;
    size_t len = strnlen(src, cap);
    if (len >= cap) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20U || c == 0x7FU) return false;
    }
    memcpy(dst, src, len + 1U);
    return true;
}

static void copy_truncated_clean(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) return;
    dst[0] = '\0';
    if (!src) return;
    size_t w = 0U;
    for (size_t i = 0U; src[i] != '\0' && w + 1U < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20U || c == 0x7FU) {
            dst[w++] = '?';
            continue;
        }
        if ((c & 0x80U) != 0U) {
            size_t seq = 1U;
            if ((c & 0xE0U) == 0xC0U) seq = 2U;
            else if ((c & 0xF0U) == 0xE0U) seq = 3U;
            else if ((c & 0xF8U) == 0xF0U) seq = 4U;
            if (w + seq >= cap) break;
        }
        dst[w++] = (char)c;
    }
    dst[w] = '\0';
}

static int ensure_dir_0700(const char *dir) {
    if (!dir || dir[0] != '/') return -1;
    char tmp[SYNAPSE_PATH_MAX];
    size_t len = strnlen(dir, sizeof(tmp));
    if (len == 0U || len >= sizeof(tmp)) return -1;
    memcpy(tmp, dir, len + 1U);
    while (len > 1U && tmp[len - 1U] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;
    (void)chmod(tmp, 0700);
    return 0;
}

static int build_store_path(const char *state_dir, const char *file_name, char *out, size_t cap) {
    if (!state_dir || state_dir[0] != '/' || !file_name || !out || cap == 0U) return -1;
    int n = snprintf(out, cap, "%s/%s", state_dir, file_name);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

static int write_atomic_0600(const char *state_dir, const char *file_name, const char *text) {
    if (!text || ensure_dir_0700(state_dir) != 0) return -1;
    char target[SYNAPSE_PATH_MAX];
    char tmp_path[SYNAPSE_PATH_MAX];
    if (build_store_path(state_dir, file_name, target, sizeof(target)) != 0) return -1;
    uint32_t rnd = 0U;
    (void)RAND_bytes((unsigned char *)&rnd, sizeof(rnd));
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld.%08x",
                     target, (long)getpid(), (unsigned)rnd);
    if (n <= 0 || (size_t)n >= sizeof(tmp_path)) return -1;
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    size_t len = strlen(text);
    size_t off = 0U;
    while (off < len) {
        ssize_t w = write(fd, text + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_path);
            return -1;
        }
        off += (size_t)w;
    }
    if (fsync(fd) != 0 || close(fd) != 0) {
        unlink(tmp_path);
        return -1;
    }
    if (rename(tmp_path, target) != 0) {
        unlink(tmp_path);
        return -1;
    }
    return 0;
}

static json_object *load_store_json(const char *state_dir, const char *file_name,
                                    const char *expected_schema, bool *present_out) {
    if (present_out) *present_out = false;
    char path[SYNAPSE_PATH_MAX];
    if (build_store_path(state_dir, file_name, path, sizeof(path)) != 0) return NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT) return NULL;
        errno = EIO;
        return NULL;
    }
    if (present_out) *present_out = true;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || (size_t)st.st_size > SUITE_MAX_STORE_BYTES) {
        close(fd);
        errno = EINVAL;
        return NULL;
    }
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1U);
    if (!buf) {
        close(fd);
        return NULL;
    }
    size_t got = 0U;
    while (got < sz) {
        ssize_t r = read(fd, buf + got, sz - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return NULL;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got != sz) {
        free(buf);
        errno = EIO;
        return NULL;
    }
    buf[sz] = '\0';

    json_tokener *tok = json_tokener_new();
    if (!tok) {
        free(buf);
        return NULL;
    }
    json_object *root = json_tokener_parse_ex(tok, buf, (int)sz);
    enum json_tokener_error jerr = json_tokener_get_error(tok);
    json_tokener_free(tok);
    free(buf);
    if (!root || jerr != json_tokener_success || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        errno = EINVAL;
        return NULL;
    }
    json_object *schema_obj = NULL;
    if (!json_object_object_get_ex(root, "schema", &schema_obj) ||
        !json_object_is_type(schema_obj, json_type_string) ||
        strcmp(json_object_get_string(schema_obj), expected_schema) != 0) {
        json_object_put(root);
        errno = EINVAL;
        return NULL;
    }
    return root;
}

static json_object *parse_bounded_object(const char *doc, size_t len, size_t max_len,
                                         const char *expected_schema) {
    if (!doc || len == 0U || len > max_len) return NULL;
    json_tokener *tok = json_tokener_new();
    if (!tok) return NULL;
    json_object *root = json_tokener_parse_ex(tok, doc, (int)len);
    enum json_tokener_error jerr = json_tokener_get_error(tok);
    json_tokener_free(tok);
    if (!root || jerr != json_tokener_success || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        return NULL;
    }
    if (expected_schema) {
        json_object *schema_obj = NULL;
        if (!json_object_object_get_ex(root, "schema", &schema_obj) ||
            !json_object_is_type(schema_obj, json_type_string) ||
            strcmp(json_object_get_string(schema_obj), expected_schema) != 0) {
            json_object_put(root);
            return NULL;
        }
    }
    return root;
}

static int json_opt_tribool(json_object *obj, const char *key) {
    json_object *val = NULL;
    if (!json_object_object_get_ex(obj, key, &val) || !val ||
        json_object_is_type(val, json_type_null))
        return -1;
    if (!json_object_is_type(val, json_type_boolean)) return -2;
    return json_object_get_boolean(val) ? 1 : 0;
}

static void json_add_tribool(json_object *obj, const char *key, int value) {
    if (value < 0) json_object_object_add(obj, key, NULL);
    else json_object_object_add(obj, key, json_object_new_boolean(value != 0));
}

static bool token_with_prefix_valid(const char *token, const char *prefix) {
    if (!token || !prefix) return false;
    size_t plen = strlen(prefix);
    size_t len = strnlen(token, 40U);
    if (len <= plen || len >= 40U || strncmp(token, prefix, plen) != 0) return false;
    for (size_t i = plen; i < len; ++i) {
        char ch = token[i];
        bool ok = (ch >= 'a' && ch <= 'f') || (ch >= '0' && ch <= '9') || ch == '-';
        if (!ok) return false;
    }
    return true;
}

static void make_prefixed_token(const char *prefix, uint64_t now_epoch, char *out, size_t cap) {
    uint32_t rnd = 0U;
    if (RAND_bytes((unsigned char *)&rnd, sizeof(rnd)) != 1) {
        rnd = (uint32_t)(((unsigned)getpid() << 16) ^ (unsigned)now_epoch);
    }
    (void)snprintf(out, cap, "%s%llu-%08x",
                   prefix, (unsigned long long)now_epoch, (unsigned)rnd);
}

/* =========================================================================
 * 1. Cross-Node Media Snapshot (media-control/v1)
 * ========================================================================= */

static json_object *peer_media_player_to_json(const continuity_peer_media_player *pl) {
    json_object *obj = json_object_new_object();
    json_object_object_add(obj, "id", json_object_new_string(pl->id));
    json_object_object_add(obj, "service", json_object_new_string(pl->service));
    json_object_object_add(obj, "desktopEntry",
                           pl->desktop_entry[0] ? json_object_new_string(pl->desktop_entry) : NULL);
    json_object_object_add(obj, "playbackStatus",
                           pl->playback_status[0] ? json_object_new_string(pl->playback_status) : NULL);
    json_object_object_add(obj, "title",
                           pl->title[0] ? json_object_new_string(pl->title) : NULL);
    json_object_object_add(obj, "artist",
                           pl->artist[0] ? json_object_new_string(pl->artist) : NULL);
    json_add_tribool(obj, "canControl", pl->can_control);
    json_add_tribool(obj, "canPlay", pl->can_play);
    json_add_tribool(obj, "canPause", pl->can_pause);
    json_add_tribool(obj, "canGoNext", pl->can_go_next);
    json_add_tribool(obj, "canGoPrevious", pl->can_go_previous);
    json_add_tribool(obj, "canSeek", pl->can_seek);
    return obj;
}

static json_object *peer_media_report_to_json(const continuity_peer_media_report *rep,
                                              bool include_schema) {
    json_object *obj = json_object_new_object();
    if (include_schema) {
        json_object_object_add(obj, "schema",
                               json_object_new_string(SYNAPSE_PEER_MEDIA_REPORT_SCHEMA));
    }
    json_object_object_add(obj, "peer", json_object_new_string(rep->peer));
    json_object_object_add(obj, "available", json_object_new_boolean(rep->available));
    json_object_object_add(obj, "reason", json_object_new_string(rep->reason));
    json_object_object_add(obj, "count", json_object_new_uint64(rep->player_count));
    json_object *arr = json_object_new_array();
    for (size_t i = 0U; i < rep->stored_count; ++i) {
        json_object_array_add(arr, peer_media_player_to_json(&rep->players[i]));
    }
    json_object_object_add(obj, "players", arr);
    json_object_object_add(obj, "reportedAt", json_object_new_uint64(rep->reported_at));
    json_object_object_add(obj, "originProven", json_object_new_boolean(rep->origin_proven));
    json_object_object_add(obj, "trust",
                           json_object_new_string(rep->trust[0] ? rep->trust : "unattested"));
    return obj;
}

static bool peer_media_report_from_json(json_object *obj, continuity_peer_media_report *out) {
    if (!obj || !out || !json_object_is_type(obj, json_type_object)) return false;
    memset(out, 0, sizeof(*out));
    json_object *peer_obj = NULL, *avail_obj = NULL, *reason_obj = NULL;
    json_object *count_obj = NULL, *players_obj = NULL, *rep_obj = NULL;
    if (!json_object_object_get_ex(obj, "peer", &peer_obj) ||
        !json_object_is_type(peer_obj, json_type_string) ||
        !copy_clean_str(out->peer, sizeof(out->peer), json_object_get_string(peer_obj)) ||
        !continuity_peer_id_valid(out->peer))
        return false;
    if (!json_object_object_get_ex(obj, "available", &avail_obj) ||
        !json_object_is_type(avail_obj, json_type_boolean))
        return false;
    out->available = json_object_get_boolean(avail_obj);
    if (!json_object_object_get_ex(obj, "reason", &reason_obj) ||
        !json_object_is_type(reason_obj, json_type_string) ||
        !copy_clean_str(out->reason, sizeof(out->reason), json_object_get_string(reason_obj)) ||
        out->reason[0] == '\0')
        return false;
    if (!json_object_object_get_ex(obj, "count", &count_obj) ||
        !json_object_is_type(count_obj, json_type_int))
        return false;
    int64_t cnt = json_object_get_int64(count_obj);
    if (cnt < 0 || cnt > 256) return false;
    out->player_count = (uint64_t)cnt;

    if (!json_object_object_get_ex(obj, "reportedAt", &rep_obj) ||
        !json_object_is_type(rep_obj, json_type_int))
        return false;
    int64_t rat = json_object_get_int64(rep_obj);
    if (rat <= 0) return false;
    out->reported_at = (uint64_t)rat;

    if (!json_object_object_get_ex(obj, "players", &players_obj) ||
        !json_object_is_type(players_obj, json_type_array))
        return false;
    size_t alen = json_object_array_length(players_obj);
    if (alen > CONTINUITY_MEDIA_MAX_PLAYERS) return false;
    size_t limit = alen < CONTINUITY_PEER_MEDIA_MAX_PLAYERS ? alen : CONTINUITY_PEER_MEDIA_MAX_PLAYERS;
    for (size_t i = 0U; i < limit; ++i) {
        json_object *p = json_object_array_get_idx(players_obj, i);
        if (!p || !json_object_is_type(p, json_type_object)) return false;
        continuity_peer_media_player *dst = &out->players[out->stored_count];
        json_object *id_o = NULL, *svc_o = NULL, *desk_o = NULL, *st_o = NULL;
        json_object *title_o = NULL, *art_o = NULL;
        if (!json_object_object_get_ex(p, "id", &id_o) ||
            !json_object_is_type(id_o, json_type_string) ||
            !copy_clean_str(dst->id, sizeof(dst->id), json_object_get_string(id_o)))
            return false;
        if (!json_object_object_get_ex(p, "service", &svc_o) ||
            !json_object_is_type(svc_o, json_type_string) ||
            !copy_clean_str(dst->service, sizeof(dst->service), json_object_get_string(svc_o)))
            return false;
        if (json_object_object_get_ex(p, "desktopEntry", &desk_o) && desk_o &&
            !json_object_is_type(desk_o, json_type_null)) {
            if (!json_object_is_type(desk_o, json_type_string)) return false;
            copy_truncated_clean(dst->desktop_entry, sizeof(dst->desktop_entry),
                                 json_object_get_string(desk_o));
        }
        if (json_object_object_get_ex(p, "playbackStatus", &st_o) && st_o &&
            !json_object_is_type(st_o, json_type_null)) {
            if (!json_object_is_type(st_o, json_type_string)) return false;
            copy_truncated_clean(dst->playback_status, sizeof(dst->playback_status),
                                 json_object_get_string(st_o));
        }
        if (json_object_object_get_ex(p, "title", &title_o) && title_o &&
            !json_object_is_type(title_o, json_type_null)) {
            if (!json_object_is_type(title_o, json_type_string)) return false;
            copy_truncated_clean(dst->title, sizeof(dst->title),
                                 json_object_get_string(title_o));
        }
        if (json_object_object_get_ex(p, "artist", &art_o) && art_o &&
            !json_object_is_type(art_o, json_type_null)) {
            if (!json_object_is_type(art_o, json_type_string)) return false;
            copy_truncated_clean(dst->artist, sizeof(dst->artist),
                                 json_object_get_string(art_o));
        }
        dst->can_control = json_opt_tribool(p, "canControl");
        dst->can_play = json_opt_tribool(p, "canPlay");
        dst->can_pause = json_opt_tribool(p, "canPause");
        dst->can_go_next = json_opt_tribool(p, "canGoNext");
        dst->can_go_previous = json_opt_tribool(p, "canGoPrevious");
        dst->can_seek = json_opt_tribool(p, "canSeek");
        if (dst->can_control < -1 || dst->can_play < -1 || dst->can_pause < -1 ||
            dst->can_go_next < -1 || dst->can_go_previous < -1 || dst->can_seek < -1)
            return false;
        out->stored_count++;
    }

    json_object *op_o = NULL, *tr_o = NULL;
    if (json_object_object_get_ex(obj, "originProven", &op_o) &&
        json_object_is_type(op_o, json_type_boolean))
        out->origin_proven = json_object_get_boolean(op_o);
    if (json_object_object_get_ex(obj, "trust", &tr_o) &&
        json_object_is_type(tr_o, json_type_string))
        (void)copy_clean_str(out->trust, sizeof(out->trust), json_object_get_string(tr_o));
    if (!out->trust[0]) (void)snprintf(out->trust, sizeof(out->trust), "%s", "unattested");
    return true;
}

int continuity_peer_media_report_write(const continuity_media_inventory *inventory,
                                       const char *peer_id, uint64_t reported_at,
                                       char *out, size_t cap) {
    if (!inventory || !continuity_peer_id_valid(peer_id) || !out || cap == 0U) return -1;
    continuity_peer_media_report rep;
    memset(&rep, 0, sizeof(rep));
    (void)snprintf(rep.peer, sizeof(rep.peer), "%s", peer_id);
    rep.available = inventory->available;
    copy_truncated_clean(rep.reason, sizeof(rep.reason),
                         inventory->reason[0] ? inventory->reason : "no-players");
    rep.player_count = (uint64_t)inventory->count;
    rep.reported_at = reported_at > 0U ? reported_at : (uint64_t)time(NULL);
    rep.origin_proven = false;
    (void)snprintf(rep.trust, sizeof(rep.trust), "%s", "unattested");
    size_t limit = inventory->count < CONTINUITY_PEER_MEDIA_MAX_PLAYERS
                       ? inventory->count
                       : CONTINUITY_PEER_MEDIA_MAX_PLAYERS;
    for (size_t i = 0U; i < limit; ++i) {
        const continuity_media_player *src = &inventory->players[i];
        continuity_peer_media_player *dst = &rep.players[rep.stored_count++];
        copy_truncated_clean(dst->id, sizeof(dst->id), src->id);
        copy_truncated_clean(dst->service, sizeof(dst->service), src->service);
        copy_truncated_clean(dst->desktop_entry, sizeof(dst->desktop_entry), src->desktop_entry);
        copy_truncated_clean(dst->playback_status, sizeof(dst->playback_status), src->playback_status);
        copy_truncated_clean(dst->title, sizeof(dst->title), src->title);
        if (src->artist_count > 0U) {
            copy_truncated_clean(dst->artist, sizeof(dst->artist), src->artists[0]);
        }
        dst->can_control = src->can_control;
        dst->can_play = src->can_play;
        dst->can_pause = src->can_pause;
        dst->can_go_next = src->can_go_next;
        dst->can_go_previous = src->can_go_previous;
        dst->can_seek = src->can_seek;
    }

    json_object *doc = peer_media_report_to_json(&rep, true);
    const char *text = json_object_to_json_string_ext(
        doc, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    int rc = -1;
    if (text) {
        size_t tlen = strlen(text);
        if (tlen + 1U < cap) {
            memcpy(out, text, tlen);
            out[tlen] = '\n';
            out[tlen + 1U] = '\0';
            rc = 0;
        }
    }
    json_object_put(doc);
    return rc;
}

static int load_peer_media_store(const char *state_dir,
                                 continuity_peer_media_report reports[CONTINUITY_PEER_MEDIA_MAX_REPORTS],
                                 size_t *count_out) {
    if (!state_dir || !reports || !count_out) return -1;
    *count_out = 0U;
    bool present = false;
    json_object *root = load_store_json(state_dir, PEER_MEDIA_STORE_FILE,
                                        PEER_MEDIA_STORE_SCHEMA, &present);
    if (!root) return present ? -1 : 0;
    json_object *arr = NULL;
    if (!json_object_object_get_ex(root, "reports", &arr) ||
        !json_object_is_type(arr, json_type_array)) {
        json_object_put(root);
        return -1;
    }
    size_t n = json_object_array_length(arr);
    if (n > CONTINUITY_PEER_MEDIA_MAX_REPORTS) {
        json_object_put(root);
        return -1;
    }
    for (size_t i = 0U; i < n; ++i) {
        if (!peer_media_report_from_json(json_object_array_get_idx(arr, i), &reports[i])) {
            json_object_put(root);
            return -1;
        }
    }
    *count_out = n;
    json_object_put(root);
    return 0;
}

static int save_peer_media_store(const char *state_dir,
                                 const continuity_peer_media_report *reports,
                                 size_t count) {
    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(PEER_MEDIA_STORE_SCHEMA));
    json_object *arr = json_object_new_array();
    for (size_t i = 0U; i < count; ++i) {
        json_object_array_add(arr, peer_media_report_to_json(&reports[i], false));
    }
    json_object_object_add(root, "reports", arr);
    const char *text = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    int rc = text ? write_atomic_0600(state_dir, PEER_MEDIA_STORE_FILE, text) : -1;
    json_object_put(root);
    return rc;
}

int continuity_peer_media_record(const char *state_dir, const char *peer_id,
                                 const char *doc, size_t len,
                                 bool origin_proven, const char *trust,
                                 continuity_peer_media_report *out_report,
                                 char *reason, size_t reason_cap) {
    if (!state_dir || !continuity_peer_id_valid(peer_id) || !doc) {
        set_reason_out(reason, reason_cap, "media-arguments");
        return -1;
    }
    if (len == 0U || len > CONTINUITY_MEDIA_DOC_MAX) {
        set_reason_out(reason, reason_cap, "media-too-large");
        return -1;
    }
    json_object *parsed_obj = parse_bounded_object(doc, len, CONTINUITY_MEDIA_DOC_MAX,
                                                   SYNAPSE_PEER_MEDIA_REPORT_SCHEMA);
    if (!parsed_obj) {
        set_reason_out(reason, reason_cap, "media-document");
        return -1;
    }
    continuity_peer_media_report incoming;
    bool ok = peer_media_report_from_json(parsed_obj, &incoming);
    json_object_put(parsed_obj);
    if (!ok) {
        set_reason_out(reason, reason_cap, "media-document");
        return -1;
    }
    bool verified = origin_proven && trust && strcmp(trust, "verified") == 0;
    (void)snprintf(incoming.peer, sizeof(incoming.peer), "%s", peer_id);
    incoming.origin_proven = verified;
    (void)snprintf(incoming.trust, sizeof(incoming.trust), "%s",
                   verified ? "verified" : "unattested");

    continuity_peer_media_report reports[CONTINUITY_PEER_MEDIA_MAX_REPORTS];
    size_t count = 0U;
    if (load_peer_media_store(state_dir, reports, &count) != 0) {
        set_reason_out(reason, reason_cap, "state-load");
        return -1;
    }
    bool replaced = false;
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(reports[i].peer, peer_id) == 0) {
            if (incoming.reported_at < reports[i].reported_at) {
                set_reason_out(reason, reason_cap, "media-stale");
                return -1;
            }
            reports[i] = incoming;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        if (count >= CONTINUITY_PEER_MEDIA_MAX_REPORTS) {
            set_reason_out(reason, reason_cap, "media-capacity");
            return -1;
        }
        reports[count++] = incoming;
    }
    if (save_peer_media_store(state_dir, reports, count) != 0) {
        set_reason_out(reason, reason_cap, "state-save");
        return -1;
    }
    if (out_report) *out_report = incoming;
    set_reason_out(reason, reason_cap, "recorded");
    return 0;
}

int continuity_peer_media_print(const char *state_dir, output_format format) {
    continuity_peer_media_report reports[CONTINUITY_PEER_MEDIA_MAX_REPORTS];
    size_t count = 0U;
    if (load_peer_media_store(state_dir, reports, &count) != 0) return -1;
    if (format == OUTPUT_JSON) {
        json_object *out = json_object_new_object();
        json_object_object_add(out, "schema", json_object_new_string(SYNAPSE_PEER_MEDIA_LIST_SCHEMA));
        json_object_object_add(out, "count", json_object_new_uint64((uint64_t)count));
        json_object *arr = json_object_new_array();
        for (size_t i = 0U; i < count; ++i) {
            json_object_array_add(arr, peer_media_report_to_json(&reports[i], true));
        }
        json_object_object_add(out, "reports", arr);
        const char *text = json_object_to_json_string_ext(
            out, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
        if (text) puts(text);
        json_object_put(out);
        return text ? 0 : -1;
    }
    printf("peer media snapshots: %zu\n", count);
    for (size_t i = 0U; i < count; ++i) {
        const continuity_peer_media_report *r = &reports[i];
        printf("  %s: %llu player(s) (%s, trust=%s)\n",
               r->peer, (unsigned long long)r->player_count,
               r->reason, r->trust[0] ? r->trust : "unattested");
        for (size_t k = 0U; k < r->stored_count; ++k) {
            const continuity_peer_media_player *pl = &r->players[k];
            printf("    %s [%s] %s",
                   pl->id,
                   pl->playback_status[0] ? pl->playback_status : "Unknown",
                   pl->title[0] ? pl->title : pl->service);
            if (pl->artist[0]) printf(" - %s", pl->artist);
            putchar('\n');
        }
    }
    return 0;
}

/* =========================================================================
 * 2. Registered Activity Handoff (activity-handoff/v1)
 * ========================================================================= */

bool continuity_handoff_token_valid(const char *token) {
    return token_with_prefix_valid(token, "handoff-");
}

bool continuity_handoff_app_valid(const char *app_id) {
    if (!app_id) return false;
    size_t len = strnlen(app_id, CONTINUITY_HANDOFF_APP_LEN);
    if (len == 0U || len >= CONTINUITY_HANDOFF_APP_LEN) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)app_id[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

bool continuity_handoff_uri_valid(const char *uri) {
    if (!uri) return false;
    size_t len = strnlen(uri, CONTINUITY_HANDOFF_URI_LEN);
    if (len < 8U || len >= CONTINUITY_HANDOFF_URI_LEN) return false;
    bool allowed = strncmp(uri, "https://", 8) == 0 ||
                   strncmp(uri, "http://", 7) == 0 ||
                   strncmp(uri, "synapse://", 10) == 0;
    if (!allowed) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)uri[i];
        if (c <= 0x20U || c == 0x7FU || c == '"' || c == '<' || c == '>' || c == '\\')
            return false;
    }
    return true;
}

int continuity_handoff_build_live_json(const char *app_id, const char *uri, const char *title,
                                       uint32_t ttl_seconds, uint64_t now_epoch,
                                       char *out, size_t cap) {
    if (!continuity_handoff_app_valid(app_id) || !continuity_handoff_uri_valid(uri) ||
        !out || cap == 0U)
        return -1;
    if (ttl_seconds < CONTINUITY_HANDOFF_TTL_MIN_SEC ||
        ttl_seconds > CONTINUITY_HANDOFF_TTL_MAX_SEC)
        return -1;
    char clean_title[CONTINUITY_HANDOFF_TITLE_LEN];
    if (!copy_clean_str(clean_title, sizeof(clean_title), title ? title : "")) return -1;
    uint64_t created = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    uint64_t expires = created + (uint64_t)ttl_seconds;

    json_object *doc = json_object_new_object();
    json_object_object_add(doc, "schema", json_object_new_string(SYNAPSE_HANDOFF_WIRE_SCHEMA));
    json_object_object_add(doc, "mime", json_object_new_string(CONTINUITY_HANDOFF_MIME));
    json_object_object_add(doc, "appId", json_object_new_string(app_id));
    json_object_object_add(doc, "uri", json_object_new_string(uri));
    json_object_object_add(doc, "title", json_object_new_string(clean_title));
    json_object_object_add(doc, "createdAt", json_object_new_uint64(created));
    json_object_object_add(doc, "ttlSeconds", json_object_new_uint64((uint64_t)ttl_seconds));
    json_object_object_add(doc, "expiresAt", json_object_new_uint64(expires));
    const char *text = json_object_to_json_string_ext(
        doc, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    int rc = -1;
    if (text) {
        size_t tlen = strlen(text);
        if (tlen + 1U < cap) {
            memcpy(out, text, tlen + 1U);
            rc = 0;
        }
    }
    json_object_put(doc);
    return rc;
}

bool continuity_handoff_has_live_ttl(const char *doc, size_t len) {
    json_object *root = parse_bounded_object(doc, len, CONTINUITY_HANDOFF_DOC_MAX,
                                             SYNAPSE_HANDOFF_WIRE_SCHEMA);
    if (!root) return false;
    json_object *exp_o = NULL, *ttl_o = NULL;
    bool has = json_object_object_get_ex(root, "expiresAt", &exp_o) &&
               json_object_is_type(exp_o, json_type_int) &&
               json_object_get_int64(exp_o) > 0 &&
               json_object_object_get_ex(root, "ttlSeconds", &ttl_o) &&
               json_object_is_type(ttl_o, json_type_int) &&
               json_object_get_int64(ttl_o) > 0;
    json_object_put(root);
    return has;
}

static json_object *handoff_item_to_json(const continuity_handoff_item *item,
                                         bool include_expired, uint64_t now_epoch) {
    json_object *obj = json_object_new_object();
    json_object_object_add(obj, "id", json_object_new_string(item->id));
    json_object_object_add(obj, "peer", json_object_new_string(item->peer));
    json_object_object_add(obj, "appId", json_object_new_string(item->app_id));
    json_object_object_add(obj, "uri", json_object_new_string(item->uri));
    json_object_object_add(obj, "title", json_object_new_string(item->title));
    json_object_object_add(obj, "createdAt", json_object_new_uint64(item->created_at));
    json_object_object_add(obj, "ttlSeconds", json_object_new_uint64((uint64_t)item->ttl_seconds));
    json_object_object_add(obj, "expiresAt", json_object_new_uint64(item->expires_at));
    if (include_expired) {
        json_object_object_add(obj, "expired",
                               json_object_new_boolean(now_epoch >= item->expires_at));
    }
    json_object_object_add(obj, "originProven", json_object_new_boolean(item->origin_proven));
    json_object_object_add(obj, "trust",
                           json_object_new_string(item->trust[0] ? item->trust : "unattested"));
    return obj;
}

static bool handoff_item_from_json(json_object *obj, continuity_handoff_item *out) {
    if (!obj || !out || !json_object_is_type(obj, json_type_object)) return false;
    memset(out, 0, sizeof(*out));
    json_object *id_o = NULL, *peer_o = NULL, *app_o = NULL, *uri_o = NULL, *title_o = NULL;
    json_object *cr_o = NULL, *ttl_o = NULL, *exp_o = NULL, *op_o = NULL, *tr_o = NULL;
    if (!json_object_object_get_ex(obj, "id", &id_o) ||
        !json_object_is_type(id_o, json_type_string) ||
        !copy_clean_str(out->id, sizeof(out->id), json_object_get_string(id_o)) ||
        !continuity_handoff_token_valid(out->id))
        return false;
    if (!json_object_object_get_ex(obj, "peer", &peer_o) ||
        !json_object_is_type(peer_o, json_type_string) ||
        !copy_clean_str(out->peer, sizeof(out->peer), json_object_get_string(peer_o)) ||
        !continuity_peer_id_valid(out->peer))
        return false;
    if (!json_object_object_get_ex(obj, "appId", &app_o) ||
        !json_object_is_type(app_o, json_type_string) ||
        !copy_clean_str(out->app_id, sizeof(out->app_id), json_object_get_string(app_o)) ||
        !continuity_handoff_app_valid(out->app_id))
        return false;
    if (!json_object_object_get_ex(obj, "uri", &uri_o) ||
        !json_object_is_type(uri_o, json_type_string) ||
        !copy_clean_str(out->uri, sizeof(out->uri), json_object_get_string(uri_o)) ||
        !continuity_handoff_uri_valid(out->uri))
        return false;
    if (json_object_object_get_ex(obj, "title", &title_o) && title_o &&
        !json_object_is_type(title_o, json_type_null)) {
        if (!json_object_is_type(title_o, json_type_string) ||
            !copy_clean_str(out->title, sizeof(out->title), json_object_get_string(title_o)))
            return false;
    }
    if (!json_object_object_get_ex(obj, "createdAt", &cr_o) ||
        !json_object_is_type(cr_o, json_type_int) ||
        !json_object_object_get_ex(obj, "ttlSeconds", &ttl_o) ||
        !json_object_is_type(ttl_o, json_type_int) ||
        !json_object_object_get_ex(obj, "expiresAt", &exp_o) ||
        !json_object_is_type(exp_o, json_type_int))
        return false;
    int64_t cr = json_object_get_int64(cr_o);
    int64_t ttl = json_object_get_int64(ttl_o);
    int64_t exp = json_object_get_int64(exp_o);
    if (cr <= 0 || ttl < (int64_t)CONTINUITY_HANDOFF_TTL_MIN_SEC ||
        ttl > (int64_t)CONTINUITY_HANDOFF_TTL_MAX_SEC || exp <= cr)
        return false;
    out->created_at = (uint64_t)cr;
    out->ttl_seconds = (uint32_t)ttl;
    out->expires_at = (uint64_t)exp;
    if (json_object_object_get_ex(obj, "originProven", &op_o) &&
        json_object_is_type(op_o, json_type_boolean))
        out->origin_proven = json_object_get_boolean(op_o);
    if (json_object_object_get_ex(obj, "trust", &tr_o) &&
        json_object_is_type(tr_o, json_type_string))
        (void)copy_clean_str(out->trust, sizeof(out->trust), json_object_get_string(tr_o));
    if (!out->trust[0]) (void)snprintf(out->trust, sizeof(out->trust), "%s", "unattested");
    return true;
}

static int load_handoff_store(const char *state_dir,
                              continuity_handoff_item items[CONTINUITY_HANDOFF_MAX_RECORDS],
                              size_t *count_out) {
    if (!state_dir || !items || !count_out) return -1;
    *count_out = 0U;
    bool present = false;
    json_object *root = load_store_json(state_dir, HANDOFF_STORE_FILE,
                                        HANDOFF_STORE_SCHEMA, &present);
    if (!root) return present ? -1 : 0;
    json_object *arr = NULL;
    if (!json_object_object_get_ex(root, "handoffs", &arr) ||
        !json_object_is_type(arr, json_type_array)) {
        json_object_put(root);
        return -1;
    }
    size_t n = json_object_array_length(arr);
    if (n > CONTINUITY_HANDOFF_MAX_RECORDS) {
        json_object_put(root);
        return -1;
    }
    for (size_t i = 0U; i < n; ++i) {
        if (!handoff_item_from_json(json_object_array_get_idx(arr, i), &items[i])) {
            json_object_put(root);
            return -1;
        }
    }
    *count_out = n;
    json_object_put(root);
    return 0;
}

static int save_handoff_store(const char *state_dir,
                              const continuity_handoff_item *items,
                              size_t count) {
    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(HANDOFF_STORE_SCHEMA));
    json_object *arr = json_object_new_array();
    for (size_t i = 0U; i < count; ++i) {
        json_object_array_add(arr, handoff_item_to_json(&items[i], false, 0U));
    }
    json_object_object_add(root, "handoffs", arr);
    const char *text = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    int rc = text ? write_atomic_0600(state_dir, HANDOFF_STORE_FILE, text) : -1;
    json_object_put(root);
    return rc;
}

int continuity_handoff_record(const char *state_dir, const char *peer_id,
                              const char *doc, size_t len,
                              bool origin_proven, const char *trust,
                              uint64_t now_epoch,
                              continuity_handoff_item *out_item,
                              char *reason, size_t reason_cap) {
    if (!state_dir || !continuity_peer_id_valid(peer_id) || !doc) {
        set_reason_out(reason, reason_cap, "handoff-arguments");
        return -1;
    }
    if (len == 0U || len > CONTINUITY_HANDOFF_DOC_MAX) {
        set_reason_out(reason, reason_cap, "handoff-too-large");
        return -1;
    }
    json_object *root = parse_bounded_object(doc, len, CONTINUITY_HANDOFF_DOC_MAX,
                                             SYNAPSE_HANDOFF_WIRE_SCHEMA);
    if (!root) {
        set_reason_out(reason, reason_cap, "handoff-document");
        return -1;
    }
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    continuity_handoff_item item;
    memset(&item, 0, sizeof(item));
    make_prefixed_token("handoff-", now, item.id, sizeof(item.id));
    (void)snprintf(item.peer, sizeof(item.peer), "%s", peer_id);

    json_object *app_o = NULL, *uri_o = NULL, *title_o = NULL, *ttl_o = NULL;
    bool ok = json_object_object_get_ex(root, "appId", &app_o) &&
              json_object_is_type(app_o, json_type_string) &&
              copy_clean_str(item.app_id, sizeof(item.app_id), json_object_get_string(app_o)) &&
              continuity_handoff_app_valid(item.app_id) &&
              json_object_object_get_ex(root, "uri", &uri_o) &&
              json_object_is_type(uri_o, json_type_string) &&
              copy_clean_str(item.uri, sizeof(item.uri), json_object_get_string(uri_o)) &&
              continuity_handoff_uri_valid(item.uri);
    if (ok && json_object_object_get_ex(root, "title", &title_o) && title_o &&
        !json_object_is_type(title_o, json_type_null)) {
        ok = json_object_is_type(title_o, json_type_string) &&
             copy_clean_str(item.title, sizeof(item.title), json_object_get_string(title_o));
    }
    int64_t ttl = (int64_t)CONTINUITY_HANDOFF_TTL_DEFAULT_SEC;
    if (ok && json_object_object_get_ex(root, "ttlSeconds", &ttl_o)) {
        if (!json_object_is_type(ttl_o, json_type_int)) ok = false;
        else ttl = json_object_get_int64(ttl_o);
    }
    json_object_put(root);
    if (!ok || ttl < (int64_t)CONTINUITY_HANDOFF_TTL_MIN_SEC ||
        ttl > (int64_t)CONTINUITY_HANDOFF_TTL_MAX_SEC) {
        set_reason_out(reason, reason_cap, "handoff-invalid-fields");
        return -1;
    }
    /* Receiver anchors expiry against its own clock bounded by declared TTL so
     * a remote clock skew cannot manufacture an unbounded offer. */
    item.created_at = now;
    item.ttl_seconds = (uint32_t)ttl;
    item.expires_at = now + (uint64_t)item.ttl_seconds;
    bool verified = origin_proven && trust && strcmp(trust, "verified") == 0;
    item.origin_proven = verified;
    (void)snprintf(item.trust, sizeof(item.trust), "%s", verified ? "verified" : "unattested");

    continuity_handoff_item items[CONTINUITY_HANDOFF_MAX_RECORDS];
    size_t count = 0U;
    if (load_handoff_store(state_dir, items, &count) != 0) {
        set_reason_out(reason, reason_cap, "state-load");
        return -1;
    }
    /* Prune already-expired offers first when capacity is full. */
    if (count >= CONTINUITY_HANDOFF_MAX_RECORDS) {
        size_t w = 0U;
        for (size_t i = 0U; i < count; ++i) {
            if (items[i].expires_at > now) items[w++] = items[i];
        }
        count = w;
    }
    if (count >= CONTINUITY_HANDOFF_MAX_RECORDS) {
        set_reason_out(reason, reason_cap, "handoff-capacity");
        return -1;
    }
    items[count++] = item;
    if (save_handoff_store(state_dir, items, count) != 0) {
        set_reason_out(reason, reason_cap, "state-save");
        return -1;
    }
    if (out_item) *out_item = item;
    set_reason_out(reason, reason_cap, "recorded");
    return 0;
}

int continuity_handoff_print_list(const char *state_dir, uint64_t now_epoch, output_format format) {
    continuity_handoff_item items[CONTINUITY_HANDOFF_MAX_RECORDS];
    size_t count = 0U;
    if (load_handoff_store(state_dir, items, &count) != 0) return -1;
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    if (format == OUTPUT_JSON) {
        json_object *out = json_object_new_object();
        json_object_object_add(out, "schema", json_object_new_string(SYNAPSE_HANDOFF_LIST_SCHEMA));
        json_object_object_add(out, "count", json_object_new_uint64((uint64_t)count));
        json_object *arr = json_object_new_array();
        for (size_t i = 0U; i < count; ++i) {
            json_object_array_add(arr, handoff_item_to_json(&items[i], true, now));
        }
        json_object_object_add(out, "handoffs", arr);
        const char *text = json_object_to_json_string_ext(
            out, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
        if (text) puts(text);
        json_object_put(out);
        return text ? 0 : -1;
    }
    printf("pending activity handoffs: %zu\n", count);
    for (size_t i = 0U; i < count; ++i) {
        const continuity_handoff_item *h = &items[i];
        bool expired = now >= h->expires_at;
        printf("  %s from %s app=%s uri=%s (%s, trust=%s)\n",
               h->id, h->peer, h->app_id, h->uri,
               expired ? "expired" : "active",
               h->trust[0] ? h->trust : "unattested");
    }
    return 0;
}

int continuity_handoff_find_item(const char *state_dir, const char *id,
                                 continuity_handoff_item *out_item) {
    if (!state_dir || !continuity_handoff_token_valid(id) || !out_item) return -1;
    continuity_handoff_item items[CONTINUITY_HANDOFF_MAX_RECORDS];
    size_t count = 0U;
    if (load_handoff_store(state_dir, items, &count) != 0) return -1;
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(items[i].id, id) == 0) {
            *out_item = items[i];
            return 0;
        }
    }
    return -1;
}

int continuity_handoff_accept_item(const char *state_dir, const char *id, uint64_t now_epoch,
                                   continuity_handoff_item *out_item,
                                   char *reason, size_t reason_cap) {
    if (!state_dir || !continuity_handoff_token_valid(id)) {
        set_reason_out(reason, reason_cap, "invalid-token");
        return -1;
    }
    continuity_handoff_item items[CONTINUITY_HANDOFF_MAX_RECORDS];
    size_t count = 0U;
    if (load_handoff_store(state_dir, items, &count) != 0) {
        set_reason_out(reason, reason_cap, "state-load");
        return -1;
    }
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(items[i].id, id) != 0) continue;
        if (now >= items[i].expires_at) {
            set_reason_out(reason, reason_cap, "handoff-expired");
            return -1;
        }
        if (!continuity_handoff_app_valid(items[i].app_id) ||
            !continuity_handoff_uri_valid(items[i].uri)) {
            set_reason_out(reason, reason_cap, "handoff-invalid-fields");
            return -1;
        }
        continuity_handoff_item matched = items[i];
        memmove(&items[i], &items[i + 1U], (count - i - 1U) * sizeof(items[0]));
        count--;
        if (save_handoff_store(state_dir, items, count) != 0) {
            set_reason_out(reason, reason_cap, "state-save");
            return -1;
        }
        if (out_item) *out_item = matched;
        set_reason_out(reason, reason_cap, "accepted");
        return 0;
    }
    set_reason_out(reason, reason_cap, "unknown-handoff");
    return -1;
}

int continuity_handoff_dismiss_item(const char *state_dir, const char *id,
                                    char *reason, size_t reason_cap) {
    if (!state_dir || !continuity_handoff_token_valid(id)) {
        set_reason_out(reason, reason_cap, "invalid-token");
        return -1;
    }
    continuity_handoff_item items[CONTINUITY_HANDOFF_MAX_RECORDS];
    size_t count = 0U;
    if (load_handoff_store(state_dir, items, &count) != 0) {
        set_reason_out(reason, reason_cap, "state-load");
        return -1;
    }
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(items[i].id, id) != 0) continue;
        memmove(&items[i], &items[i + 1U], (count - i - 1U) * sizeof(items[0]));
        count--;
        if (save_handoff_store(state_dir, items, count) != 0) {
            set_reason_out(reason, reason_cap, "state-save");
            return -1;
        }
        set_reason_out(reason, reason_cap, "dismissed");
        return 0;
    }
    set_reason_out(reason, reason_cap, "unknown-handoff");
    return -1;
}

/* =========================================================================
 * 3. Rate-Limited Peer Attention / Find-Ring (find-ring/v1)
 * ========================================================================= */

typedef struct {
    bool armed;
    bool require_verified;
    uint64_t armed_until;
    continuity_ring_event events[CONTINUITY_RING_MAX_EVENTS];
    size_t event_count;
} ring_store_data;

bool continuity_ring_token_valid(const char *token) {
    return token_with_prefix_valid(token, "ring-");
}

static json_object *ring_event_to_json(const continuity_ring_event *ev) {
    json_object *obj = json_object_new_object();
    json_object_object_add(obj, "id", json_object_new_string(ev->id));
    json_object_object_add(obj, "peer", json_object_new_string(ev->peer));
    json_object_object_add(obj, "note", json_object_new_string(ev->note));
    json_object_object_add(obj, "receivedAt", json_object_new_uint64(ev->received_at));
    json_object_object_add(obj, "alertedAt", json_object_new_uint64(ev->alerted_at));
    json_object_object_add(obj, "notifyId", json_object_new_uint64((uint64_t)ev->notify_id));
    json_object_object_add(obj, "originProven", json_object_new_boolean(ev->origin_proven));
    json_object_object_add(obj, "trust",
                           json_object_new_string(ev->trust[0] ? ev->trust : "unattested"));
    return obj;
}

static bool ring_event_from_json(json_object *obj, continuity_ring_event *out) {
    if (!obj || !out || !json_object_is_type(obj, json_type_object)) return false;
    memset(out, 0, sizeof(*out));
    json_object *id_o = NULL, *peer_o = NULL, *note_o = NULL;
    json_object *rx_o = NULL, *al_o = NULL, *ni_o = NULL, *op_o = NULL, *tr_o = NULL;
    if (!json_object_object_get_ex(obj, "id", &id_o) ||
        !json_object_is_type(id_o, json_type_string) ||
        !copy_clean_str(out->id, sizeof(out->id), json_object_get_string(id_o)) ||
        !continuity_ring_token_valid(out->id))
        return false;
    if (!json_object_object_get_ex(obj, "peer", &peer_o) ||
        !json_object_is_type(peer_o, json_type_string) ||
        !copy_clean_str(out->peer, sizeof(out->peer), json_object_get_string(peer_o)) ||
        !continuity_peer_id_valid(out->peer))
        return false;
    if (json_object_object_get_ex(obj, "note", &note_o) && note_o &&
        !json_object_is_type(note_o, json_type_null)) {
        if (!json_object_is_type(note_o, json_type_string) ||
            !copy_clean_str(out->note, sizeof(out->note), json_object_get_string(note_o)))
            return false;
    }
    if (!json_object_object_get_ex(obj, "receivedAt", &rx_o) ||
        !json_object_is_type(rx_o, json_type_int))
        return false;
    int64_t rx = json_object_get_int64(rx_o);
    if (rx <= 0) return false;
    out->received_at = (uint64_t)rx;
    if (json_object_object_get_ex(obj, "alertedAt", &al_o) &&
        json_object_is_type(al_o, json_type_int)) {
        int64_t al = json_object_get_int64(al_o);
        if (al >= 0) out->alerted_at = (uint64_t)al;
    }
    if (json_object_object_get_ex(obj, "notifyId", &ni_o) &&
        json_object_is_type(ni_o, json_type_int)) {
        int64_t ni = json_object_get_int64(ni_o);
        if (ni >= 0 && ni <= UINT32_MAX) out->notify_id = (uint32_t)ni;
    }
    if (json_object_object_get_ex(obj, "originProven", &op_o) &&
        json_object_is_type(op_o, json_type_boolean))
        out->origin_proven = json_object_get_boolean(op_o);
    if (json_object_object_get_ex(obj, "trust", &tr_o) &&
        json_object_is_type(tr_o, json_type_string))
        (void)copy_clean_str(out->trust, sizeof(out->trust), json_object_get_string(tr_o));
    if (!out->trust[0]) (void)snprintf(out->trust, sizeof(out->trust), "%s", "unattested");
    return true;
}

static int load_ring_store(const char *state_dir, ring_store_data *out) {
    if (!state_dir || !out) return -1;
    memset(out, 0, sizeof(*out));
    bool present = false;
    json_object *root = load_store_json(state_dir, RING_STORE_FILE,
                                        RING_STORE_SCHEMA, &present);
    if (!root) return present ? -1 : 0;
    json_object *arm_o = NULL, *req_o = NULL, *until_o = NULL, *arr = NULL;
    if (!json_object_object_get_ex(root, "armed", &arm_o) ||
        !json_object_is_type(arm_o, json_type_boolean) ||
        !json_object_object_get_ex(root, "requireVerified", &req_o) ||
        !json_object_is_type(req_o, json_type_boolean) ||
        !json_object_object_get_ex(root, "armedUntil", &until_o) ||
        !json_object_is_type(until_o, json_type_int) ||
        !json_object_object_get_ex(root, "events", &arr) ||
        !json_object_is_type(arr, json_type_array)) {
        json_object_put(root);
        return -1;
    }
    out->armed = json_object_get_boolean(arm_o);
    out->require_verified = json_object_get_boolean(req_o);
    int64_t u = json_object_get_int64(until_o);
    if (u < 0) {
        json_object_put(root);
        return -1;
    }
    out->armed_until = (uint64_t)u;
    size_t n = json_object_array_length(arr);
    if (n > CONTINUITY_RING_MAX_EVENTS) {
        json_object_put(root);
        return -1;
    }
    for (size_t i = 0U; i < n; ++i) {
        if (!ring_event_from_json(json_object_array_get_idx(arr, i), &out->events[i])) {
            json_object_put(root);
            return -1;
        }
    }
    out->event_count = n;
    json_object_put(root);
    return 0;
}

static int save_ring_store(const char *state_dir, const ring_store_data *store) {
    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(RING_STORE_SCHEMA));
    json_object_object_add(root, "armed", json_object_new_boolean(store->armed));
    json_object_object_add(root, "requireVerified", json_object_new_boolean(store->require_verified));
    json_object_object_add(root, "armedUntil", json_object_new_uint64(store->armed_until));
    json_object *arr = json_object_new_array();
    for (size_t i = 0U; i < store->event_count; ++i) {
        json_object_array_add(arr, ring_event_to_json(&store->events[i]));
    }
    json_object_object_add(root, "events", arr);
    const char *text = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    int rc = text ? write_atomic_0600(state_dir, RING_STORE_FILE, text) : -1;
    json_object_put(root);
    return rc;
}

int continuity_ring_arm(const char *state_dir, uint32_t duration_seconds,
                        bool require_verified, uint64_t now_epoch) {
    if (!state_dir ||
        duration_seconds < CONTINUITY_RING_ARM_MIN_SEC ||
        duration_seconds > CONTINUITY_RING_ARM_MAX_SEC)
        return -1;
    ring_store_data store;
    if (load_ring_store(state_dir, &store) != 0) return -1;
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    store.armed = true;
    store.require_verified = require_verified;
    store.armed_until = now + (uint64_t)duration_seconds;
    return save_ring_store(state_dir, &store);
}

int continuity_ring_disarm(const char *state_dir) {
    if (!state_dir) return -1;
    ring_store_data store;
    if (load_ring_store(state_dir, &store) != 0) return -1;
    store.armed = false;
    store.armed_until = 0U;
    return save_ring_store(state_dir, &store);
}

bool continuity_ring_is_armed(const char *state_dir, uint64_t now_epoch) {
    if (!state_dir) return false;
    ring_store_data store;
    if (load_ring_store(state_dir, &store) != 0) return false;
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    return store.armed && store.armed_until > now;
}

int continuity_ring_print_status(const char *state_dir, uint64_t now_epoch, output_format format) {
    ring_store_data store;
    if (load_ring_store(state_dir, &store) != 0) return -1;
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    bool active = store.armed && store.armed_until > now;
    if (format == OUTPUT_JSON) {
        json_object *out = json_object_new_object();
        json_object_object_add(out, "schema", json_object_new_string(SYNAPSE_RING_STATUS_SCHEMA));
        json_object_object_add(out, "armed", json_object_new_boolean(active));
        json_object_object_add(out, "requireVerified", json_object_new_boolean(store.require_verified));
        json_object_object_add(out, "armedUntil",
                               json_object_new_uint64(active ? store.armed_until : 0U));
        json_object_object_add(out, "cooldownSeconds",
                               json_object_new_uint64((uint64_t)CONTINUITY_RING_COOLDOWN_SEC));
        json_object_object_add(out, "pendingEvents",
                               json_object_new_uint64((uint64_t)store.event_count));
        const char *text = json_object_to_json_string_ext(
            out, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
        if (text) puts(text);
        json_object_put(out);
        return text ? 0 : -1;
    }
    printf("ring receiver: %s (requireVerified=%s, armedUntil=%llu, events=%zu)\n",
           active ? "armed" : "disarmed",
           store.require_verified ? "true" : "false",
           (unsigned long long)(active ? store.armed_until : 0U),
           store.event_count);
    return 0;
}

int continuity_ring_request_write(const char *note, uint64_t requested_at, char *out, size_t cap) {
    if (!out || cap == 0U) return -1;
    char clean_note[CONTINUITY_RING_NOTE_LEN];
    if (!copy_clean_str(clean_note, sizeof(clean_note), note ? note : "")) return -1;
    uint64_t ts = requested_at > 0U ? requested_at : (uint64_t)time(NULL);
    json_object *doc = json_object_new_object();
    json_object_object_add(doc, "schema", json_object_new_string(SYNAPSE_RING_WIRE_SCHEMA));
    json_object_object_add(doc, "note", json_object_new_string(clean_note));
    json_object_object_add(doc, "requestedAt", json_object_new_uint64(ts));
    const char *text = json_object_to_json_string_ext(
        doc, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    int rc = -1;
    if (text) {
        size_t tlen = strlen(text);
        if (tlen + 1U < cap) {
            memcpy(out, text, tlen + 1U);
            rc = 0;
        }
    }
    json_object_put(doc);
    return rc;
}

int continuity_ring_record(const char *state_dir, const char *peer_id,
                           const char *doc, size_t len,
                           bool origin_proven, const char *trust,
                           uint64_t now_epoch,
                           continuity_ring_event *out_event,
                           char *reason, size_t reason_cap) {
    if (!state_dir || !continuity_peer_id_valid(peer_id) || !doc) {
        set_reason_out(reason, reason_cap, "ring-arguments");
        return -1;
    }
    if (len == 0U || len > CONTINUITY_RING_DOC_MAX) {
        set_reason_out(reason, reason_cap, "ring-too-large");
        return -1;
    }
    json_object *root = parse_bounded_object(doc, len, CONTINUITY_RING_DOC_MAX,
                                             SYNAPSE_RING_WIRE_SCHEMA);
    if (!root) {
        set_reason_out(reason, reason_cap, "ring-document");
        return -1;
    }
    char clean_note[CONTINUITY_RING_NOTE_LEN] = "";
    json_object *note_o = NULL;
    bool ok = true;
    if (json_object_object_get_ex(root, "note", &note_o) && note_o &&
        !json_object_is_type(note_o, json_type_null)) {
        ok = json_object_is_type(note_o, json_type_string) &&
             copy_clean_str(clean_note, sizeof(clean_note), json_object_get_string(note_o));
    }
    json_object_put(root);
    if (!ok) {
        set_reason_out(reason, reason_cap, "ring-note");
        return -1;
    }

    ring_store_data store;
    if (load_ring_store(state_dir, &store) != 0) {
        set_reason_out(reason, reason_cap, "state-load");
        return -1;
    }
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    if (!store.armed || store.armed_until <= now) {
        set_reason_out(reason, reason_cap, "ring-disarmed");
        return -1;
    }
    bool verified = origin_proven && trust && strcmp(trust, "verified") == 0;
    if (store.require_verified && !verified) {
        set_reason_out(reason, reason_cap, "ring-untrusted");
        return -1;
    }
    for (size_t i = 0U; i < store.event_count; ++i) {
        if (strcmp(store.events[i].peer, peer_id) == 0 &&
            now >= store.events[i].received_at &&
            now - store.events[i].received_at < CONTINUITY_RING_COOLDOWN_SEC) {
            set_reason_out(reason, reason_cap, "ring-rate-limited");
            return -1;
        }
    }

    continuity_ring_event ev;
    memset(&ev, 0, sizeof(ev));
    make_prefixed_token("ring-", now, ev.id, sizeof(ev.id));
    (void)snprintf(ev.peer, sizeof(ev.peer), "%s", peer_id);
    (void)snprintf(ev.note, sizeof(ev.note), "%s", clean_note);
    ev.received_at = now;
    ev.origin_proven = verified;
    (void)snprintf(ev.trust, sizeof(ev.trust), "%s", verified ? "verified" : "unattested");

    if (store.event_count >= CONTINUITY_RING_MAX_EVENTS) {
        memmove(&store.events[0], &store.events[1],
                (CONTINUITY_RING_MAX_EVENTS - 1U) * sizeof(store.events[0]));
        store.event_count = CONTINUITY_RING_MAX_EVENTS - 1U;
    }
    store.events[store.event_count++] = ev;
    if (save_ring_store(state_dir, &store) != 0) {
        set_reason_out(reason, reason_cap, "state-save");
        return -1;
    }
    if (out_event) *out_event = ev;
    set_reason_out(reason, reason_cap, "recorded");
    return 0;
}

int continuity_ring_print_list(const char *state_dir, output_format format) {
    ring_store_data store;
    if (load_ring_store(state_dir, &store) != 0) return -1;
    if (format == OUTPUT_JSON) {
        json_object *out = json_object_new_object();
        json_object_object_add(out, "schema", json_object_new_string(SYNAPSE_RING_LIST_SCHEMA));
        json_object_object_add(out, "count", json_object_new_uint64((uint64_t)store.event_count));
        json_object *arr = json_object_new_array();
        for (size_t i = 0U; i < store.event_count; ++i) {
            json_object_array_add(arr, ring_event_to_json(&store.events[i]));
        }
        json_object_object_add(out, "events", arr);
        const char *text = json_object_to_json_string_ext(
            out, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
        if (text) puts(text);
        json_object_put(out);
        return text ? 0 : -1;
    }
    printf("ring events: %zu\n", store.event_count);
    for (size_t i = 0U; i < store.event_count; ++i) {
        const continuity_ring_event *ev = &store.events[i];
        printf("  %s from %s at %llu (trust=%s%s%s)\n",
               ev->id, ev->peer, (unsigned long long)ev->received_at,
               ev->trust[0] ? ev->trust : "unattested",
               ev->note[0] ? ", note=" : "",
               ev->note[0] ? ev->note : "");
    }
    return 0;
}

int continuity_ring_find_event(const char *state_dir, const char *id,
                               continuity_ring_event *out_event) {
    if (!state_dir || !continuity_ring_token_valid(id) || !out_event) return -1;
    ring_store_data store;
    if (load_ring_store(state_dir, &store) != 0) return -1;
    for (size_t i = 0U; i < store.event_count; ++i) {
        if (strcmp(store.events[i].id, id) == 0) {
            *out_event = store.events[i];
            return 0;
        }
    }
    return -1;
}

int continuity_ring_mark_alerted(const char *state_dir, const char *id,
                                 uint64_t now_epoch, uint32_t notify_id,
                                 continuity_ring_event *out_event,
                                 char *reason, size_t reason_cap) {
    if (!state_dir || !continuity_ring_token_valid(id)) {
        set_reason_out(reason, reason_cap, "invalid-token");
        return -1;
    }
    ring_store_data store;
    if (load_ring_store(state_dir, &store) != 0) {
        set_reason_out(reason, reason_cap, "state-load");
        return -1;
    }
    uint64_t now = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    for (size_t i = 0U; i < store.event_count; ++i) {
        if (strcmp(store.events[i].id, id) != 0) continue;
        store.events[i].alerted_at = now;
        store.events[i].notify_id = notify_id;
        if (save_ring_store(state_dir, &store) != 0) {
            set_reason_out(reason, reason_cap, "state-save");
            return -1;
        }
        if (out_event) *out_event = store.events[i];
        set_reason_out(reason, reason_cap, "alerted");
        return 0;
    }
    set_reason_out(reason, reason_cap, "unknown-ring");
    return -1;
}

/* =========================================================================
 * 4. File Transfer Basename & SHA-256 Digest Helpers
 * ========================================================================= */

bool continuity_file_name_valid(const char *name) {
    if (!name || !name[0]) return false;
    size_t len = strnlen(name, CONTINUITY_FILE_NAME_LEN);
    if (len == 0U || len >= CONTINUITY_FILE_NAME_LEN) return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20U || c == 0x7FU || c == '/' || c == '\\') return false;
    }
    return true;
}

int continuity_file_basename_sanitize(const char *path, char *out, size_t cap) {
    if (!path || !out || cap == 0U) return -1;
    out[0] = '\0';
    const char *base = path;
    for (const char *p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    if (!base[0] || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) return -1;
    size_t w = 0U;
    for (size_t i = 0U; base[i] != '\0' && w + 1U < cap && w + 1U < CONTINUITY_FILE_NAME_LEN; ++i) {
        unsigned char c = (unsigned char)base[i];
        if (c < 0x20U || c == 0x7FU || c == '/' || c == '\\') out[w++] = '_';
        else out[w++] = (char)c;
    }
    out[w] = '\0';
    return continuity_file_name_valid(out) ? 0 : -1;
}

bool continuity_sha256_hex_valid(const char *hex) {
    if (!hex || strnlen(hex, CONTINUITY_SHA256_HEX_LEN) != 64U) return false;
    for (size_t i = 0U; i < 64U; ++i) {
        char c = hex[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

int continuity_fd_sha256_hex(int fd, uint64_t expected_len, char out_hex[CONTINUITY_SHA256_HEX_LEN]) {
    if (fd < 0 || !out_hex) return -1;
    out_hex[0] = '\0';
    if (lseek(fd, 0, SEEK_SET) < 0) return -1;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) return -1;
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) != 1) {
        EVP_MD_CTX_free(ctx);
        return -1;
    }
    uint8_t buf[32768];
    uint64_t total = 0U;
    for (;;) {
        ssize_t r = read(fd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) continue;
            EVP_MD_CTX_free(ctx);
            return -1;
        }
        if (r == 0) break;
        if (EVP_DigestUpdate(ctx, buf, (size_t)r) != 1) {
            EVP_MD_CTX_free(ctx);
            return -1;
        }
        total += (uint64_t)r;
    }
    unsigned char digest[32];
    unsigned int dlen = 0U;
    bool ok = (expected_len == 0U || total == expected_len) &&
              EVP_DigestFinal_ex(ctx, digest, &dlen) == 1 && dlen == 32U;
    EVP_MD_CTX_free(ctx);
    if (!ok || lseek(fd, 0, SEEK_SET) < 0) return -1;
    continuity_hex_encode(digest, 32U, out_hex);
    return 0;
}

int continuity_path_sha256_hex(const char *path, uint64_t *bytes_out,
                               char out_hex[CONTINUITY_SHA256_HEX_LEN]) {
    if (!path || !out_hex) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        close(fd);
        return -1;
    }
    uint64_t sz = (uint64_t)st.st_size;
    int rc = continuity_fd_sha256_hex(fd, sz, out_hex);
    close(fd);
    if (rc == 0 && bytes_out) *bytes_out = sz;
    return rc;
}
