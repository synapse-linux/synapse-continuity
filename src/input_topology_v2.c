// SPDX-License-Identifier: MIT
// M08: Portable C17 2D Universal Keyboard & Pointer Topology implementation.
#include "input_topology_v2.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define topo_mkdir(p) _mkdir(p)
#define topo_chmod(p, m) ((void)0)
#else
#include <unistd.h>
#define topo_mkdir(p) mkdir((p), 0700)
#define topo_chmod(p, m) chmod((p), (m))
#endif

static void set_reason(char *out, size_t cap, const char *msg) {
    if (out && cap > 0U) {
        snprintf(out, cap, "%s", msg ? msg : "error");
    }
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
            topo_mkdir(tmp);
            tmp[i] = sep;
        }
    }
    topo_mkdir(tmp);
}

static void topo_path(const char *state_dir, char out[1024]) {
    snprintf(out, 1024U, "%s/input-topology-v2.json", state_dir);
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

static bool extract_json_str(const char *seg, const char *key, char *out, size_t cap) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(seg, pat);
    if (!p) return false;
    p += strlen(pat);
    size_t i = 0U;
    while (*p && *p != '"' && i + 1U < cap) {
        if (*p == '\\' && p[1]) {
            ++p;
            out[i++] = *p++;
        } else {
            out[i++] = *p++;
        }
    }
    out[i] = '\0';
    return true;
}

static bool extract_json_i32(const char *seg, const char *key, int32_t *out) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(seg, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ') ++p;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return false;
    *out = (int32_t)v;
    return true;
}

static bool extract_json_u64(const char *seg, const char *key, uint64_t *out) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(seg, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ') ++p;
    char *end = NULL;
    unsigned long long v = strtoull(p, &end, 10);
    if (end == p) return false;
    *out = (uint64_t)v;
    return true;
}

static bool extract_json_double(const char *seg, const char *key, double *out) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(seg, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ') ++p;
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p) return false;
    *out = v;
    return true;
}

static bool peer_id_valid(const char *s) {
    if (!s || !s[0]) return false;
    size_t n = strlen(s);
    if (n > 63U) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && c != '-' && c != '_' && c != '.') return false;
    }
    return true;
}

static bool layout_valid(const char *s) {
    if (!s || !s[0]) return false;
    size_t n = strlen(s);
    if (n > 31U) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && c != '-' && c != '_') return false;
    }
    return true;
}

static bool drag_path_valid(const char *p) {
    if (!p || !p[0]) return false;
    bool abs_ok = (p[0] == '/');
#ifdef _WIN32
    if (strlen(p) >= 3U && isalpha((unsigned char)p[0]) && p[1] == ':' &&
        (p[2] == '\\' || p[2] == '/')) {
        abs_ok = true;
    }
#else
    if (strlen(p) >= 3U && isalpha((unsigned char)p[0]) && p[1] == ':' &&
        (p[2] == '\\' || p[2] == '/')) {
        abs_ok = true;
    }
#endif
    if (!abs_ok) return false;
    for (const unsigned char *c = (const unsigned char *)p; *c; ++c) {
        if (*c < 0x20U || *c == 0x7FU) return false;
    }
    return strlen(p) <= 1023U;
}

static bool rects_overlap(int32_t ax, int32_t ay, int32_t aw, int32_t ah,
                          int32_t bx, int32_t by, int32_t bw, int32_t bh) {
    if (ax + aw <= bx || bx + bw <= ax) return false;
    if (ay + ah <= by || by + bh <= ay) return false;
    return true;
}

static void init_default_topology(synapse_input_topology *topo) {
    memset(topo, 0, sizeof(*topo));
    snprintf(topo->emergency_hotkey, sizeof(topo->emergency_hotkey), "%s",
             SYNAPSE_INPUT_TOPO_DEFAULT_HOTKEY);
    topo->device_count = 1U;
    synapse_topo_device *local = &topo->devices[0];
    snprintf(local->peer_id, sizeof(local->peer_id), "local");
    snprintf(local->label, sizeof(local->label), "This PC");
    snprintf(local->keyboard_layout, sizeof(local->keyboard_layout), "us");
    local->x = 0;
    local->y = 0;
    local->width = 1920;
    local->height = 1080;
    local->dpi_scale = 1.0;
    local->is_local = true;
}

