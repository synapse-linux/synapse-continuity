// SPDX-License-Identifier: MIT
// M04: Pure-C17 Graphical Pairing Invite URI + ISO/IEC 18004 QR Encoder (V5-L / V7-L)
// and Granular Per-Peer Capability Authorization Grants.
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "pairing_grants.h"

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
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define GRANTS_FILENAME "capability-grants.json"

/* ---- Self-contained SHA-256 (FIPS 180-4) for cross-engine URI tamper check ---- */
static const uint32_t K256[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static uint32_t rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32U - n));
}

static void pg_sha256_32(const uint8_t in32[32], uint8_t out32[32]) {
    uint32_t h[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };
    uint8_t blk[64];
    memset(blk, 0, sizeof(blk));
    memcpy(blk, in32, 32U);
    blk[32] = 0x80U;
    blk[62] = 0x01U; /* 256 bits = 0x0100 */
    blk[63] = 0x00U;

    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)blk[i * 4] << 24) |
               ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) |
               (uint32_t)blk[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    for (int i = 0; i < 8; ++i) {
        out32[i * 4]     = (uint8_t)(h[i] >> 24);
        out32[i * 4 + 1] = (uint8_t)(h[i] >> 16);
        out32[i * 4 + 2] = (uint8_t)(h[i] >> 8);
        out32[i * 4 + 3] = (uint8_t)(h[i]);
    }
}

static void pg_hex_encode(const uint8_t *in, size_t len, char *out) {
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[i * 2U]     = hx[(in[i] >> 4) & 0x0FU];
        out[i * 2U + 1] = hx[in[i] & 0x0FU];
    }
    out[len * 2U] = '\0';
}

static int pg_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool pg_hex_decode_32(const char *s, uint8_t out[32]) {
    if (!s || strlen(s) != 64U) return false;
    for (size_t i = 0; i < 32U; ++i) {
        int hi = pg_hex_val(s[i * 2U]);
        int lo = pg_hex_val(s[i * 2U + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static void pg_b64url_encode_32(const uint8_t in[32], char out[44]) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t o = 0U;
    for (size_t i = 0; i < 30U; i += 3U) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = tbl[(v >> 18) & 63U];
        out[o++] = tbl[(v >> 12) & 63U];
        out[o++] = tbl[(v >> 6) & 63U];
        out[o++] = tbl[v & 63U];
    }
    uint32_t rem = ((uint32_t)in[30] << 16) | ((uint32_t)in[31] << 8);
    out[o++] = tbl[(rem >> 18) & 63U];
    out[o++] = tbl[(rem >> 12) & 63U];
    out[o++] = tbl[(rem >> 6) & 63U];
    out[o] = '\0'; /* 43 chars */
}

static int pg_b64url_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
    if (c >= '0' && c <= '9') return 52 + (c - '0');
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

static bool pg_b64url_decode_32(const char *s, uint8_t out[32]) {
    if (!s) return false;
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == '=') --n;
    if (n != 43U) return false;
    size_t o = 0U;
    for (size_t i = 0; i < 40U; i += 4U) {
        int a = pg_b64url_val(s[i]), b = pg_b64url_val(s[i + 1]);
        int c = pg_b64url_val(s[i + 2]), d = pg_b64url_val(s[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) return false;
        uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6) | (uint32_t)d;
        out[o++] = (uint8_t)(v >> 16);
        out[o++] = (uint8_t)(v >> 8);
        out[o++] = (uint8_t)v;
    }
    int a = pg_b64url_val(s[40]), b = pg_b64url_val(s[41]), c = pg_b64url_val(s[42]);
    if (a < 0 || b < 0 || c < 0 || (c & 0x03) != 0) return false;
    uint32_t rem = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6);
    out[30] = (uint8_t)(rem >> 16);
    out[31] = (uint8_t)(rem >> 8);
    return true;
}

/* Must accept exactly the identities accepted by continuity_peer_id_valid() (Linux) and
 * sc_peer_id_valid() (portable): "peer-" + [a-z0-9-], no trailing '-', < 48 bytes. */
static bool pg_valid_peer_id(const char *s) {
    if (!s || strncmp(s, "peer-", 5) != 0) return false;
    size_t len = strlen(s);
    if (len < 6U || len >= 48U || s[len - 1U] == '-') return false;
    for (size_t i = 5U; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool pg_valid_host(const char *s) {
    if (!s || !s[0]) return true;
    size_t len = strlen(s);
    if (len >= 64U) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':')) {
            return false;
        }
    }
    return true;
}

static void pg_set_reason(char *out, size_t cap, const char *r) {
    if (out && cap > 0U) snprintf(out, cap, "%s", r ? r : "error");
}

/* ---- Scope Names & Defaults ---- */
static const char *const SCOPE_NAMES[CONTINUITY_SCOPE_COUNT] = {
    "files",
    "clipboard",
    "clipboard-sync",
    "handoff",
    "input",
    "media",
    "ring",
    "ai-agent"
};

const char *continuity_grant_scope_name(continuity_grant_scope scope) {
    if ((int)scope < 0 || scope >= CONTINUITY_SCOPE_COUNT) return "unknown";
    return SCOPE_NAMES[scope];
}

bool continuity_grant_scope_parse(const char *name, continuity_grant_scope *out) {
    if (!name || !out) return false;
    for (int i = 0; i < (int)CONTINUITY_SCOPE_COUNT; ++i) {
        if (strcmp(name, SCOPE_NAMES[i]) == 0) {
            *out = (continuity_grant_scope)i;
            return true;
        }
    }
    return false;
}

