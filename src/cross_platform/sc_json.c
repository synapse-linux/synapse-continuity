// SPDX-License-Identifier: MIT
// Bounded, locale-neutral C17 JSON parser and serializer for Synapse Continuity.

#include "sc_json.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#define SC_JSON_MAX_DEPTH 24U

struct sc_json {
    sc_json_type type;
    bool bval;
    int64_t ival;
    char *sval;
    struct {
        char **keys;
        sc_json **items;
        size_t count;
        size_t cap;
    } seq;
};

static char *dup_cstr(const char *s, size_t len) {
    char *out = (char *)malloc(len + 1U);
    if (!out) return NULL;
    if (len > 0U) memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

sc_json *sc_json_new_null(void) {
    sc_json *n = (sc_json *)calloc(1U, sizeof(sc_json));
    if (n) n->type = SC_JSON_NULL;
    return n;
}

sc_json *sc_json_new_bool(bool v) {
    sc_json *n = (sc_json *)calloc(1U, sizeof(sc_json));
    if (n) { n->type = SC_JSON_BOOL; n->bval = v; }
    return n;
}

sc_json *sc_json_new_int(int64_t v) {
    sc_json *n = (sc_json *)calloc(1U, sizeof(sc_json));
    if (n) { n->type = SC_JSON_INT; n->ival = v; }
    return n;
}

sc_json *sc_json_new_string(const char *s) {
    sc_json *n = (sc_json *)calloc(1U, sizeof(sc_json));
    if (!n) return NULL;
    n->type = SC_JSON_STRING;
    const char *src = s ? s : "";
    n->sval = dup_cstr(src, strlen(src));
    if (!n->sval) { free(n); return NULL; }
    return n;
}

sc_json *sc_json_new_array(void) {
    sc_json *n = (sc_json *)calloc(1U, sizeof(sc_json));
    if (n) n->type = SC_JSON_ARRAY;
    return n;
}

sc_json *sc_json_new_object(void) {
    sc_json *n = (sc_json *)calloc(1U, sizeof(sc_json));
    if (n) n->type = SC_JSON_OBJECT;
    return n;
}

void sc_json_free(sc_json *node) {
    if (!node) return;
    free(node->sval);
    for (size_t i = 0; i < node->seq.count; ++i) {
        if (node->seq.keys) free(node->seq.keys[i]);
        sc_json_free(node->seq.items[i]);
    }
    free(node->seq.keys);
    free(node->seq.items);
    free(node);
}

bool sc_json_array_append(sc_json *arr, sc_json *item) {
    if (!arr || arr->type != SC_JSON_ARRAY || !item) {
        sc_json_free(item);
        return false;
    }
    if (arr->seq.count == arr->seq.cap) {
        size_t ncap = arr->seq.cap ? arr->seq.cap * 2U : 8U;
        sc_json **nitems = (sc_json **)realloc(arr->seq.items, ncap * sizeof(sc_json *));
        if (!nitems) { sc_json_free(item); return false; }
        arr->seq.items = nitems;
        arr->seq.cap = ncap;
    }
    arr->seq.items[arr->seq.count++] = item;
    return true;
}

bool sc_json_object_set(sc_json *obj, const char *key, sc_json *val) {
    if (!obj || obj->type != SC_JSON_OBJECT || !key || !val) {
        sc_json_free(val);
        return false;
    }
    for (size_t i = 0; i < obj->seq.count; ++i) {
        if (strcmp(obj->seq.keys[i], key) == 0) {
            sc_json_free(obj->seq.items[i]);
            obj->seq.items[i] = val;
            return true;
        }
    }
    if (obj->seq.count == obj->seq.cap) {
        size_t ncap = obj->seq.cap ? obj->seq.cap * 2U : 8U;
        char **nkeys = (char **)realloc(obj->seq.keys, ncap * sizeof(char *));
        if (!nkeys) { sc_json_free(val); return false; }
        obj->seq.keys = nkeys;
        sc_json **nitems = (sc_json **)realloc(obj->seq.items, ncap * sizeof(sc_json *));
        if (!nitems) { sc_json_free(val); return false; }
        obj->seq.items = nitems;
        obj->seq.cap = ncap;
    }
    char *kdup = dup_cstr(key, strlen(key));
    if (!kdup) { sc_json_free(val); return false; }
    obj->seq.keys[obj->seq.count] = kdup;
    obj->seq.items[obj->seq.count] = val;
    obj->seq.count++;
    return true;
}

sc_json_type sc_json_get_type(const sc_json *node) {
    return node ? node->type : SC_JSON_NULL;
}

size_t sc_json_array_len(const sc_json *arr) {
    return (arr && arr->type == SC_JSON_ARRAY) ? arr->seq.count : 0U;
}

const sc_json *sc_json_array_at(const sc_json *arr, size_t idx) {
    if (!arr || arr->type != SC_JSON_ARRAY || idx >= arr->seq.count) return NULL;
    return arr->seq.items[idx];
}

sc_json *sc_json_array_at_mut(sc_json *arr, size_t idx) {
    if (!arr || arr->type != SC_JSON_ARRAY || idx >= arr->seq.count) return NULL;
    return arr->seq.items[idx];
}

bool sc_json_array_remove(sc_json *arr, size_t idx) {
    if (!arr || arr->type != SC_JSON_ARRAY || idx >= arr->seq.count) return false;
    sc_json_free(arr->seq.items[idx]);
    for (size_t i = idx + 1U; i < arr->seq.count; ++i) {
        arr->seq.items[i - 1U] = arr->seq.items[i];
    }
    arr->seq.count--;
    return true;
}

const sc_json *sc_json_object_get(const sc_json *obj, const char *key) {
    if (!obj || obj->type != SC_JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->seq.count; ++i) {
        if (strcmp(obj->seq.keys[i], key) == 0) return obj->seq.items[i];
    }
    return NULL;
}

sc_json *sc_json_object_get_mut(sc_json *obj, const char *key) {
    if (!obj || obj->type != SC_JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->seq.count; ++i) {
        if (strcmp(obj->seq.keys[i], key) == 0) return obj->seq.items[i];
    }
    return NULL;
}

const char *sc_json_get_string(const sc_json *node, const char *def_val) {
    return (node && node->type == SC_JSON_STRING && node->sval) ? node->sval : def_val;
}

int64_t sc_json_get_int(const sc_json *node, int64_t def_val) {
    return (node && node->type == SC_JSON_INT) ? node->ival : def_val;
}

bool sc_json_get_bool(const sc_json *node, bool def_val) {
    return (node && node->type == SC_JSON_BOOL) ? node->bval : def_val;
}

const char *sc_json_obj_str(const sc_json *obj, const char *key, const char *def_val) {
    return sc_json_get_string(sc_json_object_get(obj, key), def_val);
}

int64_t sc_json_obj_int(const sc_json *obj, const char *key, int64_t def_val) {
    return sc_json_get_int(sc_json_object_get(obj, key), def_val);
}

bool sc_json_obj_bool(const sc_json *obj, const char *key, bool def_val) {
    return sc_json_get_bool(sc_json_object_get(obj, key), def_val);
}

/* ---- Parser ---- */

typedef struct {
    const char *p;
    const char *end;
} jcur;

static void skip_ws(jcur *c) {
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n'))
        c->p++;
}

static int hex_val(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

static void append_utf8(char **buf, size_t *len, size_t *cap, uint32_t cp) {
    if (*len + 5U >= *cap) {
        size_t ncap = (*cap) * 2U + 16U;
        char *nb = (char *)realloc(*buf, ncap);
        if (!nb) return;
        *buf = nb;
        *cap = ncap;
    }
    if (cp <= 0x7FU) {
        (*buf)[(*len)++] = (char)cp;
    } else if (cp <= 0x7FFU) {
        (*buf)[(*len)++] = (char)(0xC0U | (cp >> 6));
        (*buf)[(*len)++] = (char)(0x80U | (cp & 0x3FU));
    } else if (cp <= 0xFFFFU) {
        (*buf)[(*len)++] = (char)(0xE0U | (cp >> 12));
        (*buf)[(*len)++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
        (*buf)[(*len)++] = (char)(0x80U | (cp & 0x3FU));
    } else {
        (*buf)[(*len)++] = (char)(0xF0U | (cp >> 18));
        (*buf)[(*len)++] = (char)(0x80U | ((cp >> 12) & 0x3FU));
        (*buf)[(*len)++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
        (*buf)[(*len)++] = (char)(0x80U | (cp & 0x3FU));
    }
}

static char *parse_raw_string(jcur *c) {
    if (c->p >= c->end || *c->p != '"') return NULL;
    c->p++;
    size_t cap = 32U, len = 0U;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    while (c->p < c->end) {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '"') {
            buf[len] = '\0';
            return buf;
        }
        if (ch < 0x20U) { free(buf); return NULL; }
        if (ch == '\\') {
            if (c->p >= c->end) { free(buf); return NULL; }
            char esc = *c->p++;
            switch (esc) {
            case '"': case '\\': case '/': append_utf8(&buf, &len, &cap, (uint32_t)esc); break;
            case 'b': append_utf8(&buf, &len, &cap, '\b'); break;
            case 'f': append_utf8(&buf, &len, &cap, '\f'); break;
            case 'n': append_utf8(&buf, &len, &cap, '\n'); break;
            case 'r': append_utf8(&buf, &len, &cap, '\r'); break;
            case 't': append_utf8(&buf, &len, &cap, '\t'); break;
            case 'u': {
                if (c->end - c->p < 4) { free(buf); return NULL; }
                int h0 = hex_val(c->p[0]), h1 = hex_val(c->p[1]),
                    h2 = hex_val(c->p[2]), h3 = hex_val(c->p[3]);
                if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) { free(buf); return NULL; }
                uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                c->p += 4;
                append_utf8(&buf, &len, &cap, cp);
                break;
            }
            default: free(buf); return NULL;
            }
        } else {
            if (len + 2U >= cap) {
                size_t ncap = cap * 2U;
                char *nb = (char *)realloc(buf, ncap);
                if (!nb) { free(buf); return NULL; }
                buf = nb;
                cap = ncap;
            }
            buf[len++] = (char)ch;
        }
    }
    free(buf);
    return NULL;
}

static sc_json *parse_value(jcur *c, unsigned depth);

static sc_json *parse_value(jcur *c, unsigned depth) {
    if (depth > SC_JSON_MAX_DEPTH) return NULL;
    skip_ws(c);
    if (c->p >= c->end) return NULL;
    char ch = *c->p;
    if (ch == 'n') {
        if (c->end - c->p >= 4 && memcmp(c->p, "null", 4) == 0) {
            c->p += 4;
            return sc_json_new_null();
        }
        return NULL;
    }
    if (ch == 't') {
        if (c->end - c->p >= 4 && memcmp(c->p, "true", 4) == 0) {
            c->p += 4;
            return sc_json_new_bool(true);
        }
        return NULL;
    }
    if (ch == 'f') {
        if (c->end - c->p >= 5 && memcmp(c->p, "false", 5) == 0) {
            c->p += 5;
            return sc_json_new_bool(false);
        }
        return NULL;
    }
    if (ch == '"') {
        char *s = parse_raw_string(c);
        if (!s) return NULL;
        sc_json *n = (sc_json *)calloc(1U, sizeof(sc_json));
        if (!n) { free(s); return NULL; }
        n->type = SC_JSON_STRING;
        n->sval = s;
        return n;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        bool neg = false;
        if (*c->p == '-') { neg = true; c->p++; }
        if (c->p >= c->end || *c->p < '0' || *c->p > '9') return NULL;
        uint64_t acc = 0U;
        while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
            uint64_t d = (uint64_t)(*c->p - '0');
            if (acc <= (UINT64_MAX - d) / 10U) acc = acc * 10U + d;
            c->p++;
        }
        if (c->p < c->end && *c->p == '.') {
            c->p++;
            while (c->p < c->end && *c->p >= '0' && *c->p <= '9') c->p++;
        }
        if (c->p < c->end && (*c->p == 'e' || *c->p == 'E')) {
            c->p++;
            if (c->p < c->end && (*c->p == '+' || *c->p == '-')) c->p++;
            while (c->p < c->end && *c->p >= '0' && *c->p <= '9') c->p++;
        }
        int64_t v = neg ? -(int64_t)(acc > (uint64_t)INT64_MAX ? (uint64_t)INT64_MAX : acc)
                        : (int64_t)(acc > (uint64_t)INT64_MAX ? (uint64_t)INT64_MAX : acc);
        return sc_json_new_int(v);
    }
    if (ch == '[') {
        c->p++;
        sc_json *arr = sc_json_new_array();
        if (!arr) return NULL;
        skip_ws(c);
        if (c->p < c->end && *c->p == ']') { c->p++; return arr; }
        for (;;) {
            sc_json *item = parse_value(c, depth + 1U);
            if (!item || !sc_json_array_append(arr, item)) {
                sc_json_free(arr);
                return NULL;
            }
            skip_ws(c);
            if (c->p < c->end && *c->p == ',') { c->p++; continue; }
            if (c->p < c->end && *c->p == ']') { c->p++; return arr; }
            sc_json_free(arr);
            return NULL;
        }
    }
    if (ch == '{') {
        c->p++;
        sc_json *obj = sc_json_new_object();
        if (!obj) return NULL;
        skip_ws(c);
        if (c->p < c->end && *c->p == '}') { c->p++; return obj; }
        for (;;) {
            skip_ws(c);
            char *key = parse_raw_string(c);
            if (!key) { sc_json_free(obj); return NULL; }
            skip_ws(c);
            if (c->p >= c->end || *c->p != ':') {
                free(key);
                sc_json_free(obj);
                return NULL;
            }
            c->p++;
            sc_json *val = parse_value(c, depth + 1U);
            if (!val || !sc_json_object_set(obj, key, val)) {
                free(key);
                sc_json_free(obj);
                return NULL;
            }
            free(key);
            skip_ws(c);
            if (c->p < c->end && *c->p == ',') { c->p++; continue; }
            if (c->p < c->end && *c->p == '}') { c->p++; return obj; }
            sc_json_free(obj);
            return NULL;
        }
    }
    return NULL;
}

sc_json *sc_json_parse(const char *text, size_t len) {
    if (!text) return NULL;
    jcur c = {text, text + len};
    sc_json *root = parse_value(&c, 0U);
    if (!root) return NULL;
    skip_ws(&c);
    if (c.p != c.end) {
        sc_json_free(root);
        return NULL;
    }
    return root;
}

/* ---- Serializer ---- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool oom;
} sbuf;

static void sb_put(sbuf *b, const char *data, size_t n) {
    if (b->oom || n == 0U) return;
    if (b->len + n + 1U > b->cap) {
        size_t ncap = b->cap ? b->cap * 2U : 128U;
        while (ncap < b->len + n + 1U) ncap *= 2U;
        char *nb = (char *)realloc(b->buf, ncap);
        if (!nb) { b->oom = true; return; }
        b->buf = nb;
        b->cap = ncap;
    }
    memcpy(b->buf + b->len, data, n);
    b->len += n;
    b->buf[b->len] = '\0';
}

static void sb_escaped_str(sbuf *b, const char *s) {
    sb_put(b, "\"", 1U);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; ++p) {
        switch (*p) {
        case '"':  sb_put(b, "\\\"", 2U); break;
        case '\\': sb_put(b, "\\\\", 2U); break;
        case '\b': sb_put(b, "\\b", 2U); break;
        case '\f': sb_put(b, "\\f", 2U); break;
        case '\n': sb_put(b, "\\n", 2U); break;
        case '\r': sb_put(b, "\\r", 2U); break;
        case '\t': sb_put(b, "\\t", 2U); break;
        default:
            if (*p < 0x20U) {
                char u[7];
                snprintf(u, sizeof(u), "\\u%04x", (unsigned)*p);
                sb_put(b, u, 6U);
            } else {
                char ch = (char)*p;
                sb_put(b, &ch, 1U);
            }
            break;
        }
    }
    sb_put(b, "\"", 1U);
}

static void sb_emit(sbuf *b, const sc_json *node) {
    if (!node || node->type == SC_JSON_NULL) {
        sb_put(b, "null", 4U);
        return;
    }
    switch (node->type) {
    case SC_JSON_BOOL:
        sb_put(b, node->bval ? "true" : "false", node->bval ? 4U : 5U);
        break;
    case SC_JSON_INT: {
        char num[32];
        int n = snprintf(num, sizeof(num), "%" PRId64, node->ival);
        if (n > 0) sb_put(b, num, (size_t)n);
        break;
    }
    case SC_JSON_STRING:
        sb_escaped_str(b, node->sval);
        break;
    case SC_JSON_ARRAY:
        sb_put(b, "[", 1U);
        for (size_t i = 0; i < node->seq.count; ++i) {
            if (i > 0U) sb_put(b, ",", 1U);
            sb_emit(b, node->seq.items[i]);
        }
        sb_put(b, "]", 1U);
        break;
    case SC_JSON_OBJECT:
        sb_put(b, "{", 1U);
        for (size_t i = 0; i < node->seq.count; ++i) {
            if (i > 0U) sb_put(b, ",", 1U);
            sb_escaped_str(b, node->seq.keys[i]);
            sb_put(b, ":", 1U);
            sb_emit(b, node->seq.items[i]);
        }
        sb_put(b, "}", 1U);
        break;
    default:
        sb_put(b, "null", 4U);
        break;
    }
}

char *sc_json_stringify(const sc_json *node, size_t *out_len) {
    sbuf b = {NULL, 0U, 0U, false};
    sb_emit(&b, node);
    if (b.oom) {
        free(b.buf);
        return NULL;
    }
    if (out_len) *out_len = b.len;
    return b.buf;
}

void sc_json_fprint_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; ++p) {
        switch (*p) {
        case '"':  fputs("\\\"", fp); break;
        case '\\': fputs("\\\\", fp); break;
        case '\b': fputs("\\b", fp); break;
        case '\f': fputs("\\f", fp); break;
        case '\n': fputs("\\n", fp); break;
        case '\r': fputs("\\r", fp); break;
        case '\t': fputs("\\t", fp); break;
        default:
            if (*p < 0x20U) fprintf(fp, "\\u%04x", (unsigned)*p);
            else fputc((int)*p, fp);
            break;
        }
    }
    fputc('"', fp);
}
