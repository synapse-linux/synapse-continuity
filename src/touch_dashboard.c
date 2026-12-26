// SPDX-License-Identifier: MIT
// TD2a: Local host companion dashboard validator, atomic 0600 profile store,
// app-aware resolver, and symlink-safe read-only local JSON feed reader.

#define _GNU_SOURCE

#include "touch_dashboard.h"
#include "continuity_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define TD_DASH_SCHEMA "synapse.continuity.touch-dashboard/v1"
#define TD_ACTIVE_SCHEMA "synapse.continuity.touch-dashboard-active/v1"

static void set_err(char *buf, size_t cap, const char *msg) {
    if (!buf || cap == 0U) return;
    if (!msg) {
        buf[0] = '\0';
        return;
    }
    size_t len = strnlen(msg, cap - 1U);
    memcpy(buf, msg, len);
    buf[len] = '\0';
}

static bool copy_exact(char *dst, size_t cap, const char *src) {
    if (!dst || !src || cap == 0U) return false;
    size_t len = strnlen(src, cap);
    if (len >= cap) return false;
    memcpy(dst, src, len + 1U);
    return true;
}

static bool valid_slug(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, TD_DASH_ID_LEN);
    if (len == 0U || len >= TD_DASH_ID_LEN) return false;
    unsigned char first = (unsigned char)s[0];
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) return false;
    for (size_t i = 1U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_' || c == '.';
        if (!ok) return false;
        if (c == '.' && s[i - 1U] == '.') return false;
    }
    return true;
}

static bool valid_text(const char *s, size_t max_len, bool allow_empty) {
    if (!s) return false;
    size_t len = strnlen(s, max_len);
    if ((!allow_empty && len == 0U) || len >= max_len) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20U || c == 0x7FU) return false;
    }
    return true;
}

static bool valid_rel_path(const char *p) {
    if (!p) return false;
    size_t len = strnlen(p, TD_DASH_PATH_LEN);
    if (len == 0U || len >= TD_DASH_PATH_LEN) return false;
    if (p[0] == '/' || p[len - 1U] == '/') return false;
    size_t seg_len = 0U;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (c == '/') {
            if (seg_len == 0U) return false;
            seg_len = 0U;
            continue;
        }
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
        if (c == '.' && i + 1U < len && p[i + 1U] == '.') return false;
        seg_len++;
    }
    return seg_len > 0U;
}

static bool allowed_source_kind(const char *k) {
    return k &&
           (strcmp(k, "host-telemetry") == 0 ||
            strcmp(k, "host-audio") == 0 ||
            strcmp(k, "json-file") == 0 ||
            strcmp(k, "local-timer") == 0 ||
            strcmp(k, "remote-synapse-peer") == 0);
}

static bool allowed_widget_kind(const char *k) {
    return k &&
           (strcmp(k, "metric") == 0 ||
            strcmp(k, "timer") == 0 ||
            strcmp(k, "checklist") == 0 ||
            strcmp(k, "note") == 0 ||
            strcmp(k, "audio-slider") == 0 ||
            strcmp(k, "media-controls") == 0 ||
            strcmp(k, "quick-reference") == 0 ||
            strcmp(k, "remote-peer-card") == 0);
}