bool continuity_grant_scope_default_on_pair(continuity_grant_scope scope) {
    switch (scope) {
        case CONTINUITY_SCOPE_FILES:
        case CONTINUITY_SCOPE_CLIPBOARD:
        case CONTINUITY_SCOPE_HANDOFF:
        case CONTINUITY_SCOPE_MEDIA:
        case CONTINUITY_SCOPE_RING:
            return true;
        case CONTINUITY_SCOPE_CLIPBOARD_SYNC:
        case CONTINUITY_SCOPE_INPUT:
        case CONTINUITY_SCOPE_AI_AGENT:
        case CONTINUITY_SCOPE_COUNT:
        default:
            return false;
    }
}

/* ---- Pairing Invite URI Builder & Parser ---- */
static bool url_encode_component(const char *src, char *dst, size_t cap) {
    static const char hx[] = "0123456789ABCDEF";
    size_t o = 0U;
    for (size_t i = 0; src && src[i]; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20U || c == 0x7FU) return false;
        bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (safe) {
            if (o + 1U >= cap) return false;
            dst[o++] = (char)c;
        } else {
            if (o + 3U >= cap) return false;
            dst[o++] = '%';
            dst[o++] = hx[(c >> 4) & 0x0FU];
            dst[o++] = hx[c & 0x0FU];
        }
    }
    dst[o] = '\0';
    return true;
}

static bool url_decode_component(const char *src, size_t src_len, char *dst, size_t cap) {
    size_t o = 0U;
    for (size_t i = 0; i < src_len; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            if (i + 2U >= src_len) return false;
            int hi = pg_hex_val(src[i + 1]);
            int lo = pg_hex_val(src[i + 2]);
            if (hi < 0 || lo < 0) return false;
            c = (unsigned char)((hi << 4) | lo);
            i += 2U;
        }
        if (c < 0x20U || c == 0x7FU) return false;
        if (o + 1U >= cap) return false;
        dst[o++] = (char)c;
    }
    dst[o] = '\0';
    return true;
}

int continuity_pair_uri_build(const char *peer_id,
                              const uint8_t pub[32],
                              const char *host,
                              uint16_t port,
                              const char *label,
                              char *uri_out,
                              size_t uri_cap) {
    if (!pg_valid_peer_id(peer_id) || !pub || !uri_out || uri_cap < 96U) return -1;
    if (host && host[0] && !pg_valid_host(host)) return -1;

    char k43[44];
    pg_b64url_encode_32(pub, k43);

    uint8_t digest[32];
    pg_sha256_32(pub, digest);
    char fp_hex[65];
    pg_hex_encode(digest, 32U, fp_hex);
    fp_hex[8] = '\0'; /* 32-bit tamper check prefix */

    char enc_lbl[140] = {0};
    if (label && label[0]) {
        char trunc_lbl[32] = {0};
        snprintf(trunc_lbl, sizeof(trunc_lbl), "%s", label);
        if (!url_encode_component(trunc_lbl, enc_lbl, sizeof(enc_lbl))) return -1;
    }

    int n = snprintf(uri_out, uri_cap, "synapse://pair/v1?p=%s&k=%s&f=%s",
                     peer_id, k43, fp_hex);
    if (n < 0 || (size_t)n >= uri_cap) return -1;
    size_t used = (size_t)n;

    if (host && host[0]) {
        n = snprintf(uri_out + used, uri_cap - used, "&h=%s", host);
        if (n < 0 || used + (size_t)n >= uri_cap) return -1;
        used += (size_t)n;
    }
    if (port > 0U) {
        n = snprintf(uri_out + used, uri_cap - used, "&t=%u", (unsigned)port);
        if (n < 0 || used + (size_t)n >= uri_cap) return -1;
        used += (size_t)n;
    }
    if (enc_lbl[0] && used + 3U + strlen(enc_lbl) <= 150U && used + 3U + strlen(enc_lbl) < uri_cap) {
        n = snprintf(uri_out + used, uri_cap - used, "&l=%s", enc_lbl);
        if (n < 0 || used + (size_t)n >= uri_cap) return -1;
    }
    return 0;
}