const char *synapse_topo_edge_name(synapse_topo_edge edge) {
    switch (edge) {
    case SYNAPSE_TOPO_EDGE_LEFT: return "left";
    case SYNAPSE_TOPO_EDGE_RIGHT: return "right";
    case SYNAPSE_TOPO_EDGE_TOP: return "top";
    case SYNAPSE_TOPO_EDGE_BOTTOM: return "bottom";
    default: return "right";
    }
}

bool synapse_topo_edge_parse(const char *s, synapse_topo_edge *out) {
    if (!s || !out) return false;
    if (strcmp(s, "left") == 0) { *out = SYNAPSE_TOPO_EDGE_LEFT; return true; }
    if (strcmp(s, "right") == 0) { *out = SYNAPSE_TOPO_EDGE_RIGHT; return true; }
    if (strcmp(s, "top") == 0) { *out = SYNAPSE_TOPO_EDGE_TOP; return true; }
    if (strcmp(s, "bottom") == 0) { *out = SYNAPSE_TOPO_EDGE_BOTTOM; return true; }
    return false;
}

static char *read_entire_file(const char *path, size_t *len_out) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || sz > 262144L) { fclose(fp); return NULL; }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1U);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = (sz > 0L) ? fread(buf, 1U, (size_t)sz, fp) : 0U;
    fclose(fp);
    buf[got] = '\0';
    if (len_out) *len_out = got;
    return buf;
}

int synapse_input_topo_load(const char *state_dir, synapse_input_topology *out_topo) {
    if (!out_topo) return -1;
    init_default_topology(out_topo);
    if (!state_dir || !state_dir[0]) return 0;

    char path[1024];
    topo_path(state_dir, path);
    char *raw = read_entire_file(path, NULL);
    if (!raw) return 0;

    char hk[64] = "";
    if (extract_json_str(raw, "emergencyHotkey", hk, sizeof(hk)) && hk[0]) {
        snprintf(out_topo->emergency_hotkey, sizeof(out_topo->emergency_hotkey), "%s", hk);
    }
    extract_json_u64(raw, "updatedAt", &out_topo->updated_at);

    const char *p = strstr(raw, "\"devices\":[");
    if (p) {
        p += 11;
        size_t count = 0U;
        while (*p && *p != ']' && count < SYNAPSE_INPUT_TOPO_MAX_DEVICES) {
            const char *obj = strchr(p, '{');
            if (!obj) break;
            const char *end = strchr(obj, '}');
            if (!end) break;
            size_t olen = (size_t)(end - obj + 1);
            char seg[1024];
            if (olen >= sizeof(seg)) olen = sizeof(seg) - 1U;
            memcpy(seg, obj, olen);
            seg[olen] = '\0';

            synapse_topo_device d;
            memset(&d, 0, sizeof(d));
            d.width = 1920;
            d.height = 1080;
            d.dpi_scale = 1.0;
            snprintf(d.keyboard_layout, sizeof(d.keyboard_layout), "us");
            extract_json_str(seg, "peerId", d.peer_id, sizeof(d.peer_id));
            extract_json_str(seg, "label", d.label, sizeof(d.label));
            extract_json_str(seg, "keyboardLayout", d.keyboard_layout, sizeof(d.keyboard_layout));
            extract_json_i32(seg, "x", &d.x);
            extract_json_i32(seg, "y", &d.y);
            extract_json_i32(seg, "width", &d.width);
            extract_json_i32(seg, "height", &d.height);
            extract_json_double(seg, "dpiScale", &d.dpi_scale);
            d.is_local = (strstr(seg, "\"isLocal\":true") != NULL);
            if (d.peer_id[0]) {
                out_topo->devices[count++] = d;
            }
            p = end + 1;
        }
        if (count > 0U) out_topo->device_count = count;
    }

    free(raw);
    return 0;
}