static bool contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return false;
    size_t nlen = strlen(needle);
    for (const char *h = haystack; *h; ++h) {
        size_t i = 0U;
        while (i < nlen && h[i] &&
               tolower((unsigned char)h[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

static int ensure_dir_0700(const char *dir) {
    char tmp[SYNAPSE_PATH_MAX];
    if (!copy_exact(tmp, sizeof(tmp), dir)) return -1;
    size_t len = strlen(tmp);
    while (len > 1U && tmp[len - 1U] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; ++p) {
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

static int read_reg_file_bounded(const char *path, char **out_buf, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uint64_t)st.st_size > TD_DASH_MAX_FILE_BYTES) {
        close(fd);
        return -1;
    }
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1U);
    if (!buf) {
        close(fd);
        return -1;
    }
    size_t got = 0U;
    while (got < sz) {
        ssize_t r = read(fd, buf + got, sz - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return -1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = '\0';
    *out_buf = buf;
    if (out_len) *out_len = got;
    return 0;
}

static int write_atomic_0600(const char *path, const char *data, size_t len) {
    char tmp[SYNAPSE_PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return -1;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    size_t written = 0U;
    while (written < len) {
        ssize_t w = write(fd, data + written, len - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp);
            return -1;
        }
        written += (size_t)w;
    }
    if (fsync(fd) != 0 || close(fd) != 0 || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int parse_and_validate_profile(json_object *doc,
                                      touch_dashboard_profile *out,
                                      char *err_buf, size_t err_cap) {
    memset(out, 0, sizeof(*out));
    if (!doc || !json_object_is_type(doc, json_type_object)) {
        set_err(err_buf, err_cap, "profile must be a JSON object");
        return -1;
    }

    json_object *o = NULL;
    if (!json_object_object_get_ex(doc, "schema", &o) ||
        !json_object_is_type(o, json_type_string) ||
        strcmp(json_object_get_string(o), TD_DASH_SCHEMA) != 0) {
        set_err(err_buf, err_cap, "invalid or missing schema");
        return -1;
    }

    if (!json_object_object_get_ex(doc, "id", &o) ||
        !json_object_is_type(o, json_type_string) ||
        !valid_slug(json_object_get_string(o)) ||
        !copy_exact(out->id, sizeof(out->id), json_object_get_string(o))) {
        set_err(err_buf, err_cap, "invalid profile id");
        return -1;
    }

    if (!json_object_object_get_ex(doc, "title", &o) ||
        !json_object_is_type(o, json_type_string) ||
        !valid_text(json_object_get_string(o), TD_DASH_TITLE_LEN, false) ||
        !copy_exact(out->title, sizeof(out->title), json_object_get_string(o))) {
        set_err(err_buf, err_cap, "invalid profile title");
        return -1;
    }

    if (!json_object_object_get_ex(doc, "focusPolicy", &o) ||
        !json_object_is_type(o, json_type_string) ||
        strcmp(json_object_get_string(o), "non-activating") != 0) {
        set_err(err_buf, err_cap, "focusPolicy must be non-activating");
        return -1;
    }
    copy_exact(out->focus_policy, sizeof(out->focus_policy), "non-activating");

    /* Optional match rules */
    json_object *match = NULL;
    if (json_object_object_get_ex(doc, "match", &match)) {
        if (!json_object_is_type(match, json_type_object)) {
            set_err(err_buf, err_cap, "match must be an object");
            return -1;
        }
        json_object *procs = NULL;
        if (json_object_object_get_ex(match, "processNames", &procs)) {
            if (!json_object_is_type(procs, json_type_array)) {
                set_err(err_buf, err_cap, "match.processNames must be an array");
                return -1;
            }
            size_t n = json_object_array_length(procs);
            if (n > TD_DASH_MAX_PROCS) {
                set_err(err_buf, err_cap, "too many processNames");
                return -1;
            }
            for (size_t i = 0U; i < n; ++i) {
                json_object *item = json_object_array_get_idx(procs, i);
                if (!item || !json_object_is_type(item, json_type_string) ||
                    !valid_text(json_object_get_string(item), TD_DASH_TITLE_LEN, false)) {
                    set_err(err_buf, err_cap, "invalid process name in match.processNames");
                    return -1;
                }
                copy_exact(out->process_names[out->process_count++],
                           TD_DASH_TITLE_LEN, json_object_get_string(item));
            }
        }
        if (json_object_object_get_ex(match, "windowTitleContains", &o)) {
            if (!json_object_is_type(o, json_type_string) ||
                !valid_text(json_object_get_string(o), TD_DASH_TITLE_LEN, true)) {
                set_err(err_buf, err_cap, "invalid match.windowTitleContains");
                return -1;
            }
            copy_exact(out->window_title_contains, sizeof(out->window_title_contains),
                       json_object_get_string(o));
        }
        if (json_object_object_get_ex(match, "priority", &o)) {
            if (!json_object_is_type(o, json_type_int)) {
                set_err(err_buf, err_cap, "match.priority must be an integer");
                return -1;
            }
            int prio = json_object_get_int(o);
            if (prio < 0 || prio > 100) {
                set_err(err_buf, err_cap, "match.priority out of range 0..100");
                return -1;
            }
            out->priority = (unsigned)prio;
        }
    }

    /* Grid validation */
    json_object *grid = NULL;
    json_object *cols_o = NULL, *rows_o = NULL;
    if (!json_object_object_get_ex(doc, "grid", &grid) ||
        !json_object_is_type(grid, json_type_object) ||
        !json_object_object_get_ex(grid, "columns", &cols_o) ||
        !json_object_is_type(cols_o, json_type_int) ||
        !json_object_object_get_ex(grid, "rows", &rows_o) ||
        !json_object_is_type(rows_o, json_type_int)) {
        set_err(err_buf, err_cap, "invalid or missing grid definition");
        return -1;
    }
    int cols = json_object_get_int(cols_o);
    int rows = json_object_get_int(rows_o);
    if (cols < 1 || cols > 12 || rows < 1 || rows > 8) {
        set_err(err_buf, err_cap, "grid dimensions out of bounds (1..12 x 1..8)");
        return -1;
    }
    out->grid_cols = (unsigned)cols;
    out->grid_rows = (unsigned)rows;

    /* Optional dataSources (strict anti-cheat-safe whitelist) */
    json_object *sources = NULL;
    if (json_object_object_get_ex(doc, "dataSources", &sources)) {
        if (!json_object_is_type(sources, json_type_array)) {
            set_err(err_buf, err_cap, "dataSources must be an array");
            return -1;
        }
        size_t n = json_object_array_length(sources);
        if (n > TD_DASH_MAX_SOURCES) {
            set_err(err_buf, err_cap, "too many dataSources");
            return -1;
        }
        for (size_t i = 0U; i < n; ++i) {
            json_object *s = json_object_array_get_idx(sources, i);
            if (!s || !json_object_is_type(s, json_type_object)) {
                set_err(err_buf, err_cap, "dataSource entry must be an object");
                return -1;
            }
            json_object *sid = NULL, *skind = NULL;
            if (!json_object_object_get_ex(s, "id", &sid) ||
                !json_object_is_type(sid, json_type_string) ||
                !valid_slug(json_object_get_string(sid))) {
                set_err(err_buf, err_cap, "invalid dataSource id");
                return -1;
            }
            if (!json_object_object_get_ex(s, "kind", &skind) ||
                !json_object_is_type(skind, json_type_string) ||
                !allowed_source_kind(json_object_get_string(skind))) {
                set_err(err_buf, err_cap, "forbidden or unknown dataSource kind");
                return -1;
            }
            const char *sid_str = json_object_get_string(sid);
            const char *skind_str = json_object_get_string(skind);
            for (size_t k = 0U; k < out->source_count; ++k) {
                if (strcmp(out->sources[k].id, sid_str) == 0) {
                    set_err(err_buf, err_cap, "duplicate dataSource id");
                    return -1;
                }
            }
            touch_dashboard_source *dst = &out->sources[out->source_count++];
            copy_exact(dst->id, sizeof(dst->id), sid_str);
            copy_exact(dst->kind, sizeof(dst->kind), skind_str);
            dst->refresh_ms = 1000U;

            json_object *rp = NULL;
            if (strcmp(skind_str, "json-file") == 0) {
                if (!json_object_object_get_ex(s, "relativePath", &rp) ||
                    !json_object_is_type(rp, json_type_string) ||
                    !valid_rel_path(json_object_get_string(rp))) {
                    set_err(err_buf, err_cap, "json-file dataSource requires safe relativePath");
                    return -1;
                }
                copy_exact(dst->relative_path, sizeof(dst->relative_path),
                           json_object_get_string(rp));
            } else if (json_object_object_get_ex(s, "relativePath", &rp)) {
                set_err(err_buf, err_cap, "relativePath only allowed for json-file source");
                return -1;
            }

            json_object *rm = NULL;
            if (json_object_object_get_ex(s, "refreshMs", &rm)) {
                if (!json_object_is_type(rm, json_type_int)) {
                    set_err(err_buf, err_cap, "refreshMs must be an integer");
                    return -1;
                }
                int v = json_object_get_int(rm);
                if (v < 250 || v > 60000) {
                    set_err(err_buf, err_cap, "refreshMs out of range 250..60000");
                    return -1;
                }
                dst->refresh_ms = (unsigned)v;
            }
        }
    }

    /* Widgets validation */
    json_object *widgets = NULL;
    if (!json_object_object_get_ex(doc, "widgets", &widgets) ||
        !json_object_is_type(widgets, json_type_array)) {
        set_err(err_buf, err_cap, "widgets array is required");
        return -1;
    }
    size_t wcount = json_object_array_length(widgets);
    if (wcount == 0U || wcount > TD_DASH_MAX_WIDGETS) {
        set_err(err_buf, err_cap, "widgets count must be 1..32");
        return -1;
    }
    for (size_t i = 0U; i < wcount; ++i) {
        json_object *w = json_object_array_get_idx(widgets, i);
        if (!w || !json_object_is_type(w, json_type_object)) {
            set_err(err_buf, err_cap, "widget entry must be an object");
            return -1;
        }
        json_object *wid = NULL, *wkind = NULL, *wtitle = NULL;
        json_object *col_o = NULL, *row_o = NULL, *cs_o = NULL, *rs_o = NULL;
        if (!json_object_object_get_ex(w, "id", &wid) || !json_object_is_type(wid, json_type_string) ||
            !valid_slug(json_object_get_string(wid)) ||
            !json_object_object_get_ex(w, "kind", &wkind) || !json_object_is_type(wkind, json_type_string) ||
            !allowed_widget_kind(json_object_get_string(wkind)) ||
            !json_object_object_get_ex(w, "title", &wtitle) || !json_object_is_type(wtitle, json_type_string) ||
            !valid_text(json_object_get_string(wtitle), TD_DASH_TITLE_LEN, false) ||
            !json_object_object_get_ex(w, "col", &col_o) || !json_object_is_type(col_o, json_type_int) ||
            !json_object_object_get_ex(w, "row", &row_o) || !json_object_is_type(row_o, json_type_int) ||
            !json_object_object_get_ex(w, "colSpan", &cs_o) || !json_object_is_type(cs_o, json_type_int) ||
            !json_object_object_get_ex(w, "rowSpan", &rs_o) || !json_object_is_type(rs_o, json_type_int)) {
            set_err(err_buf, err_cap, "invalid widget fields or unsupported widget kind");
            return -1;
        }
        const char *wid_str = json_object_get_string(wid);
        for (size_t k = 0U; k < out->widget_count; ++k) {
            if (strcmp(out->widgets[k].id, wid_str) == 0) {
                set_err(err_buf, err_cap, "duplicate widget id");
                return -1;
            }
        }
        int col = json_object_get_int(col_o);
        int row = json_object_get_int(row_o);
        int cs = json_object_get_int(cs_o);
        int rs = json_object_get_int(rs_o);
        if (col < 0 || row < 0 || cs < 1 || rs < 1 ||
            (unsigned)(col + cs) > out->grid_cols ||
            (unsigned)(row + rs) > out->grid_rows) {
            set_err(err_buf, err_cap, "widget exceeds dashboard grid bounds");
            return -1;
        }

        touch_dashboard_widget *dst = &out->widgets[out->widget_count++];
        copy_exact(dst->id, sizeof(dst->id), wid_str);
        copy_exact(dst->kind, sizeof(dst->kind), json_object_get_string(wkind));
        copy_exact(dst->title, sizeof(dst->title), json_object_get_string(wtitle));
        dst->col = (unsigned)col;
        dst->row = (unsigned)row;
        dst->col_span = (unsigned)cs;
        dst->row_span = (unsigned)rs;

        json_object *src_o = NULL;
        if (json_object_object_get_ex(w, "sourceId", &src_o)) {
            if (!json_object_is_type(src_o, json_type_string) ||
                !valid_slug(json_object_get_string(src_o))) {
                set_err(err_buf, err_cap, "invalid widget sourceId");
                return -1;
            }
            const char *ref = json_object_get_string(src_o);
            bool found = false;
            for (size_t s = 0U; s < out->source_count; ++s) {
                if (strcmp(out->sources[s].id, ref) == 0) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                set_err(err_buf, err_cap, "widget sourceId references undeclared dataSource");
                return -1;
            }
            copy_exact(dst->source_id, sizeof(dst->source_id), ref);
        }

        json_object *items_o = NULL;
        if (json_object_object_get_ex(w, "items", &items_o)) {
            if (!json_object_is_type(items_o, json_type_array)) {
                set_err(err_buf, err_cap, "widget items must be an array");
                return -1;
            }
            size_t ic = json_object_array_length(items_o);
            if (ic > 16U) {
                set_err(err_buf, err_cap, "widget items exceeds max 16");
                return -1;
            }
            for (size_t k = 0U; k < ic; ++k) {
                json_object *it = json_object_array_get_idx(items_o, k);
                if (!it || !json_object_is_type(it, json_type_string) ||
                    !valid_text(json_object_get_string(it), 129U, false)) {
                    set_err(err_buf, err_cap, "invalid widget item string");
                    return -1;
                }
            }
            dst->item_count = ic;
        }
    }

    set_err(err_buf, err_cap, "");
    return 0;
}

int continuity_touch_dashboard_load_file(const char *path,
                                         touch_dashboard_profile *out,
                                         char *err_buf, size_t err_cap) {
    if (!path || !out) {
        set_err(err_buf, err_cap, "invalid arguments");
        return -1;
    }
    char *raw = NULL;
    size_t len = 0U;
    if (read_reg_file_bounded(path, &raw, &len) != 0) {
        set_err(err_buf, err_cap, "cannot read regular profile file");
        return -1;
    }
    struct json_tokener *tok = json_tokener_new();
    json_object *doc = tok ? json_tokener_parse_ex(tok, raw, (int)len) : NULL;
    enum json_tokener_error jerr = tok ? json_tokener_get_error(tok) : json_tokener_error_parse_null;
    if (tok) json_tokener_free(tok);
    free(raw);

    if (!doc || jerr != json_tokener_success) {
        if (doc) json_object_put(doc);
        set_err(err_buf, err_cap, "malformed JSON");
        return -1;
    }
    int rc = parse_and_validate_profile(doc, out, err_buf, err_cap);
    json_object_put(doc);
    return rc;
}

static int dash_dir_path(const char *state_dir, char *out, size_t cap) {
    int n = snprintf(out, cap, "%s/dashboards", state_dir);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

int continuity_touch_dashboard_install(const char *state_dir,
                                       const char *src_path,
                                       touch_dashboard_profile *out,
                                       char *err_buf, size_t err_cap) {
    if (!state_dir || !src_path || !out) return -1;
    if (continuity_touch_dashboard_load_file(src_path, out, err_buf, err_cap) != 0) return -1;

    char *raw = NULL;
    size_t len = 0U;
    if (read_reg_file_bounded(src_path, &raw, &len) != 0) {
        set_err(err_buf, err_cap, "re-read failed");
        return -1;
    }
    char ddir[SYNAPSE_PATH_MAX], dst[SYNAPSE_PATH_MAX];
    if (dash_dir_path(state_dir, ddir, sizeof(ddir)) != 0 || ensure_dir_0700(ddir) != 0) {
        free(raw);
        set_err(err_buf, err_cap, "cannot create dashboards directory");
        return -1;
    }
    int n = snprintf(dst, sizeof(dst), "%s/%s.json", ddir, out->id);
    if (n <= 0 || (size_t)n >= sizeof(dst) || write_atomic_0600(dst, raw, len) != 0) {
        free(raw);
        set_err(err_buf, err_cap, "cannot write dashboard profile");
        return -1;
    }
    free(raw);
    return 0;
}

int continuity_touch_dashboard_remove(const char *state_dir, const char *profile_id) {
    if (!state_dir || !valid_slug(profile_id)) return -1;
    char path[SYNAPSE_PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/dashboards/%s.json", state_dir, profile_id);
    if (n <= 0 || (size_t)n >= sizeof(path)) return -1;
    return unlink(path) == 0 ? 0 : -1;
}

static void load_active_pin(const char *ddir, bool *manual_pin, char *pinned_id, size_t cap) {
    *manual_pin = false;
    pinned_id[0] = '\0';
    char path[SYNAPSE_PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/active.json", ddir);
    if (n <= 0 || (size_t)n >= sizeof(path)) return;

    char *raw = NULL;
    size_t len = 0U;
    if (read_reg_file_bounded(path, &raw, &len) != 0) return;

    struct json_tokener *tok = json_tokener_new();
    json_object *doc = tok ? json_tokener_parse_ex(tok, raw, (int)len) : NULL;
    if (tok) json_tokener_free(tok);
    free(raw);
    if (!doc || !json_object_is_type(doc, json_type_object)) {
        if (doc) json_object_put(doc);
        return;
    }
    json_object *mp = NULL, *pid = NULL;
    if (json_object_object_get_ex(doc, "manualPin", &mp) && json_object_is_type(mp, json_type_boolean) &&
        json_object_get_boolean(mp) &&
        json_object_object_get_ex(doc, "profileId", &pid) && json_object_is_type(pid, json_type_string) &&
        valid_slug(json_object_get_string(pid))) {
        *manual_pin = true;
        copy_exact(pinned_id, cap, json_object_get_string(pid));
    }
    json_object_put(doc);
}

static int cmp_profiles(const void *a, const void *b) {
    const touch_dashboard_profile *pa = (const touch_dashboard_profile *)a;
    const touch_dashboard_profile *pb = (const touch_dashboard_profile *)b;
    if (pa->priority != pb->priority) return (pa->priority > pb->priority) ? -1 : 1;
    return strcmp(pa->id, pb->id);
}

int continuity_touch_dashboard_list(const char *state_dir, touch_dashboard_catalog *out) {
    if (!state_dir || !out) return -1;
    memset(out, 0, sizeof(*out));
    char ddir[SYNAPSE_PATH_MAX];
    if (dash_dir_path(state_dir, ddir, sizeof(ddir)) != 0) return -1;

    load_active_pin(ddir, &out->manual_pin, out->pinned_id, sizeof(out->pinned_id));

    DIR *dir = opendir(ddir);
    if (!dir) return (errno == ENOENT) ? 0 : -1;

    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL && out->count < TD_DASH_MAX_PROFILES) {
        size_t nlen = strlen(ent->d_name);
        if (nlen <= 5U || strcmp(ent->d_name + nlen - 5U, ".json") != 0) continue;
        if (strcmp(ent->d_name, "active.json") == 0) continue;

        char fpath[SYNAPSE_PATH_MAX];
        int n = snprintf(fpath, sizeof(fpath), "%s/%s", ddir, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(fpath)) continue;

        touch_dashboard_profile p;
        char err[64];
        if (continuity_touch_dashboard_load_file(fpath, &p, err, sizeof(err)) == 0) {
            out->items[out->count++] = p;
        }
    }
    closedir(dir);
    if (out->count > 1U) {
        qsort(out->items, out->count, sizeof(out->items[0]), cmp_profiles);
    }
    return 0;
}

int continuity_touch_dashboard_set_active(const char *state_dir, const char *profile_id) {
    if (!state_dir) return -1;
    char ddir[SYNAPSE_PATH_MAX], active_path[SYNAPSE_PATH_MAX];
    if (dash_dir_path(state_dir, ddir, sizeof(ddir)) != 0 || ensure_dir_0700(ddir) != 0) return -1;
    int n = snprintf(active_path, sizeof(active_path), "%s/active.json", ddir);
    if (n <= 0 || (size_t)n >= sizeof(active_path)) return -1;

    bool pin = (profile_id && *profile_id);
    if (pin) {
        if (!valid_slug(profile_id)) return -1;
        touch_dashboard_catalog cat;
        if (continuity_touch_dashboard_list(state_dir, &cat) != 0) return -1;
        bool exists = false;
        for (size_t i = 0U; i < cat.count; ++i) {
            if (strcmp(cat.items[i].id, profile_id) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists) return -1;
    }

    json_object *doc = json_object_new_object();
    json_object_object_add(doc, "schema", json_object_new_string(TD_ACTIVE_SCHEMA));
    json_object_object_add(doc, "manualPin", json_object_new_boolean(pin));
    json_object_object_add(doc, "profileId", json_object_new_string(pin ? profile_id : ""));
    const char *txt = json_object_to_json_string_ext(
        doc, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_NOSLASHESCAPE);
    int rc = txt ? write_atomic_0600(active_path, txt, strlen(txt)) : -1;
    json_object_put(doc);
    return rc;
}

int continuity_touch_dashboard_resolve(const char *state_dir,
                                       const char *process_name,
                                       const char *window_title,
                                       touch_dashboard_profile *out,
                                       bool *matched_out,
                                       char *reason_out, size_t reason_cap) {
    if (!state_dir || !out || !matched_out) return -1;
    memset(out, 0, sizeof(*out));
    *matched_out = false;

    touch_dashboard_catalog cat;
    if (continuity_touch_dashboard_list(state_dir, &cat) != 0) return -1;

    if (cat.manual_pin) {
        for (size_t i = 0U; i < cat.count; ++i) {
            if (strcmp(cat.items[i].id, cat.pinned_id) == 0) {
                *out = cat.items[i];
                *matched_out = true;
                set_err(reason_out, reason_cap, "manual-pin");
                return 0;
            }
        }
    }

    /* Profiles are already sorted by descending priority, then id */
    for (size_t i = 0U; i < cat.count; ++i) {
        const touch_dashboard_profile *p = &cat.items[i];
        bool proc_match = false;
        if (process_name && *process_name) {
            for (size_t k = 0U; k < p->process_count; ++k) {
                if (strcasecmp(p->process_names[k], process_name) == 0) {
                    proc_match = true;
                    break;
                }
            }
        }
        bool title_match = (window_title && *window_title &&
                            p->window_title_contains[0] != '\0' &&
                            contains_ci(window_title, p->window_title_contains));
        if (proc_match || title_match) {
            *out = *p;
            *matched_out = true;
            set_err(reason_out, reason_cap, proc_match ? "process-match" : "window-title-match");
            return 0;
        }
    }

    for (size_t i = 0U; i < cat.count; ++i) {
        if (strcmp(cat.items[i].id, "default") == 0) {
            *out = cat.items[i];
            *matched_out = true;
            set_err(reason_out, reason_cap, "default-fallback");
            return 0;
        }
    }

    set_err(reason_out, reason_cap, "no-matching-profile");
    return 0;
}

/* Open relative path component-by-component with O_NOFOLLOW so neither intermediate
 * directories nor the leaf file can escape feed_root via symlinks. */
static int open_rel_nofollow(const char *root_dir, const char *rel_path) {
    if (!root_dir || !valid_rel_path(rel_path)) return -1;
    int dirfd = open(root_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd < 0) return -1;

    char copy[TD_DASH_PATH_LEN];
    if (!copy_exact(copy, sizeof(copy), rel_path)) {
        close(dirfd);
        return -1;
    }

    char *p = copy;
    while (p && *p) {
        char *slash = strchr(p, '/');
        if (slash) {
            *slash = '\0';
            int next = openat(dirfd, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            close(dirfd);
            if (next < 0) return -1;
            dirfd = next;
            p = slash + 1;
        } else {
            int fd = openat(dirfd, p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
            close(dirfd);
            return fd;
        }
    }
    close(dirfd);
    return -1;
}

int continuity_touch_dashboard_read_feed(const char *state_dir,
                                         const char *profile_id,
                                         const char *source_id,
                                         const char *feed_root,
                                         char **json_out) {
    if (!state_dir || !valid_slug(profile_id) || !valid_slug(source_id) ||
        !feed_root || !json_out)
        return -1;
    *json_out = NULL;

    char ppath[SYNAPSE_PATH_MAX];
    int n = snprintf(ppath, sizeof(ppath), "%s/dashboards/%s.json", state_dir, profile_id);
    if (n <= 0 || (size_t)n >= sizeof(ppath)) return -1;

    touch_dashboard_profile prof;
    char err[64];
    if (continuity_touch_dashboard_load_file(ppath, &prof, err, sizeof(err)) != 0) return -1;

    const touch_dashboard_source *src = NULL;
    for (size_t i = 0U; i < prof.source_count; ++i) {
        if (strcmp(prof.sources[i].id, source_id) == 0) {
            src = &prof.sources[i];
            break;
        }
    }
    if (!src || strcmp(src->kind, "json-file") != 0) return -1;

    int fd = open_rel_nofollow(feed_root, src->relative_path);
    if (fd < 0) return -1;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uint64_t)st.st_size > TD_DASH_MAX_FILE_BYTES) {
        close(fd);
        return -1;
    }
    size_t sz = (size_t)st.st_size;
    char *raw = malloc(sz + 1U);
    if (!raw) {
        close(fd);
        return -1;
    }
    size_t got = 0U;
    while (got < sz) {
        ssize_t r = read(fd, raw + got, sz - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(raw);
            close(fd);
            return -1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    raw[got] = '\0';

    struct json_tokener *tok = json_tokener_new();
    json_object *parsed = tok ? json_tokener_parse_ex(tok, raw, (int)got) : NULL;
    enum json_tokener_error jerr = tok ? json_tokener_get_error(tok) : json_tokener_error_parse_null;
    if (tok) json_tokener_free(tok);
    free(raw);

    if (!parsed || jerr != json_tokener_success) {
        if (parsed) json_object_put(parsed);
        return -1;
    }

    json_object *env = json_object_new_object();
    json_object_object_add(env, "schema", json_object_new_string("synapse.continuity.touch-dashboard-feed/v1"));
    json_object_object_add(env, "profileId", json_object_new_string(profile_id));
    json_object_object_add(env, "sourceId", json_object_new_string(source_id));
    json_object_object_add(env, "relativePath", json_object_new_string(src->relative_path));
    json_object_object_add(env, "data", parsed); /* ownership transferred */

    const char *txt = json_object_to_json_string_ext(
        env, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (txt) {
        *json_out = strdup(txt);
    }
    json_object_put(env);
    return (*json_out != NULL) ? 0 : -1;
}

static json_object *profile_summary_json(const touch_dashboard_profile *p) {
    json_object *obj = json_object_new_object();
    json_object_object_add(obj, "schema", json_object_new_string(TD_DASH_SCHEMA));
    json_object_object_add(obj, "id", json_object_new_string(p->id));
    json_object_object_add(obj, "title", json_object_new_string(p->title));
    json_object_object_add(obj, "focusPolicy", json_object_new_string(p->focus_policy));
    json_object_object_add(obj, "priority", json_object_new_int((int)p->priority));
    json_object_object_add(obj, "gridColumns", json_object_new_int((int)p->grid_cols));
    json_object_object_add(obj, "gridRows", json_object_new_int((int)p->grid_rows));
    json_object_object_add(obj, "sourceCount", json_object_new_int((int)p->source_count));
    json_object_object_add(obj, "widgetCount", json_object_new_int((int)p->widget_count));
    return obj;
}

void continuity_touch_dashboard_print_profile(const touch_dashboard_profile *p, bool json_fmt) {
    if (!p) return;
    if (!json_fmt) {
        printf("dashboard: %s \"%s\" focus=%s grid=%ux%u prio=%u sources=%zu widgets=%zu\n",
               p->id, p->title, p->focus_policy, p->grid_cols, p->grid_rows,
               p->priority, p->source_count, p->widget_count);
        return;
    }
    json_object *obj = profile_summary_json(p);
    const char *txt = json_object_to_json_string_ext(
        obj, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (txt) printf("%s\n", txt);
    json_object_put(obj);
}

void continuity_touch_dashboard_print_catalog(const touch_dashboard_catalog *cat, bool json_fmt) {
    if (!cat) return;
    if (!json_fmt) {
        printf("dashboards: %zu (manual_pin=%s%s%s)\n",
               cat->count,
               cat->manual_pin ? "true:" : "false",
               cat->manual_pin ? cat->pinned_id : "",
               "");
        for (size_t i = 0U; i < cat->count; ++i) {
            printf("  - %s (prio=%u, %ux%u, widgets=%zu): %s\n",
                   cat->items[i].id, cat->items[i].priority,
                   cat->items[i].grid_cols, cat->items[i].grid_rows,
                   cat->items[i].widget_count, cat->items[i].title);
        }
        return;
    }
    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string("synapse.continuity.touch-dashboard-catalog/v1"));
    json_object_object_add(root, "manualPin", json_object_new_boolean(cat->manual_pin));
    json_object_object_add(root, "pinnedId", json_object_new_string(cat->pinned_id));
    json_object *arr = json_object_new_array();
    for (size_t i = 0U; i < cat->count; ++i) {
        json_object_array_add(arr, profile_summary_json(&cat->items[i]));
    }
    json_object_object_add(root, "profiles", arr);
    const char *txt = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (txt) printf("%s\n", txt);
    json_object_put(root);
}