int continuity_pair_uri_parse(const char *uri,
                              const char *local_peer_id,
                              continuity_pair_invite *out,
                              char *reason_out,
                              size_t reason_cap) {
    if (!uri || !out) {
        pg_set_reason(reason_out, reason_cap, "null-uri");
        return -1;
    }
    memset(out, 0, sizeof(*out));
    size_t ulen = strnlen(uri, CONTINUITY_PAIR_URI_MAX + 1U);
    if (ulen == 0U || ulen > CONTINUITY_PAIR_URI_MAX) {
        pg_set_reason(reason_out, reason_cap, "uri-bounds");
        return -1;
    }
    static const char pfx1[] = "synapse://pair/v1?";
    if (strncmp(uri, pfx1, sizeof(pfx1) - 1U) != 0) {
        pg_set_reason(reason_out, reason_cap, "invalid-scheme");
        return -1;
    }

    bool have_pub = false;
    char fp_check[72] = {0};
    const char *q = uri + (sizeof(pfx1) - 1U);
    while (*q) {
        const char *amp = strchr(q, '&');
        size_t plen = amp ? (size_t)(amp - q) : strlen(q);
        const char *eq = memchr(q, '=', plen);
        if (!eq || eq == q) {
            pg_set_reason(reason_out, reason_cap, "malformed-query");
            return -1;
        }
        size_t klen = (size_t)(eq - q);
        const char *vptr = eq + 1;
        size_t vlen = plen - klen - 1U;
        char val[160] = {0};
        if (!url_decode_component(vptr, vlen, val, sizeof(val))) {
            pg_set_reason(reason_out, reason_cap, "invalid-encoding");
            return -1;
        }

        if ((klen == 1U && q[0] == 'p') || (klen == 4U && strncmp(q, "peer", 4) == 0)) {
            snprintf(out->peer_id, sizeof(out->peer_id), "%s", val);
        } else if (klen == 1U && q[0] == 'k') {
            if (!pg_b64url_decode_32(val, out->pub)) {
                pg_set_reason(reason_out, reason_cap, "invalid-pubkey");
                return -1;
            }
            have_pub = true;
        } else if (klen == 3U && strncmp(q, "pub", 3) == 0) {
            if (!pg_hex_decode_32(val, out->pub)) {
                pg_set_reason(reason_out, reason_cap, "invalid-pubkey");
                return -1;
            }
            have_pub = true;
        } else if ((klen == 1U && q[0] == 'f') || (klen == 2U && strncmp(q, "fp", 2) == 0)) {
            snprintf(fp_check, sizeof(fp_check), "%s", val);
        } else if ((klen == 1U && q[0] == 'h') || (klen == 4U && strncmp(q, "host", 4) == 0)) {
            snprintf(out->host, sizeof(out->host), "%s", val);
        } else if ((klen == 1U && q[0] == 't') || (klen == 4U && strncmp(q, "port", 4) == 0)) {
            char *endp = NULL;
            unsigned long pt = strtoul(val, &endp, 10);
            if (!val[0] || (endp && *endp != '\0') || pt == 0UL || pt > 65535UL) {
                pg_set_reason(reason_out, reason_cap, "invalid-port");
                return -1;
            }
            out->port = (uint16_t)pt;
        } else if ((klen == 1U && q[0] == 'l') || (klen == 5U && strncmp(q, "label", 5) == 0)) {
            snprintf(out->label, sizeof(out->label), "%s", val);
        } else {
            pg_set_reason(reason_out, reason_cap, "unknown-parameter");
            return -1;
        }

        if (!amp) break;
        q = amp + 1;
    }

    if (!pg_valid_peer_id(out->peer_id)) {
        pg_set_reason(reason_out, reason_cap, "invalid-peer-id");
        return -1;
    }
    if (local_peer_id && local_peer_id[0] && strcmp(local_peer_id, out->peer_id) == 0) {
        pg_set_reason(reason_out, reason_cap, "self-pair-rejected");
        return -1;
    }
    if (!have_pub) {
        pg_set_reason(reason_out, reason_cap, "missing-pubkey");
        return -1;
    }
    if (!pg_valid_host(out->host)) {
        pg_set_reason(reason_out, reason_cap, "invalid-host");
        return -1;
    }

    pg_hex_encode(out->pub, 32U, out->pub_hex);
    uint8_t digest[32];
    pg_sha256_32(out->pub, digest);
    memcpy(out->fingerprint, "sha256:", 7U);
    pg_hex_encode(digest, 32U, out->fingerprint + 7U);

    if (fp_check[0]) {
        const char *hex_part = strncmp(fp_check, "sha256:", 7) == 0 ? fp_check + 7 : fp_check;
        size_t flen = strlen(hex_part);
        if (flen < 8U || flen > 64U) {
            pg_set_reason(reason_out, reason_cap, "invalid-fingerprint");
            return -1;
        }
        for (size_t i = 0; i < flen; ++i) {
            if (tolower((unsigned char)hex_part[i]) != (unsigned char)out->fingerprint[7U + i]) {
                pg_set_reason(reason_out, reason_cap, "fingerprint-mismatch");
                return -1;
            }
        }
    }
    pg_set_reason(reason_out, reason_cap, "ok");
    return 0;
}

/* ---- ISO/IEC 18004 Byte-Mode QR Code Encoder (Version 5-L: 37x37, Version 7-L: 45x45) ---- */
static uint8_t gf256_mul(uint8_t a, uint8_t b) {
    uint8_t p = 0U;
    for (int i = 0; i < 8; ++i) {
        if (b & 1U) p ^= a;
        bool hi = (a & 0x80U) != 0U;
        a = (uint8_t)(a << 1U);
        if (hi) a ^= 0x1DU; /* x^8 + x^4 + x^3 + x^2 + 1 (0x11D) */
        b >>= 1U;
    }
    return p;
}

static void rs_compute_ec(const uint8_t *data, size_t data_len, uint8_t *ec_out, size_t ec_len) {
    uint8_t gen[32];
    memset(gen, 0, sizeof(gen));
    gen[ec_len - 1U] = 1U;
    uint8_t root = 1U;
    for (size_t i = 0; i < ec_len; ++i) {
        for (size_t j = 0; j < ec_len; ++j) {
            gen[j] = gf256_mul(gen[j], root);
            if (j + 1U < ec_len) gen[j] ^= gen[j + 1U];
        }
        root = gf256_mul(root, 2U);
    }
    memset(ec_out, 0, ec_len);
    for (size_t i = 0; i < data_len; ++i) {
        uint8_t factor = data[i] ^ ec_out[0];
        memmove(ec_out, ec_out + 1, ec_len - 1U);
        ec_out[ec_len - 1U] = 0U;
        for (size_t j = 0; j < ec_len; ++j) {
            ec_out[j] ^= gf256_mul(gen[j], factor);
        }
    }
}

static void qr_set_func(uint8_t *mod, uint8_t *isfunc, int dim, int x, int y, bool dark) {
    if (x < 0 || y < 0 || x >= dim || y >= dim) return;
    mod[y * dim + x] = dark ? 1U : 0U;
    isfunc[y * dim + x] = 1U;
}