int synapse_input_topo_save(const char *state_dir, const synapse_input_topology *topo) {
    if (!state_dir || !state_dir[0] || !topo) return -1;
    mkdir_p_0700(state_dir);
    char path[1024], tmp[1088];
    topo_path(state_dir, path);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    FILE *fp = fopen(tmp, "wb");
    if (!fp) return -1;
    int rc = synapse_input_topo_write_json(fp, topo);
    int fer = ferror(fp);
    if (fclose(fp) != 0 || rc != 0 || fer) {
        remove(tmp);
        return -1;
    }
    topo_chmod(tmp, 0600);
    remove(path);
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    topo_chmod(path, 0600);
    return 0;
}

static bool validate_device(const synapse_topo_device *dev, char *reason_out, size_t reason_cap) {
    if (!dev || !peer_id_valid(dev->peer_id)) {
        set_reason(reason_out, reason_cap, "invalid-peer-id");
        return false;
    }
    if (dev->x < -32768 || dev->x > 32768 || dev->y < -32768 || dev->y > 32768) {
        set_reason(reason_out, reason_cap, "invalid-coordinates");
        return false;
    }
    if (dev->width < 320 || dev->width > 16384 || dev->height < 320 || dev->height > 16384) {
        set_reason(reason_out, reason_cap, "invalid-dimensions");
        return false;
    }
    if (!(dev->dpi_scale >= 0.5 && dev->dpi_scale <= 4.0)) {
        set_reason(reason_out, reason_cap, "invalid-dpi-scale");
        return false;
    }
    if (dev->keyboard_layout[0] && !layout_valid(dev->keyboard_layout)) {
        set_reason(reason_out, reason_cap, "invalid-keyboard-layout");
        return false;
    }
    return true;
}