static void qr_draw_finder(uint8_t *mod, uint8_t *isfunc, int dim, int cx, int cy) {
    for (int dy = -4; dy <= 4; ++dy) {
        for (int dx = -4; dx <= 4; ++dx) {
            int x = cx + dx, y = cy + dy;
            if (x < 0 || y < 0 || x >= dim || y >= dim) continue;
            int dist = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
            bool dark = (dist != 2 && dist != 4);
            qr_set_func(mod, isfunc, dim, x, y, dark);
        }
    }
}

static void qr_draw_align(uint8_t *mod, uint8_t *isfunc, int dim, int cx, int cy) {
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            int dist = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
            qr_set_func(mod, isfunc, dim, cx + dx, cy + dy, dist != 1);
        }
    }
}

static void qr_draw_format_bits(uint8_t *mod, uint8_t *isfunc, int dim, int mask) {
    /* ECC Level L = 01 */
    int data = (1 << 3) | mask;
    int rem = data;
    for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = ((data << 10) | rem) ^ 0x5412;

    for (int i = 0; i <= 5; ++i) qr_set_func(mod, isfunc, dim, 8, i, ((bits >> i) & 1) != 0);
    qr_set_func(mod, isfunc, dim, 8, 7, ((bits >> 6) & 1) != 0);
    qr_set_func(mod, isfunc, dim, 8, 8, ((bits >> 7) & 1) != 0);
    qr_set_func(mod, isfunc, dim, 7, 8, ((bits >> 8) & 1) != 0);
    for (int i = 9; i < 15; ++i) qr_set_func(mod, isfunc, dim, 14 - i, 8, ((bits >> i) & 1) != 0);

    for (int i = 0; i < 8; ++i) qr_set_func(mod, isfunc, dim, dim - 1 - i, 8, ((bits >> i) & 1) != 0);
    for (int i = 8; i < 15; ++i) qr_set_func(mod, isfunc, dim, 8, dim - 15 + i, ((bits >> i) & 1) != 0);
    qr_set_func(mod, isfunc, dim, 8, dim - 8, true);
}

int continuity_qr_encode_bytes(const uint8_t *data,
                               size_t len,
                               uint8_t modules_out[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE]) {
    if (!data || len == 0U || len > 154U || !modules_out) return -1;

    const int ver = (len <= 106U) ? 5 : 7;
    const int dim = (ver == 5) ? 37 : 45;
    const size_t total_data_cw = (ver == 5) ? 108U : 156U;

    /* 1. Pack Byte-Mode bitstream: 0100 (4b) + len (8b) + bytes + 0000 terminator + pad 0xEC/0x11 */
    uint8_t data_cw[156];
    memset(data_cw, 0, sizeof(data_cw));
    size_t bit_len = 0U;
    #define APPEND_BITS(val, nbits) do { \
        for (int _b = (int)(nbits) - 1; _b >= 0; --_b) { \
            if (((val) >> _b) & 1U) data_cw[bit_len >> 3U] |= (uint8_t)(0x80U >> (bit_len & 7U)); \
            ++bit_len; \
        } \
    } while (0)

    APPEND_BITS(0x4U, 4);
    APPEND_BITS((uint32_t)len, 8);
    for (size_t i = 0; i < len; ++i) APPEND_BITS(data[i], 8);
    size_t cap_bits = total_data_cw * 8U;
    size_t term = cap_bits - bit_len < 4U ? cap_bits - bit_len : 4U;
    APPEND_BITS(0U, term);
    while ((bit_len & 7U) != 0U) APPEND_BITS(0U, 1);
    for (uint8_t pad = 0xECU; (bit_len >> 3U) < total_data_cw; pad ^= (0xECU ^ 0x11U)) {
        APPEND_BITS(pad, 8);
    }
    #undef APPEND_BITS

    /* 2. Reed-Solomon Error Correction & Block Interleaving */
    uint8_t all_cw[196];
    size_t all_cw_len = 0U;
    if (ver == 5) {
        uint8_t ec[26];
        rs_compute_ec(data_cw, 108U, ec, 26U);
        memcpy(all_cw, data_cw, 108U);
        memcpy(all_cw + 108U, ec, 26U);
        all_cw_len = 134U;
    } else {
        /* Version 7-L: 2 blocks of 78 data + 20 EC codewords */
        uint8_t ec0[20], ec1[20];
        rs_compute_ec(data_cw, 78U, ec0, 20U);
        rs_compute_ec(data_cw + 78U, 78U, ec1, 20U);
        for (size_t i = 0; i < 78U; ++i) {
            all_cw[all_cw_len++] = data_cw[i];
            all_cw[all_cw_len++] = data_cw[78U + i];
        }
        for (size_t i = 0; i < 20U; ++i) {
            all_cw[all_cw_len++] = ec0[i];
            all_cw[all_cw_len++] = ec1[i];
        }
    }

    /* 3. Draw Function Patterns */
    uint8_t mod[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE];
    uint8_t isfunc[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE];
    memset(mod, 0, sizeof(mod));
    memset(isfunc, 0, sizeof(isfunc));

    for (int i = 0; i < dim; ++i) {
        qr_set_func(mod, isfunc, dim, 6, i, (i % 2) == 0);
        qr_set_func(mod, isfunc, dim, i, 6, (i % 2) == 0);
    }
    qr_draw_finder(mod, isfunc, dim, 3, 3);
    qr_draw_finder(mod, isfunc, dim, dim - 4, 3);
    qr_draw_finder(mod, isfunc, dim, 3, dim - 4);

    if (ver == 5) {
        qr_draw_align(mod, isfunc, dim, 30, 30);
    } else {
        static const int pos7[3] = {6, 22, 38};
        for (int ay = 0; ay < 3; ++ay) {
            for (int ax = 0; ax < 3; ++ax) {
                if ((ax == 0 && ay == 0) || (ax == 0 && ay == 2) || (ax == 2 && ay == 0)) continue;
                qr_draw_align(mod, isfunc, dim, pos7[ax], pos7[ay]);
            }
        }
        /* Version 7 BCH(18,6) = 0x07C94 */
        const uint32_t vbits = 0x07C94U;
        for (int i = 0; i < 18; ++i) {
            bool dark = ((vbits >> i) & 1U) != 0U;
            int a = dim - 11 + (i % 3);
            int b = i / 3;
            qr_set_func(mod, isfunc, dim, a, b, dark);
            qr_set_func(mod, isfunc, dim, b, a, dark);
        }
    }
    qr_draw_format_bits(mod, isfunc, dim, 0);

    /* 4. Zigzag Data Placement */
    size_t bit_idx = 0U;
    size_t total_bits = all_cw_len * 8U;
    for (int right = dim - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < dim; ++vert) {
            for (int j = 0; j < 2; ++j) {
                int x = right - j;
                bool upward = (((right + 1) & 2) == 0);
                int y = upward ? (dim - 1 - vert) : vert;
                if (!isfunc[y * dim + x] && bit_idx < total_bits) {
                    bool dark = ((all_cw[bit_idx >> 3U] >> (7U - (bit_idx & 7U))) & 1U) != 0U;
                    mod[y * dim + x] = dark ? 1U : 0U;
                    ++bit_idx;
                }
            }
        }
    }

    /* 5. Apply Mask 0 ((x + y) % 2 == 0) and finalize Format Bits */
    for (int y = 0; y < dim; ++y) {
        for (int x = 0; x < dim; ++x) {
            if (!isfunc[y * dim + x] && ((x + y) % 2 == 0)) {
                mod[y * dim + x] ^= 1U;
            }
        }
    }
    qr_draw_format_bits(mod, isfunc, dim, 0);

    memset(modules_out, 0, CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE);
    memcpy(modules_out, mod, (size_t)(dim * dim));
    return dim;
}

int continuity_qr_render_svg(const uint8_t *modules, int dim, char *svg_out, size_t svg_cap) {
    if (!modules || (dim != 37 && dim != 45) || !svg_out || svg_cap < 1024U) return -1;
    const int border = 4;
    const int view = dim + border * 2;
    int n = snprintf(svg_out, svg_cap,
                     "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %d %d\" shape-rendering=\"crispEdges\">"
                     "<rect width=\"100%%\" height=\"100%%\" fill=\"#ffffff\"/><path fill=\"#000000\" d=\"",
                     view, view);
    if (n < 0 || (size_t)n >= svg_cap) return -1;
    size_t used = (size_t)n;
    for (int y = 0; y < dim; ++y) {
        for (int x = 0; x < dim; ++x) {
            if (modules[y * dim + x]) {
                n = snprintf(svg_out + used, svg_cap - used, "M%d,%dh1v1h-1z", x + border, y + border);
                if (n < 0 || used + (size_t)n + 16U >= svg_cap) return -1;
                used += (size_t)n;
            }
        }
    }
    n = snprintf(svg_out + used, svg_cap - used, "\"/></svg>");
    if (n < 0 || used + (size_t)n >= svg_cap) return -1;
    return 0;
}

int continuity_qr_render_utf8(const uint8_t *modules, int dim, FILE *out) {
    if (!modules || (dim != 37 && dim != 45) || !out) return -1;
    const int border = 2;
    for (int y = -border; y < dim + border; y += 2) {
        fputs("  ", out);
        for (int x = -border; x < dim + border; ++x) {
            bool top = (x >= 0 && x < dim && y >= 0 && y < dim) ? (modules[y * dim + x] != 0U) : false;
            bool bot = (x >= 0 && x < dim && (y + 1) >= 0 && (y + 1) < dim)
                           ? (modules[(y + 1) * dim + x] != 0U)
                           : false;
            /* Light background quiet zone for universal camera contrast */
            if (!top && !bot) fputs("\xE2\x96\x88", out);      /* full block light */
            else if (!top && bot) fputs("\xE2\x96\x80", out);  /* upper half light */
            else if (top && !bot) fputs("\xE2\x96\x84", out);  /* lower half light */
            else fputc(' ', out);                              /* both dark */
        }
        fputc('\n', out);
    }
    return ferror(out) ? -1 : 0;
}

/* ---- Granular Per-Peer Capability Grants Persistence (mode 0600 atomic) ---- */
static void pg_json_escape(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; ++p) {
        if (*p == '"' || *p == '\\') { fputc('\\', out); fputc((int)*p, out); }
        else if (*p >= 0x20U) fputc((int)*p, out);
    }
    fputc('"', out);
}

static int pg_mkdir_private(const char *dir) {
#if defined(_WIN32)
    return (_mkdir(dir) == 0 || GetLastError() == ERROR_ALREADY_EXISTS) ? 0 : -1;
#else
    struct stat st;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    return mkdir(dir, 0700);
#endif
}

static char *pg_read_file(const char *path, size_t *len_out) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || sz > 262144L || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1U);
    if (!buf) { fclose(fp); return NULL; }
    size_t rd = sz > 0 ? fread(buf, 1U, (size_t)sz, fp) : 0U;
    fclose(fp);
    buf[rd] = '\0';
    if (len_out) *len_out = rd;
    return buf;
}

/* Lightweight strict parser for our canonical capability-grants.json format */
static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    return p;
}