int synapse_input_topo_set_device(const char *state_dir,
                                  const synapse_topo_device *dev,
                                  uint64_t now_epoch,
                                  char *reason_out,
                                  size_t reason_cap) {
    if (!validate_device(dev, reason_out, reason_cap)) return -1;

    synapse_input_topology topo;
    synapse_input_topo_load(state_dir, &topo);

    size_t idx = topo.device_count;
    for (size_t i = 0; i < topo.device_count; ++i) {
        if (strcmp(topo.devices[i].peer_id, dev->peer_id) == 0) {
            idx = i;
            break;
        }
    }
    for (size_t i = 0; i < topo.device_count; ++i) {
        if (i == idx) continue;
        const synapse_topo_device *other = &topo.devices[i];
        if (rects_overlap(dev->x, dev->y, dev->width, dev->height,
                          other->x, other->y, other->width, other->height)) {
            set_reason(reason_out, reason_cap, "geometry-overlap");
            return -1;
        }
    }
    if (idx == topo.device_count) {
        if (topo.device_count >= SYNAPSE_INPUT_TOPO_MAX_DEVICES) {
            set_reason(reason_out, reason_cap, "topology-full");
            return -1;
        }
        ++topo.device_count;
    }
    synapse_topo_device copy = *dev;
    if (!copy.label[0]) snprintf(copy.label, sizeof(copy.label), "%s", copy.peer_id);
    if (!copy.keyboard_layout[0]) snprintf(copy.keyboard_layout, sizeof(copy.keyboard_layout), "us");
    topo.devices[idx] = copy;
    topo.updated_at = now_epoch;

    if (synapse_input_topo_save(state_dir, &topo) != 0) {
        set_reason(reason_out, reason_cap, "save-failed");
        return -1;
    }
    set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int synapse_input_topo_place_relative(const char *state_dir,
                                      const char *peer_id,
                                      const char *label,
                                      synapse_topo_edge edge,
                                      int32_t width,
                                      int32_t height,
                                      double dpi_scale,
                                      const char *layout,
                                      uint64_t now_epoch,
                                      char *reason_out,
                                      size_t reason_cap) {
    if (!peer_id_valid(peer_id) || strcmp(peer_id, "local") == 0) {
        set_reason(reason_out, reason_cap, "invalid-peer-id");
        return -1;
    }
    synapse_input_topology topo;
    synapse_input_topo_load(state_dir, &topo);
    const synapse_topo_device *local = &topo.devices[0];
    for (size_t i = 0; i < topo.device_count; ++i) {
        if (topo.devices[i].is_local) { local = &topo.devices[i]; break; }
    }

    synapse_topo_device dev;
    memset(&dev, 0, sizeof(dev));
    snprintf(dev.peer_id, sizeof(dev.peer_id), "%s", peer_id);
    snprintf(dev.label, sizeof(dev.label), "%s", (label && label[0]) ? label : peer_id);
    snprintf(dev.keyboard_layout, sizeof(dev.keyboard_layout), "%s", (layout && layout[0]) ? layout : "us");
    dev.width = (width > 0) ? width : 1920;
    dev.height = (height > 0) ? height : 1080;
    dev.dpi_scale = (dpi_scale > 0.0) ? dpi_scale : 1.0;
    dev.is_local = false;

    switch (edge) {
    case SYNAPSE_TOPO_EDGE_LEFT:
        dev.x = local->x - dev.width;
        dev.y = local->y + (local->height - dev.height) / 2;
        break;
    case SYNAPSE_TOPO_EDGE_RIGHT:
        dev.x = local->x + local->width;
        dev.y = local->y + (local->height - dev.height) / 2;
        break;
    case SYNAPSE_TOPO_EDGE_TOP:
        dev.x = local->x + (local->width - dev.width) / 2;
        dev.y = local->y - dev.height;
        break;
    case SYNAPSE_TOPO_EDGE_BOTTOM:
        dev.x = local->x + (local->width - dev.width) / 2;
        dev.y = local->y + local->height;
        break;
    default:
        set_reason(reason_out, reason_cap, "invalid-edge");
        return -1;
    }

    return synapse_input_topo_set_device(state_dir, &dev, now_epoch, reason_out, reason_cap);
}

int synapse_input_topo_remove_device(const char *state_dir, const char *peer_id) {
    if (!peer_id || !peer_id[0] || strcmp(peer_id, "local") == 0) return -1;
    synapse_input_topology topo;
    synapse_input_topo_load(state_dir, &topo);
    for (size_t i = 0; i < topo.device_count; ++i) {
        if (strcmp(topo.devices[i].peer_id, peer_id) == 0) {
            if (topo.devices[i].is_local) return -1;
            for (size_t j = i + 1U; j < topo.device_count; ++j) {
                topo.devices[j - 1U] = topo.devices[j];
            }
            --topo.device_count;
            return synapse_input_topo_save(state_dir, &topo);
        }
    }
    return -1;
}

int synapse_input_topo_set_hotkey(const char *state_dir,
                                  const char *chord,
                                  uint64_t now_epoch) {
    if (!chord || !chord[0] || strlen(chord) > 63U) return -1;
    if (!strchr(chord, '+') && !strstr(chord, "Escape") && !strstr(chord, "Esc")) return -1;
    for (const unsigned char *p = (const unsigned char *)chord; *p; ++p) {
        if (*p < 0x20U || *p == 0x7FU) return -1;
    }
    synapse_input_topology topo;
    synapse_input_topo_load(state_dir, &topo);
    snprintf(topo.emergency_hotkey, sizeof(topo.emergency_hotkey), "%s", chord);
    topo.updated_at = now_epoch;
    return synapse_input_topo_save(state_dir, &topo);
}

static bool dev_span_for_edge(const synapse_topo_device *d,
                              synapse_topo_edge edge,
                              int32_t *min_out,
                              int32_t *max_out) {
    if (d->monitor_count == 0U) {
        if (edge == SYNAPSE_TOPO_EDGE_LEFT || edge == SYNAPSE_TOPO_EDGE_RIGHT) {
            *min_out = d->y;
            *max_out = d->y + d->height;
        } else {
            *min_out = d->x;
            *max_out = d->x + d->width;
        }
        return true;
    }
    int32_t mn = 0, mx = 0;
    for (size_t i = 0; i < d->monitor_count; ++i) {
        const synapse_topo_monitor *m = &d->monitors[i];
        int32_t lo = (edge == SYNAPSE_TOPO_EDGE_LEFT || edge == SYNAPSE_TOPO_EDGE_RIGHT) ? m->y : m->x;
        int32_t hi = lo + ((edge == SYNAPSE_TOPO_EDGE_LEFT || edge == SYNAPSE_TOPO_EDGE_RIGHT) ? m->height : m->width);
        if (i == 0U || lo < mn) mn = lo;
        if (i == 0U || hi > mx) mx = hi;
    }
    *min_out = mn;
    *max_out = mx;
    return true;
}

static double clamp_d(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

int synapse_input_topo_resolve_crossing(const synapse_input_topology *topo,
                                        const char *from_peer,
                                        synapse_topo_edge edge,
                                        double pos_along_edge,
                                        synapse_topo_crossing_result *out_res) {
    if (!topo || !out_res) return -1;
    memset(out_res, 0, sizeof(*out_res));
    snprintf(out_res->reason, sizeof(out_res->reason), "no-adjacent-peer");

    const char *src_id = (from_peer && from_peer[0]) ? from_peer : "local";
    const synapse_topo_device *src = NULL;
    for (size_t i = 0; i < topo->device_count; ++i) {
        if (strcmp(topo->devices[i].peer_id, src_id) == 0) {
            src = &topo->devices[i];
            break;
        }
    }
    if (!src) {
        snprintf(out_res->reason, sizeof(out_res->reason), "unknown-source-peer");
        return -1;
    }

    int32_t smin = 0, smax = 0;
    dev_span_for_edge(src, edge, &smin, &smax);
    double world_pos = (double)smin + pos_along_edge;
    const int32_t tol = 4;

    for (size_t i = 0; i < topo->device_count; ++i) {
        const synapse_topo_device *dst = &topo->devices[i];
        if (dst == src) continue;
        bool flush = false;
        switch (edge) {
        case SYNAPSE_TOPO_EDGE_RIGHT:
            flush = abs(dst->x - (src->x + src->width)) <= tol;
            break;
        case SYNAPSE_TOPO_EDGE_LEFT:
            flush = abs((dst->x + dst->width) - src->x) <= tol;
            break;
        case SYNAPSE_TOPO_EDGE_BOTTOM:
            flush = abs(dst->y - (src->y + src->height)) <= tol;
            break;
        case SYNAPSE_TOPO_EDGE_TOP:
            flush = abs((dst->y + dst->height) - src->y) <= tol;
            break;
        }
        if (!flush) continue;

        int32_t dmin = 0, dmax = 0;
        dev_span_for_edge(dst, edge, &dmin, &dmax);
        double ov_lo = (double)(smin > dmin ? smin : dmin);
        double ov_hi = (double)(smax < dmax ? smax : dmax);
        if (ov_hi <= ov_lo) continue;
        if (world_pos < ov_lo - (double)tol || world_pos > ov_hi + (double)tol) continue;

        double src_dpi = src->dpi_scale > 0.0 ? src->dpi_scale : 1.0;
        double dst_dpi = dst->dpi_scale > 0.0 ? dst->dpi_scale : 1.0;
        double ratio = (ov_hi - ov_lo) > 0.0 ? clamp_d((world_pos - ov_lo) / (ov_hi - ov_lo), 0.0, 1.0) : 0.0;
        double mapped_local = (ov_lo - (double)dmin) + ratio * (ov_hi - ov_lo);
        double scaled_local = mapped_local * (dst_dpi / src_dpi);

        out_res->matched = true;
        snprintf(out_res->target_peer, sizeof(out_res->target_peer), "%s", dst->peer_id);
        out_res->src_dpi = src_dpi;
        out_res->dst_dpi = dst_dpi;

        switch (edge) {
        case SYNAPSE_TOPO_EDGE_RIGHT:
            out_res->target_x = 0.0;
            out_res->target_y = clamp_d(scaled_local, 0.0, (double)(dst->height - 1));
            break;
        case SYNAPSE_TOPO_EDGE_LEFT:
            out_res->target_x = (double)(dst->width - 1);
            out_res->target_y = clamp_d(scaled_local, 0.0, (double)(dst->height - 1));
            break;
        case SYNAPSE_TOPO_EDGE_BOTTOM:
            out_res->target_x = clamp_d(scaled_local, 0.0, (double)(dst->width - 1));
            out_res->target_y = 0.0;
            break;
        case SYNAPSE_TOPO_EDGE_TOP:
            out_res->target_x = clamp_d(scaled_local, 0.0, (double)(dst->width - 1));
            out_res->target_y = (double)(dst->height - 1);
            break;
        }
        snprintf(out_res->reason, sizeof(out_res->reason), "ok");
        return 0;
    }
    return 0;
}

void synapse_input_topo_scale_delta(double dx,
                                    double dy,
                                    double src_dpi,
                                    double dst_dpi,
                                    double *out_dx,
                                    double *out_dy) {
    double s = (src_dpi > 0.0) ? src_dpi : 1.0;
    double d = (dst_dpi > 0.0) ? dst_dpi : 1.0;
    double factor = d / s;
    if (out_dx) *out_dx = dx * factor;
    if (out_dy) *out_dy = dy * factor;
}

void synapse_input_mod_init(synapse_input_mod_tracker *tracker, const char *emergency_chord) {
    memset(tracker, 0, sizeof(*tracker));
    snprintf(tracker->emergency_chord, sizeof(tracker->emergency_chord), "%s",
             (emergency_chord && emergency_chord[0]) ? emergency_chord : SYNAPSE_INPUT_TOPO_DEFAULT_HOTKEY);
}

bool synapse_input_mod_key_event(synapse_input_mod_tracker *tracker,
                                 uint32_t keycode,
                                 bool pressed,
                                 uint32_t mod_bit) {
    if (!tracker) return false;
    if (pressed) {
        tracker->mod_mask |= mod_bit;
        bool present = false;
        for (size_t i = 0; i < tracker->held_count; ++i) {
            if (tracker->held_keys[i] == keycode) { present = true; break; }
        }
        if (!present && tracker->held_count < SYNAPSE_INPUT_MAX_HELD_KEYS) {
            tracker->held_keys[tracker->held_count++] = keycode;
        }
        uint32_t required = SYNAPSE_INPUT_MOD_CTRL | SYNAPSE_INPUT_MOD_ALT | SYNAPSE_INPUT_MOD_SHIFT;
        if (keycode == SYNAPSE_INPUT_KEY_ESC && (tracker->mod_mask & required) == required) {
            return true;
        }
    } else {
        tracker->mod_mask &= ~mod_bit;
        for (size_t i = 0; i < tracker->held_count; ++i) {
            if (tracker->held_keys[i] == keycode) {
                for (size_t j = i + 1U; j < tracker->held_count; ++j) {
                    tracker->held_keys[j - 1U] = tracker->held_keys[j];
                }
                --tracker->held_count;
                break;
            }
        }
    }
    return false;
}

void synapse_input_mod_release_all(synapse_input_mod_tracker *tracker,
                                   uint32_t *out_keys,
                                   size_t cap,
                                   size_t *out_count) {
    if (!tracker) {
        if (out_count) *out_count = 0U;
        return;
    }
    size_t n = tracker->held_count;
    if (out_keys && cap > 0U) {
        size_t copy_n = n < cap ? n : cap;
        for (size_t i = 0; i < copy_n; ++i) out_keys[i] = tracker->held_keys[i];
        if (out_count) *out_count = copy_n;
    } else if (out_count) {
        *out_count = n;
    }
    tracker->held_count = 0U;
    tracker->mod_mask = 0U;
}

void synapse_input_lifecycle_init(synapse_input_lifecycle *lc) {
    memset(lc, 0, sizeof(*lc));
    lc->state = SYNAPSE_INPUT_LC_LOCAL;
}

synapse_input_lifecycle_state synapse_input_lifecycle_step(synapse_input_lifecycle *lc,
                                                           synapse_input_lifecycle_event ev,
                                                           const char *peer_id,
                                                           bool grant_ok) {
    if (!lc) return SYNAPSE_INPUT_LC_LOCAL;
    lc->must_release_all = false;
    switch (ev) {
    case SYNAPSE_INPUT_EV_EDGE_ENTER:
        if (lc->state == SYNAPSE_INPUT_LC_LOCAL && grant_ok && peer_id && peer_id[0]) {
            lc->state = SYNAPSE_INPUT_LC_REMOTE_ACTIVE;
            snprintf(lc->active_peer, sizeof(lc->active_peer), "%s", peer_id);
        }
        break;
    case SYNAPSE_INPUT_EV_EMERGENCY_CHORD:
        lc->must_release_all = true;
        lc->state = SYNAPSE_INPUT_LC_LOCAL;
        lc->active_peer[0] = '\0';
        ++lc->emergency_returns;
        break;
    case SYNAPSE_INPUT_EV_SUSPEND:
        lc->must_release_all = true;
        lc->state = SYNAPSE_INPUT_LC_SUSPENDED;
        lc->active_peer[0] = '\0';
        break;
    case SYNAPSE_INPUT_EV_RESUME:
        /* Never auto-recapture on resume: always land in LOCAL. */
        lc->state = SYNAPSE_INPUT_LC_LOCAL;
        lc->active_peer[0] = '\0';
        break;
    case SYNAPSE_INPUT_EV_DISCONNECT:
        lc->must_release_all = true;
        lc->state = SYNAPSE_INPUT_LC_RECONNECTING;
        break;
    case SYNAPSE_INPUT_EV_RECONNECT_GRANTED:
        if (lc->state == SYNAPSE_INPUT_LC_RECONNECTING && grant_ok && peer_id && peer_id[0]) {
            lc->state = SYNAPSE_INPUT_LC_REMOTE_ACTIVE;
            snprintf(lc->active_peer, sizeof(lc->active_peer), "%s", peer_id);
        } else {
            lc->must_release_all = true;
            lc->state = SYNAPSE_INPUT_LC_LOCAL;
            lc->active_peer[0] = '\0';
        }
        break;
    case SYNAPSE_INPUT_EV_REVOKE:
    case SYNAPSE_INPUT_EV_LEASE_EXPIRED:
        lc->must_release_all = true;
        lc->state = SYNAPSE_INPUT_LC_LOCAL;
        lc->active_peer[0] = '\0';
        break;
    }
    return lc->state;
}

int synapse_input_topo_write_json(FILE *out, const synapse_input_topology *topo) {
    if (!out || !topo) return -1;
    fprintf(out, "{\"schema\":\"%s\",\"emergencyHotkey\":", SYNAPSE_INPUT_TOPO_SCHEMA_V2);
    json_escape(out, topo->emergency_hotkey);
    fprintf(out, ",\"updatedAt\":%llu,\"devices\":[", (unsigned long long)topo->updated_at);
    for (size_t i = 0; i < topo->device_count; ++i) {
        const synapse_topo_device *d = &topo->devices[i];
        fprintf(out, "%s{\"peerId\":", i > 0U ? "," : "");
        json_escape(out, d->peer_id);
        fputs(",\"label\":", out); json_escape(out, d->label);
        fputs(",\"keyboardLayout\":", out); json_escape(out, d->keyboard_layout);
        fprintf(out, ",\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d,"
                     "\"dpiScale\":%.2f,\"isLocal\":%s}",
                d->x, d->y, d->width, d->height, d->dpi_scale,
                d->is_local ? "true" : "false");
    }
    fputs("]}\n", out);
    return ferror(out) ? -1 : 0;
}

int synapse_input_topo_write_crossing_json(FILE *out,
                                           const synapse_topo_crossing_result *res,
                                           const char *drag_file_path) {
    if (!out || !res) return -1;
    fprintf(out, "{\"schema\":\"%s\",\"matched\":%s,\"targetPeer\":",
            SYNAPSE_INPUT_TOPO_SCHEMA_V2, res->matched ? "true" : "false");
    json_escape(out, res->target_peer);
    fprintf(out, ",\"targetX\":%.1f,\"targetY\":%.1f,\"srcDpi\":%.2f,\"dstDpi\":%.2f,\"reason\":",
            res->target_x, res->target_y, res->src_dpi, res->dst_dpi);
    json_escape(out, res->reason);
    if (res->matched && drag_file_path && drag_file_path[0]) {
        if (!drag_path_valid(drag_file_path)) {
            fputs(",\"dndHandoff\":{\"error\":\"invalid-drag-path\"}}", out);
            fputc('\n', out);
            return -1;
        }
        fprintf(out, ",\"dndHandoff\":{\"schema\":\"%s\",\"targetPeer\":", SYNAPSE_INPUT_DND_SCHEMA_V1);
        json_escape(out, res->target_peer);
        fputs(",\"filePath\":", out); json_escape(out, drag_file_path);
        fputs(",\"transferContract\":\"synapse.continuity.file-stream/v2\",\"requiresGrant\":\"files\"}", out);
    }
    fputs("}\n", out);
    return ferror(out) ? -1 : 0;
}