static const char *parse_qstr(const char *p, char *out, size_t cap) {
    p = skip_ws(p);
    if (*p != '"') return NULL;
    ++p;
    size_t o = 0U;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) ++p;
        if (o + 1U < cap) out[o++] = *p;
        ++p;
    }
    if (*p != '"') return NULL;
    out[o] = '\0';
    return p + 1;
}

static const char *parse_u64_json(const char *p, uint64_t *out) {
    p = skip_ws(p);
    if (!isdigit((unsigned char)*p)) return NULL;
    char *end = NULL;
    *out = (uint64_t)strtoull(p, &end, 10);
    return end;
}

int continuity_grants_load(const char *state_dir, continuity_grants_store *out) {
    if (!state_dir || !out) return -1;
    memset(out, 0, sizeof(*out));
    char path[2048];
    snprintf(path, sizeof(path), "%s/%s", state_dir, GRANTS_FILENAME);
    size_t len = 0U;
    char *raw = pg_read_file(path, &len);
    if (!raw) return 0; /* Empty store when not yet created */

    if (!strstr(raw, "\"synapse.continuity.capability-grants/v1\"")) {
        free(raw);
        return -1;
    }
    const char *p = strstr(raw, "\"peers\"");
    if (!p) { free(raw); return 0; }
    p = strchr(p, '[');
    if (!p) { free(raw); return -1; }
    ++p;

    while (*p) {
        p = skip_ws(p);
        if (*p == ']') break;
        if (*p == ',') { ++p; continue; }
        if (*p != '{') { free(raw); return -1; }
        const char *obj_end = strchr(p, ']'); /* scopes object ends before next peer or root ] */
        (void)obj_end;

        /* Find peerId */
        const char *pid_k = strstr(p, "\"peerId\"");
        if (!pid_k) break;
        const char *colon = strchr(pid_k + 8, ':');
        if (!colon) { free(raw); return -1; }
        continuity_peer_grants pg;
        memset(&pg, 0, sizeof(pg));
        for (int s = 0; s < (int)CONTINUITY_SCOPE_COUNT; ++s) {
            pg.scopes[s].allowed = continuity_grant_scope_default_on_pair((continuity_grant_scope)s);
        }
        const char *after_pid = parse_qstr(colon + 1, pg.peer_id, sizeof(pg.peer_id));
        if (!after_pid || !pg_valid_peer_id(pg.peer_id)) { free(raw); return -1; }

        const char *sc_k = strstr(after_pid, "\"grants\"");
        if (!sc_k) { free(raw); return -1; }
        const char *sc_open = strchr(sc_k, '{');
        if (!sc_open) { free(raw); return -1; }
        /* Find matching closing brace of "grants": { ... } (depth 2: grant map -> scope obj) */
        int depth = 0;
        const char *q = sc_open;
        while (*q) {
            if (*q == '{') ++depth;
            else if (*q == '}') { --depth; if (depth == 0) break; }
            ++q;
        }
        if (*q != '}') { free(raw); return -1; }
        const char *sc_close = q;

        for (int s = 0; s < (int)CONTINUITY_SCOPE_COUNT; ++s) {
            char needle[40];
            snprintf(needle, sizeof(needle), "\"%s\"", SCOPE_NAMES[s]);
            const char * found = strstr(sc_open, needle);
            if (found && found < sc_close) {
                const char *sub_open = strchr(found, '{');
                const char *sub_close = sub_open ? strchr(sub_open, '}') : NULL;
                if (sub_open && sub_close && sub_close < sc_close) {
                    const char *ak = strstr(sub_open, "\"allowed\"");
                    if (ak && ak < sub_close) {
                        const char *ac = strchr(ak, ':');
                        if (ac && ac < sub_close) {
                            ac = skip_ws(ac + 1);
                            pg.scopes[s].allowed = (strncmp(ac, "true", 4) == 0);
                        }
                    }
                    const char *xk = strstr(sub_open, "\"explicit\"");
                    if (xk && xk < sub_close) {
                        const char *xc = strchr(xk, ':');
                        if (xc && xc < sub_close) {
                            xc = skip_ws(xc + 1);
                            pg.scopes[s].explicit_set = (strncmp(xc, "true", 4) == 0);
                        }
                    }
                    const char *ek = strstr(sub_open, "\"expiresAt\"");
                    if (ek && ek < sub_close) {
                        const char *ec = strchr(ek, ':');
                        if (ec && ec < sub_close) (void)parse_u64_json(ec + 1, &pg.scopes[s].expires_at);
                    }
                    const char *uk = strstr(sub_open, "\"updatedAt\"");
                    if (uk && uk < sub_close) {
                        const char *uc = strchr(uk, ':');
                        if (uc && uc < sub_close) (void)parse_u64_json(uc + 1, &pg.scopes[s].updated_at);
                    }
                }
            }
        }
        if (out->count < CONTINUITY_MAX_GRANT_PEERS) {
            out->peers[out->count++] = pg;
        }
        const char *peer_close = strchr(sc_close + 1, '}');
        if (!peer_close) break;
        p = peer_close + 1;
    }

    free(raw);
    return 0;
}

int continuity_grants_save(const char *state_dir, const continuity_grants_store *store) {
    if (!state_dir || !store) return -1;
    (void)pg_mkdir_private(state_dir);
    char tmp_path[2048], dst_path[2048];
    snprintf(dst_path, sizeof(dst_path), "%s/%s", state_dir, GRANTS_FILENAME);
#if defined(_WIN32)
    unsigned long tmp_pid = (unsigned long)GetCurrentProcessId();
#else
    unsigned long tmp_pid = (unsigned long)getpid();
#endif
    snprintf(tmp_path, sizeof(tmp_path), "%s/.%s.tmp.%lu.%lu",
             state_dir, GRANTS_FILENAME, tmp_pid, (unsigned long)time(NULL));

#if defined(_WIN32)
    FILE *fp = fopen(tmp_path, "wb");
#else
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    FILE *fp = fdopen(fd, "wb");
    if (!fp) { close(fd); unlink(tmp_path); return -1; }
#endif
    if (!fp) return -1;

    int rc = continuity_grants_write_json(fp, store, NULL, 0U);
    fflush(fp);
#if !defined(_WIN32)
    (void)fsync(fileno(fp));
#endif
    fclose(fp);
    if (rc != 0) {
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

static continuity_peer_grants *find_or_add_peer_grants(continuity_grants_store *store,
                                                       const char *peer_id,
                                                       uint64_t now_epoch) {
    for (size_t i = 0; i < store->count; ++i) {
        if (strcmp(store->peers[i].peer_id, peer_id) == 0) return &store->peers[i];
    }
    if (store->count >= CONTINUITY_MAX_GRANT_PEERS) return NULL;
    continuity_peer_grants *pg = &store->peers[store->count++];
    memset(pg, 0, sizeof(*pg));
    snprintf(pg->peer_id, sizeof(pg->peer_id), "%s", peer_id);
    for (int s = 0; s < (int)CONTINUITY_SCOPE_COUNT; ++s) {
        pg->scopes[s].allowed = continuity_grant_scope_default_on_pair((continuity_grant_scope)s);
        pg->scopes[s].expires_at = 0U;
        pg->scopes[s].updated_at = now_epoch;
    }
    return pg;
}

int continuity_grants_init_peer_defaults(const char *state_dir,
                                         const char *peer_id,
                                         uint64_t now_epoch) {
    if (!state_dir || !pg_valid_peer_id(peer_id)) return -1;
    continuity_grants_store store;
    if (continuity_grants_load(state_dir, &store) != 0) return -1;
    for (size_t i = 0; i < store.count; ++i) {
        if (strcmp(store.peers[i].peer_id, peer_id) == 0) return 0; /* Preserve existing */
    }
    uint64_t ts = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    if (!find_or_add_peer_grants(&store, peer_id, ts)) return -1;
    return continuity_grants_save(state_dir, &store);
}

int continuity_grants_set(const char *state_dir,
                          const char *peer_id,
                          continuity_grant_scope scope,
                          bool allowed,
                          uint64_t ttl_seconds,
                          uint64_t now_epoch) {
    if (!state_dir || !pg_valid_peer_id(peer_id) ||
        (int)scope < 0 || scope >= CONTINUITY_SCOPE_COUNT) return -1;
    continuity_grants_store store;
    if (continuity_grants_load(state_dir, &store) != 0) return -1;
    uint64_t ts = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    continuity_peer_grants *pg = find_or_add_peer_grants(&store, peer_id, ts);
    if (!pg) return -1;
    pg->scopes[scope].allowed = allowed;
    pg->scopes[scope].explicit_set = true;
    pg->scopes[scope].expires_at = (allowed && ttl_seconds > 0U) ? (ts + ttl_seconds) : 0U;
    pg->scopes[scope].updated_at = ts;
    return continuity_grants_save(state_dir, &store);
}

int continuity_grants_revoke_all(const char *state_dir,
                                 const char *peer_id,
                                 uint64_t now_epoch) {
    if (!state_dir || !pg_valid_peer_id(peer_id)) return -1;
    continuity_grants_store store;
    if (continuity_grants_load(state_dir, &store) != 0) return -1;
    uint64_t ts = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    continuity_peer_grants *pg = find_or_add_peer_grants(&store, peer_id, ts);
    if (!pg) return -1;
    for (int s = 0; s < (int)CONTINUITY_SCOPE_COUNT; ++s) {
        pg->scopes[s].allowed = false;
        pg->scopes[s].explicit_set = true;
        pg->scopes[s].expires_at = 0U;
        pg->scopes[s].updated_at = ts;
    }
    return continuity_grants_save(state_dir, &store);
}

bool continuity_grants_check(const char *state_dir,
                             const char *peer_id,
                             continuity_grant_scope scope,
                             uint64_t now_epoch,
                             const char **reason_out) {
    if (!state_dir || !pg_valid_peer_id(peer_id) ||
        (int)scope < 0 || scope >= CONTINUITY_SCOPE_COUNT) {
        if (reason_out) *reason_out = "invalid-grant-query";
        return false;
    }
    continuity_grants_store store;
    if (continuity_grants_load(state_dir, &store) != 0) {
        if (reason_out) *reason_out = "grant-store-corrupt";
        return false;
    }
    uint64_t ts = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    for (size_t i = 0; i < store.count; ++i) {
        if (strcmp(store.peers[i].peer_id, peer_id) == 0) {
            const continuity_scope_grant *g = &store.peers[i].scopes[scope];
            if (!g->allowed) {
                if (reason_out) *reason_out = "capability-denied-by-user";
                return false;
            }
            if (g->expires_at > 0U && ts >= g->expires_at) {
                if (reason_out) *reason_out = "capability-grant-expired";
                return false;
            }
            if (reason_out) *reason_out = "authorized";
            return true;
        }
    }
    bool def = continuity_grant_scope_default_on_pair(scope);
    if (reason_out) *reason_out = def ? "authorized-default" : "explicit-grant-required";
    return def;
}

bool continuity_grants_explicitly_denied(const char *state_dir,
                                         const char *peer_id,
                                         continuity_grant_scope scope,
                                         uint64_t now_epoch) {
    if (!state_dir || !pg_valid_peer_id(peer_id) ||
        (int)scope < 0 || scope >= CONTINUITY_SCOPE_COUNT) return true;
    continuity_grants_store store;
    if (continuity_grants_load(state_dir, &store) != 0) return true; /* fail closed */
    uint64_t ts = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    for (size_t i = 0; i < store.count; ++i) {
        if (strcmp(store.peers[i].peer_id, peer_id) != 0) continue;
        const continuity_scope_grant *g = &store.peers[i].scopes[scope];
        if (!g->explicit_set) return false;
        if (!g->allowed) return true;
        if (g->expires_at > 0U && ts >= g->expires_at) return true;
        return false;
    }
    return false;
}

bool continuity_grant_scope_for_mime(const char *mime,
                                     bool has_file_name,
                                     continuity_grant_scope *out) {
    if (!out) return false;
    const char *m = mime ? mime : "";
    if (strcmp(m, "application/x-synapse-device+v1") == 0) return false;
    if (strcmp(m, "application/x-synapse-message+v1") == 0) { *out = CONTINUITY_SCOPE_CLIPBOARD; return true; }
    if (strcmp(m, "application/x-synapse-media+v1") == 0) { *out = CONTINUITY_SCOPE_MEDIA; return true; }
    if (strcmp(m, "application/x-synapse-ring+v1") == 0) { *out = CONTINUITY_SCOPE_RING; return true; }
    if (strcmp(m, "application/x-synapse-handoff+v1") == 0 ||
        strcmp(m, "application/x-synapse-activity-handoff+v2") == 0) {
        *out = CONTINUITY_SCOPE_HANDOFF;
        return true;
    }
    if (strcmp(m, "application/x-synapse-file-stream+v2") == 0) {
        *out = CONTINUITY_SCOPE_FILES;
        return true;
    }
    if (strcmp(m, "application/x-synapse-clipboard-sync+v2") == 0) {
        *out = CONTINUITY_SCOPE_CLIPBOARD_SYNC;
        return true;
    }
    if (strcmp(m, "application/x-synapse-input-stream+v1") == 0) { *out = CONTINUITY_SCOPE_INPUT; return true; }
    if (has_file_name) { *out = CONTINUITY_SCOPE_FILES; return true; }
    if (strncmp(m, "text/", 5) == 0 || strncmp(m, "image/", 6) == 0) {
        *out = CONTINUITY_SCOPE_CLIPBOARD;
        return true;
    }
    *out = CONTINUITY_SCOPE_FILES;
    return true;
}

int continuity_grants_write_json(FILE *out,
                                 const continuity_grants_store *store,
                                 const char *filter_peer_id,
                                 uint64_t now_epoch) {
    if (!out || !store) return -1;
    uint64_t ts = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    fputs("{\"schema\":\"" CONTINUITY_GRANTS_SCHEMA "\",\"peers\":[", out);
    bool first_peer = true;
    for (size_t i = 0; i < store->count; ++i) {
        const continuity_peer_grants *pg = &store->peers[i];
        if (filter_peer_id && filter_peer_id[0] && strcmp(pg->peer_id, filter_peer_id) != 0) {
            continue;
        }
        if (!first_peer) fputc(',', out);
        first_peer = false;
        fputs("{\"peerId\":", out);
        pg_json_escape(out, pg->peer_id);
        fputs(",\"grants\":{", out);
        for (int s = 0; s < (int)CONTINUITY_SCOPE_COUNT; ++s) {
            if (s > 0) fputc(',', out);
            const continuity_scope_grant *g = &pg->scopes[s];
            bool expired = (g->expires_at > 0U && now_epoch > 0U && ts >= g->expires_at);
            bool effective = g->allowed && !expired;
            pg_json_escape(out, SCOPE_NAMES[s]);
            fprintf(out,
                    ":{\"allowed\":%s,\"effective\":%s,\"explicit\":%s,\"expiresAt\":%" PRIu64 ",\"updatedAt\":%" PRIu64 "}",
                    g->allowed ? "true" : "false",
                    effective ? "true" : "false",
                    g->explicit_set ? "true" : "false",
                    g->expires_at,
                    g->updated_at);
        }
        fputs("}}", out);
    }
    fputs("]}\n", out);
    return ferror(out) ? -1 : 0;
}

int continuity_grants_write_text(FILE *out,
                                 const continuity_grants_store *store,
                                 const char *filter_peer_id,
                                 uint64_t now_epoch) {
    if (!out || !store) return -1;
    uint64_t ts = now_epoch > 0U ? now_epoch : (uint64_t)time(NULL);
    fprintf(out, "capability grants (%zu peers):\n", store->count);
    for (size_t i = 0; i < store->count; ++i) {
        const continuity_peer_grants *pg = &store->peers[i];
        if (filter_peer_id && filter_peer_id[0] && strcmp(pg->peer_id, filter_peer_id) != 0) continue;
        fprintf(out, "  %s:\n", pg->peer_id);
        for (int s = 0; s < (int)CONTINUITY_SCOPE_COUNT; ++s) {
            const continuity_scope_grant *g = &pg->scopes[s];
            bool exp = (g->expires_at > 0U && ts >= g->expires_at);
            fprintf(out, "    %-16s %s (expiresAt=%" PRIu64 ")\n",
                    SCOPE_NAMES[s],
                    (!g->allowed) ? "denied" : (exp ? "expired" : "allowed"),
                    g->expires_at);
        }
    }
    return ferror(out) ? -1 : 0;
}
