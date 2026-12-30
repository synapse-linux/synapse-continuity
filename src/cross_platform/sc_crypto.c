// SPDX-License-Identifier: MIT
// Cross-platform C17 cryptographic implementation for Synapse Continuity (SYC4).
// Implements FIPS 180-4 SHA-256 & SHA-512, RFC 2104/5869 HMAC/HKDF-SHA256,
// RFC 7748 X25519, RFC 8032 Ed25519, RFC 8439 ChaCha20-Poly1305 IETF AEAD,
// and OS CSPRNG (Windows BCryptGenRandom, macOS arc4random_buf, Linux /dev/urandom).

#include "sc_crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <stdlib.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#if defined(SC_USE_OPENSSL)
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#endif

void sc_secure_zero(void *ptr, size_t len) {
    if (!ptr || len == 0U) return;
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0U;
    }
}

bool sc_random_bytes(uint8_t *out, size_t len) {
    if (!out && len > 0U) return false;
    if (len == 0U) return true;
#if defined(SC_USE_OPENSSL)
    return RAND_bytes(out, (int)len) == 1;
#elif defined(_WIN32)
    return BCryptGenRandom(NULL, out, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__APPLE__)
    arc4random_buf(out, len);
    return true;
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    size_t got = 0U;
    while (got < len) {
        ssize_t n = read(fd, out + got, len - got);
        if (n <= 0) {
            close(fd);
            return false;
        }
        got += (size_t)n;
    }
    close(fd);
    return true;
#endif
}

/* =========================================================================
 * 1. SHA-256 (FIPS 180-4) & HMAC/HKDF-SHA256 (RFC 2104 / RFC 5869)
 * ========================================================================= */

static uint32_t rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32U - n));
}

static uint32_t load_be32(const uint8_t p[4]) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void store_be32(uint8_t p[4], uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static const uint32_t k_sha256[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static void sha256_block(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = load_be32(block + i * 4);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k_sha256[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    sc_secure_zero(w, sizeof(w));
}

void sc_sha256_init(sc_sha256_ctx *ctx) {
    ctx->state[0] = 0x6a09e667U; ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U; ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU; ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU; ctx->state[7] = 0x5be0cd19U;
    ctx->count = 0U;
}

void sc_sha256_update(sc_sha256_ctx *ctx, const void *data, size_t len) {
    if (!ctx || (!data && len > 0U)) return;
    const uint8_t *p = (const uint8_t *)data;
    size_t idx = (size_t)(ctx->count & 63U);
    ctx->count += len;
    if (idx > 0U && idx + len >= 64U) {
        size_t take = 64U - idx;
        memcpy(ctx->buf + idx, p, take);
        sha256_block(ctx->state, ctx->buf);
        p += take;
        len -= take;
        idx = 0U;
    }
    while (len >= 64U) {
        sha256_block(ctx->state, p);
        p += 64U;
        len -= 64U;
    }
    if (len > 0U) {
        memcpy(ctx->buf + idx, p, len);
    }
}

void sc_sha256_final(sc_sha256_ctx *ctx, uint8_t out[32]) {
    uint64_t bits = ctx->count * 8U;
    uint8_t pad = 0x80U;
    sc_sha256_update(ctx, &pad, 1U);
    pad = 0x00U;
    while ((ctx->count & 63U) != 56U) {
        sc_sha256_update(ctx, &pad, 1U);
    }
    uint8_t len_be[8];
    store_be32(len_be, (uint32_t)(bits >> 32));
    store_be32(len_be + 4, (uint32_t)(bits & 0xFFFFFFFFU));
    sc_sha256_update(ctx, len_be, 8U);
    for (int i = 0; i < 8; ++i) {
        store_be32(out + i * 4, ctx->state[i]);
    }
    sc_secure_zero(ctx, sizeof(*ctx));
}

void sc_sha256(const void *data, size_t len, uint8_t out[32]) {
    sc_sha256_ctx ctx;
    sc_sha256_init(&ctx);
    sc_sha256_update(&ctx, data, len);
    sc_sha256_final(&ctx, out);
}

void sc_hmac_sha256(const uint8_t *key, size_t key_len,
                    const void *data, size_t data_len,
                    uint8_t out[32]) {
    uint8_t k_block[64];
    memset(k_block, 0, sizeof(k_block));
    if (key_len > 64U) {
        sc_sha256(key, key_len, k_block);
    } else if (key && key_len > 0U) {
        memcpy(k_block, key, key_len);
    }
    uint8_t ipad[64], opad[64];
    for (size_t i = 0; i < 64U; ++i) {
        ipad[i] = (uint8_t)(k_block[i] ^ 0x36U);
        opad[i] = (uint8_t)(k_block[i] ^ 0x5cU);
    }
    uint8_t inner[32];
    sc_sha256_ctx ctx;
    sc_sha256_init(&ctx);
    sc_sha256_update(&ctx, ipad, 64U);
    sc_sha256_update(&ctx, data, data_len);
    sc_sha256_final(&ctx, inner);

    sc_sha256_init(&ctx);
    sc_sha256_update(&ctx, opad, 64U);
    sc_sha256_update(&ctx, inner, 32U);
    sc_sha256_final(&ctx, out);

    sc_secure_zero(k_block, sizeof(k_block));
    sc_secure_zero(ipad, sizeof(ipad));
    sc_secure_zero(opad, sizeof(opad));
    sc_secure_zero(inner, sizeof(inner));
}

bool sc_hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                    const uint8_t *salt, size_t salt_len,
                    const uint8_t *info, size_t info_len,
                    uint8_t *okm, size_t okm_len) {
    if (!ikm || !okm || okm_len == 0U || okm_len > 255U * 32U) return false;
#if defined(SC_USE_OPENSSL)
    EVP_KDF *kdf = EVP_KDF_fetch(NULL, "HKDF", NULL);
    if (!kdf) return false;
    EVP_KDF_CTX *kctx = EVP_KDF_CTX_new(kdf);
    EVP_KDF_free(kdf);
    if (!kctx) return false;
    OSSL_PARAM params[5];
    params[0] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, "SHA256", 0);
    params[1] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, (void *)ikm, ikm_len);
    params[2] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)salt, salt_len);
    params[3] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void *)info, info_len);
    params[4] = OSSL_PARAM_construct_end();
    bool ok = EVP_KDF_derive(kctx, okm, okm_len, params) == 1;
    EVP_KDF_CTX_free(kctx);
    return ok;
#else
    uint8_t zero_salt[32] = {0};
    uint8_t prk[32];
    sc_hmac_sha256(salt ? salt : zero_salt, salt ? salt_len : 32U, ikm, ikm_len, prk);

    uint8_t t_prev[32];
    size_t t_prev_len = 0U;
    size_t generated = 0U;
    uint8_t counter = 1U;
    while (generated < okm_len) {
        uint8_t k_block[64], ipad[64], opad[64], inner[32], t_cur[32];
        memset(k_block, 0, sizeof(k_block));
        memcpy(k_block, prk, 32U);
        for (size_t i = 0; i < 64U; ++i) {
            ipad[i] = (uint8_t)(k_block[i] ^ 0x36U);
            opad[i] = (uint8_t)(k_block[i] ^ 0x5cU);
        }
        sc_sha256_ctx ctx;
        sc_sha256_init(&ctx);
        sc_sha256_update(&ctx, ipad, 64U);
        if (t_prev_len > 0U) sc_sha256_update(&ctx, t_prev, t_prev_len);
        if (info && info_len > 0U) sc_sha256_update(&ctx, info, info_len);
        sc_sha256_update(&ctx, &counter, 1U);
        sc_sha256_final(&ctx, inner);

        sc_sha256_init(&ctx);
        sc_sha256_update(&ctx, opad, 64U);
        sc_sha256_update(&ctx, inner, 32U);
        sc_sha256_final(&ctx, t_cur);

        size_t take = (okm_len - generated < 32U) ? (okm_len - generated) : 32U;
        memcpy(okm + generated, t_cur, take);
        memcpy(t_prev, t_cur, 32U);
        t_prev_len = 32U;
        generated += take;
        counter++;
        sc_secure_zero(k_block, sizeof(k_block));
        sc_secure_zero(ipad, sizeof(ipad));
        sc_secure_zero(opad, sizeof(opad));
        sc_secure_zero(inner, sizeof(inner));
        sc_secure_zero(t_cur, sizeof(t_cur));
    }
    sc_secure_zero(prk, sizeof(prk));
    sc_secure_zero(t_prev, sizeof(t_prev));
    return true;
#endif
}

#if !defined(SC_USE_OPENSSL)

static uint32_t load_le32(const uint8_t p[4]) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store_le32(uint8_t p[4], uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void store_le64(uint8_t p[8], uint64_t v) {
    for (size_t i = 0; i < 8U; ++i) {
        p[i] = (uint8_t)((v >> (8U * i)) & 0xFFU);
    }
}

/* =========================================================================
 * 2. SHA-512 (FIPS 180-4, used by RFC 8032 Ed25519)
 * ========================================================================= */

static uint64_t rotr64(uint64_t x, unsigned n) {
    return (x >> n) | (x << (64U - n));
}

static uint64_t load_be64(const uint8_t p[8]) {
    return ((uint64_t)load_be32(p) << 32) | (uint64_t)load_be32(p + 4);
}

static void store_be64(uint8_t p[8], uint64_t v) {
    store_be32(p, (uint32_t)(v >> 32));
    store_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFULL));
}

static const uint64_t k_sha512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};

typedef struct {
    uint64_t state[8];
    uint64_t count;
    uint8_t buf[128];
} sc_sha512_ctx;

static void sha512_block(uint64_t state[8], const uint8_t block[128]) {
    uint64_t w[80];
    for (int i = 0; i < 16; ++i) w[i] = load_be64(block + i * 8);
    for (int i = 16; i < 80; ++i) {
        uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint64_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 80; ++i) {
        uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        uint64_t ch = (e & f) ^ ((~e) & g);
        uint64_t t1 = h + S1 + ch + k_sha512[i] + w[i];
        uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    sc_secure_zero(w, sizeof(w));
}

static void sha512_init(sc_sha512_ctx *ctx) {
    ctx->state[0] = 0x6a09e667f3bcc908ULL; ctx->state[1] = 0xbb67ae8584caa73bULL;
    ctx->state[2] = 0x3c6ef372fe94f82bULL; ctx->state[3] = 0xa54ff53a5f1d36f1ULL;
    ctx->state[4] = 0x510e527fade682d1ULL; ctx->state[5] = 0x9b05688c2b3e6c1fULL;
    ctx->state[6] = 0x1f83d9abfb41bd6bULL; ctx->state[7] = 0x5be0cd19137e2179ULL;
    ctx->count = 0U;
}

static void sha512_update(sc_sha512_ctx *ctx, const void *data, size_t len) {
    if (!ctx || (!data && len > 0U)) return;
    const uint8_t *p = (const uint8_t *)data;
    size_t idx = (size_t)(ctx->count & 127U);
    ctx->count += len;
    if (idx > 0U && idx + len >= 128U) {
        size_t take = 128U - idx;
        memcpy(ctx->buf + idx, p, take);
        sha512_block(ctx->state, ctx->buf);
        p += take;
        len -= take;
        idx = 0U;
    }
    while (len >= 128U) {
        sha512_block(ctx->state, p);
        p += 128U;
        len -= 128U;
    }
    if (len > 0U) memcpy(ctx->buf + idx, p, len);
}

static void sha512_final(sc_sha512_ctx *ctx, uint8_t out[64]) {
    uint64_t bits_lo = ctx->count * 8U;
    uint64_t bits_hi = ctx->count >> 61U;
    uint8_t pad = 0x80U;
    sha512_update(ctx, &pad, 1U);
    pad = 0x00U;
    while ((ctx->count & 127U) != 112U) sha512_update(ctx, &pad, 1U);
    uint8_t len_be[16];
    store_be64(len_be, bits_hi);
    store_be64(len_be + 8, bits_lo);
    sha512_update(ctx, len_be, 16U);
    for (int i = 0; i < 8; ++i) store_be64(out + i * 8, ctx->state[i]);
    sc_secure_zero(ctx, sizeof(*ctx));
}

static void sha512_once(const void *data, size_t len, uint8_t out[64]) {
    sc_sha512_ctx ctx;
    sha512_init(&ctx);
    sha512_update(&ctx, data, len);
    sha512_final(&ctx, out);
}

/* =========================================================================
 * 3. GF(2^255 - 19), X25519 (RFC 7748), and Ed25519 (RFC 8032)
 * ========================================================================= */

typedef int64_t gf25519[16];

static const gf25519 k_gf0 = {0};
static const gf25519 k_gf1 = {1};
static const gf25519 k_121665 = {0xDB41, 1};
static const gf25519 k_ed_d = {
    0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
    0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203
};
static const gf25519 k_ed_d2 = {
    0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
    0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406
};
static const gf25519 k_ed_bx = {
    0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
    0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169
};
static const gf25519 k_ed_by = {
    0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
    0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666
};
static const gf25519 k_sqrt_m1 = {
    0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
    0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83
};

static void gf_copy(gf25519 o, const gf25519 a) {
    memcpy(o, a, sizeof(gf25519));
}

static void gf_cswap(gf25519 p, gf25519 q, int64_t b) {
    int64_t mask = ~(b - 1);
    for (int i = 0; i < 16; ++i) {
        int64_t t = mask & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void gf_carry(gf25519 o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) & 15] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= (int64_t)((uint64_t)c << 16);
    }
}

static void gf_add(gf25519 o, const gf25519 a, const gf25519 b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

static void gf_sub(gf25519 o, const gf25519 a, const gf25519 b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

static void gf_mul(gf25519 o, const gf25519 a, const gf25519 b) {
    int64_t t[31] = {0};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    gf_carry(o);
    gf_carry(o);
}

static void gf_sqr(gf25519 o, const gf25519 a) {
    gf_mul(o, a, a);
}

static void gf_inv(gf25519 o, const gf25519 in) {
    gf25519 c;
    gf_copy(c, in);
    for (int a = 253; a >= 0; --a) {
        gf_sqr(c, c);
        if (a != 2 && a != 4) gf_mul(c, c, in);
    }
    gf_copy(o, c);
}

static void gf_pow2523(gf25519 o, const gf25519 in) {
    gf25519 c;
    gf_copy(c, in);
    for (int a = 250; a >= 0; --a) {
        gf_sqr(c, c);
        if (a != 1) gf_mul(c, c, in);
    }
    gf_copy(o, c);
}

static void gf_unpack(gf25519 o, const uint8_t n[32]) {
    for (int i = 0; i < 16; ++i) {
        o[i] = (int64_t)n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    }
    o[15] &= 0x7fff;
}

static void gf_pack(uint8_t o[32], const gf25519 n) {
    gf25519 m, t;
    gf_copy(t, n);
    gf_carry(t);
    gf_carry(t);
    gf_carry(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int64_t b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        gf_cswap(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static int gf_neq(const gf25519 a, const gf25519 b) {
    uint8_t c[32], d[32];
    gf_pack(c, a);
    gf_pack(d, b);
    uint8_t diff = 0U;
    for (int i = 0; i < 32; ++i) diff |= (uint8_t)(c[i] ^ d[i]);
    return diff != 0U;
}

static uint8_t gf_par(const gf25519 a) {
    uint8_t d[32];
    gf_pack(d, a);
    return (uint8_t)(d[0] & 1U);
}

static void x25519_raw(uint8_t q[32], const uint8_t n[32], const uint8_t p[32]) {
    uint8_t z[32];
    memcpy(z, n, 32U);
    z[0] &= 248U;
    z[31] = (uint8_t)((z[31] & 127U) | 64U);

    gf25519 x, a, b, c, d, e, f;
    gf_unpack(x, p);
    gf_copy(a, k_gf1);
    gf_copy(b, x);
    gf_copy(c, k_gf0);
    gf_copy(d, k_gf1);

    for (int i = 254; i >= 0; --i) {
        int64_t r = (z[i >> 3] >> (i & 7)) & 1;
        gf_cswap(a, b, r);
        gf_cswap(c, d, r);
        gf_add(e, a, c);
        gf_sub(a, a, c);
        gf_add(c, b, d);
        gf_sub(b, b, d);
        gf_sqr(d, e);
        gf_sqr(f, a);
        gf_mul(a, c, a);
        gf_mul(c, b, e);
        gf_add(e, a, c);
        gf_sub(a, a, c);
        gf_sqr(b, a);
        gf_sub(c, d, f);
        gf_mul(a, c, k_121665);
        gf_add(a, a, d);
        gf_mul(c, c, a);
        gf_mul(a, d, f);
        gf_mul(d, b, x);
        gf_sqr(b, e);
        gf_cswap(a, b, r);
        gf_cswap(c, d, r);
    }
    gf_inv(c, c);
    gf_mul(a, a, c);
    gf_pack(q, a);
    sc_secure_zero(z, sizeof(z));
}

typedef struct {
    gf25519 X, Y, Z, T;
} ed_point;

static void ed_cswap(ed_point *p, ed_point *q, int64_t b) {
    gf_cswap(p->X, q->X, b);
    gf_cswap(p->Y, q->Y, b);
    gf_cswap(p->Z, q->Z, b);
    gf_cswap(p->T, q->T, b);
}

static void ed_add(ed_point *r, const ed_point *p, const ed_point *q) {
    gf25519 a, b, c, d, e, f, g, h, t;
    gf_sub(a, p->Y, p->X);
    gf_sub(t, q->Y, q->X);
    gf_mul(a, a, t);
    gf_add(b, p->Y, p->X);
    gf_add(t, q->Y, q->X);
    gf_mul(b, b, t);
    gf_mul(c, p->T, q->T);
    gf_mul(c, c, k_ed_d2);
    gf_mul(d, p->Z, q->Z);
    gf_add(d, d, d);
    gf_sub(e, b, a);
    gf_sub(f, d, c);
    gf_add(g, d, c);
    gf_add(h, b, a);
    gf_mul(r->X, e, f);
    gf_mul(r->Y, g, h);
    gf_mul(r->T, e, h);
    gf_mul(r->Z, f, g);
}

static void ed_scalarmult(ed_point *p, const ed_point *q, const uint8_t s[32]) {
    ed_point cur = *q;
    gf_copy(p->X, k_gf0);
    gf_copy(p->Y, k_gf1);
    gf_copy(p->Z, k_gf1);
    gf_copy(p->T, k_gf0);
    for (int i = 255; i >= 0; --i) {
        int64_t b = (s[i >> 3] >> (i & 7)) & 1;
        ed_cswap(p, &cur, b);
        ed_add(&cur, &cur, p);
        ed_add(p, p, p);
        ed_cswap(p, &cur, b);
    }
}

static void ed_scalarbase(ed_point *p, const uint8_t s[32]) {
    ed_point B;
    gf_copy(B.X, k_ed_bx);
    gf_copy(B.Y, k_ed_by);
    gf_copy(B.Z, k_gf1);
    gf_mul(B.T, k_ed_bx, k_ed_by);
    ed_scalarmult(p, &B, s);
}

static void ed_pack(uint8_t r[32], const ed_point *p) {
    gf25519 tx, ty, zi;
    gf_inv(zi, p->Z);
    gf_mul(tx, p->X, zi);
    gf_mul(ty, p->Y, zi);
    gf_pack(r, ty);
    r[31] ^= (uint8_t)(gf_par(tx) << 7U);
}

static bool ed_unpack_neg(ed_point *r, const uint8_t p[32]) {
    gf25519 t, chk, num, den, den2, den4, den6, ix;
    gf_copy(r->Z, k_gf1);
    gf_unpack(r->Y, p);
    gf_sqr(num, r->Y);
    gf_mul(den, num, k_ed_d);
    gf_sub(num, num, r->Z);
    gf_add(den, r->Z, den);

    gf_sqr(den2, den);
    gf_sqr(den4, den2);
    gf_mul(den6, den4, den2);
    gf_mul(t, den6, num);
    gf_mul(t, t, den);

    gf_pow2523(t, t);
    gf_mul(t, t, num);
    gf_mul(t, t, den);
    gf_mul(t, t, den);
    gf_mul(r->X, t, den);

    gf_sqr(chk, r->X);
    gf_mul(chk, chk, den);
    if (gf_neq(chk, num)) {
        gf_mul(r->X, r->X, k_sqrt_m1);
    }
    gf_sqr(chk, r->X);
    gf_mul(chk, chk, den);
    if (gf_neq(chk, num)) return false;

    if (gf_par(r->X) == ((p[31] >> 7U) & 1U)) {
        gf_sub(r->X, k_gf0, r->X);
    }
    /* Reject non-canonical x == 0 with negative sign bit */
    if (!gf_neq(r->X, k_gf0) && ((p[31] >> 7U) & 1U) != 0U) return false;

    gf_mul(r->T, r->X, r->Y);
    (void)ix;
    return true;
}

static const uint64_t k_ed_L[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
};

static void ed_modL(uint8_t r[32], int64_t x[64]) {
    for (int i = 63; i >= 32; --i) {
        int64_t carry = 0;
        int j;
        for (j = i - 32; j < i - 12; ++j) {
            x[j] += carry - 16 * x[i] * (int64_t)k_ed_L[j - (i - 32)];
            carry = (x[j] + 128) >> 8;
            x[j] -= (int64_t)((uint64_t)carry << 8);
        }
        x[j] += carry;
        x[i] = 0;
    }
    int64_t carry = 0;
    for (int j = 0; j < 32; ++j) {
        x[j] += carry - (x[31] >> 4) * (int64_t)k_ed_L[j];
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (int j = 0; j < 32; ++j) x[j] -= carry * (int64_t)k_ed_L[j];
    for (int i = 0; i < 32; ++i) {
        x[i + 1] += x[i] >> 8;
        r[i] = (uint8_t)(x[i] & 255);
    }
}

static void ed_reduce64(uint8_t out[32], const uint8_t h[64]) {
    int64_t x[64];
    for (int i = 0; i < 64; ++i) x[i] = h[i];
    ed_modL(out, x);
    sc_secure_zero(x, sizeof(x));
}

static bool ed_scalar_lt_L(const uint8_t s[32]) {
    for (int i = 31; i >= 0; --i) {
        if (s[i] < (uint8_t)k_ed_L[i]) return true;
        if (s[i] > (uint8_t)k_ed_L[i]) return false;
    }
    return false;
}

#endif /* !SC_USE_OPENSSL */

bool sc_x25519_keygen(uint8_t priv_out[32], uint8_t pub_out[32]) {
    if (!priv_out || !pub_out) return false;
#if defined(SC_USE_OPENSSL)
    EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, NULL);
    EVP_PKEY *pkey = NULL;
    if (!kctx || EVP_PKEY_keygen_init(kctx) != 1 || EVP_PKEY_keygen(kctx, &pkey) != 1) {
        if (kctx) EVP_PKEY_CTX_free(kctx);
        return false;
    }
    EVP_PKEY_CTX_free(kctx);
    size_t pl = 32U, ql = 32U;
    bool ok = EVP_PKEY_get_raw_private_key(pkey, priv_out, &pl) == 1 &&
              EVP_PKEY_get_raw_public_key(pkey, pub_out, &ql) == 1 &&
              pl == 32U && ql == 32U;
    EVP_PKEY_free(pkey);
    return ok;
#else
    if (!sc_random_bytes(priv_out, 32U)) return false;
    uint8_t base[32] = {9};
    x25519_raw(pub_out, priv_out, base);
    return true;
#endif
}

bool sc_x25519_derive(const uint8_t local_priv[32],
                      const uint8_t remote_pub[32],
                      uint8_t shared_out[32]) {
    if (!local_priv || !remote_pub || !shared_out) return false;
#if defined(SC_USE_OPENSSL)
    EVP_PKEY *priv = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, local_priv, 32U);
    EVP_PKEY *pub = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, remote_pub, 32U);
    if (!priv || !pub) {
        if (priv) EVP_PKEY_free(priv);
        if (pub) EVP_PKEY_free(pub);
        return false;
    }
    EVP_PKEY_CTX *dctx = EVP_PKEY_CTX_new(priv, NULL);
    size_t slen = 32U;
    bool ok = dctx != NULL &&
              EVP_PKEY_derive_init(dctx) == 1 &&
              EVP_PKEY_derive_set_peer(dctx, pub) == 1 &&
              EVP_PKEY_derive(dctx, shared_out, &slen) == 1 && slen == 32U;
    EVP_PKEY_CTX_free(dctx);
    EVP_PKEY_free(pub);
    EVP_PKEY_free(priv);
    return ok;
#else
    x25519_raw(shared_out, local_priv, remote_pub);
    uint8_t nonzero = 0U;
    for (size_t i = 0; i < 32U; ++i) nonzero |= shared_out[i];
    if (nonzero == 0U) return false;
    return true;
#endif
}

bool sc_ed25519_public_from_seed(const uint8_t seed[32], uint8_t pub_out[32]) {
    if (!seed || !pub_out) return false;
#if defined(SC_USE_OPENSSL)
    EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, 32U);
    if (!pkey) return false;
    size_t ql = 32U;
    bool ok = EVP_PKEY_get_raw_public_key(pkey, pub_out, &ql) == 1 && ql == 32U;
    EVP_PKEY_free(pkey);
    return ok;
#else
    uint8_t d[64];
    sha512_once(seed, 32U, d);
    d[0] &= 248U;
    d[31] = (uint8_t)((d[31] & 63U) | 64U);
    ed_point A;
    ed_scalarbase(&A, d);
    ed_pack(pub_out, &A);
    sc_secure_zero(d, sizeof(d));
    return true;
#endif
}

bool sc_ed25519_keygen(uint8_t seed_out[32], uint8_t pub_out[32]) {
    if (!seed_out || !pub_out) return false;
    if (!sc_random_bytes(seed_out, 32U)) return false;
    return sc_ed25519_public_from_seed(seed_out, pub_out);
}

bool sc_ed25519_sign(const uint8_t seed[32], const uint8_t pub[32],
                     const uint8_t *msg, size_t msg_len,
                     uint8_t sig_out[64]) {
    if (!seed || !pub || (!msg && msg_len > 0U) || !sig_out) return false;
#if defined(SC_USE_OPENSSL)
    (void)pub;
    EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, 32U);
    if (!pkey) return false;
    EVP_MD_CTX *mctx = EVP_MD_CTX_new();
    size_t slen = 64U;
    bool ok = mctx != NULL &&
              EVP_DigestSignInit(mctx, NULL, NULL, NULL, pkey) == 1 &&
              EVP_DigestSign(mctx, sig_out, &slen, msg, msg_len) == 1 &&
              slen == 64U;
    EVP_MD_CTX_free(mctx);
    EVP_PKEY_free(pkey);
    return ok;
#else
    uint8_t d[64], r_hash[64], k_hash[64], r_red[32], k_red[32];
    sha512_once(seed, 32U, d);
    d[0] &= 248U;
    d[31] = (uint8_t)((d[31] & 63U) | 64U);

    sc_sha512_ctx ctx;
    sha512_init(&ctx);
    sha512_update(&ctx, d + 32, 32U);
    if (msg_len > 0U) sha512_update(&ctx, msg, msg_len);
    sha512_final(&ctx, r_hash);
    ed_reduce64(r_red, r_hash);

    ed_point R;
    ed_scalarbase(&R, r_red);
    ed_pack(sig_out, &R);

    sha512_init(&ctx);
    sha512_update(&ctx, sig_out, 32U);
    sha512_update(&ctx, pub, 32U);
    if (msg_len > 0U) sha512_update(&ctx, msg, msg_len);
    sha512_final(&ctx, k_hash);
    ed_reduce64(k_red, k_hash);

    int64_t x[64] = {0};
    for (int i = 0; i < 32; ++i) x[i] = (int64_t)r_red[i];
    for (int i = 0; i < 32; ++i) {
        for (int j = 0; j < 32; ++j) {
            x[i + j] += (int64_t)k_red[i] * (int64_t)d[j];
        }
    }
    ed_modL(sig_out + 32, x);

    sc_secure_zero(d, sizeof(d));
    sc_secure_zero(r_hash, sizeof(r_hash));
    sc_secure_zero(r_red, sizeof(r_red));
    sc_secure_zero(x, sizeof(x));
    return true;
#endif
}

bool sc_ed25519_verify(const uint8_t pub[32],
                       const uint8_t *msg, size_t msg_len,
                       const uint8_t sig[64]) {
    if (!pub || (!msg && msg_len > 0U) || !sig) return false;
#if defined(SC_USE_OPENSSL)
    EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pub, 32U);
    if (!pkey) return false;
    EVP_MD_CTX *mctx = EVP_MD_CTX_new();
    bool ok = mctx != NULL &&
              EVP_DigestVerifyInit(mctx, NULL, NULL, NULL, pkey) == 1 &&
              EVP_DigestVerify(mctx, sig, 64U, msg, msg_len) == 1;
    EVP_MD_CTX_free(mctx);
    EVP_PKEY_free(pkey);
    return ok;
#else
    if (!ed_scalar_lt_L(sig + 32)) return false;
    ed_point negA;
    if (!ed_unpack_neg(&negA, pub)) return false;

    uint8_t k_hash[64], k_red[32];
    sc_sha512_ctx ctx;
    sha512_init(&ctx);
    sha512_update(&ctx, sig, 32U);
    sha512_update(&ctx, pub, 32U);
    if (msg_len > 0U) sha512_update(&ctx, msg, msg_len);
    sha512_final(&ctx, k_hash);
    ed_reduce64(k_red, k_hash);

    ed_point sB, kNegA, R;
    ed_scalarbase(&sB, sig + 32);
    ed_scalarmult(&kNegA, &negA, k_red);
    ed_add(&R, &sB, &kNegA);

    uint8_t check[32];
    ed_pack(check, &R);
    uint8_t diff = 0U;
    for (size_t i = 0; i < 32U; ++i) diff |= (uint8_t)(check[i] ^ sig[i]);
    return diff == 0U;
#endif
}

/* =========================================================================
 * 4. ChaCha20-Poly1305 IETF AEAD (RFC 8439)
 * ========================================================================= */

#if !defined(SC_USE_OPENSSL)

static uint32_t rotl32(uint32_t x, unsigned n) {
    return (x << n) | (x >> (32U - n));
}

#define CHACHA_QR(a, b, c, d) do { \
    (a) += (b); (d) ^= (a); (d) = rotl32((d), 16); \
    (c) += (d); (b) ^= (c); (b) = rotl32((b), 12); \
    (a) += (b); (d) ^= (a); (d) = rotl32((d), 8);  \
    (c) += (d); (b) ^= (c); (b) = rotl32((b), 7);  \
} while (0)

static void chacha20_block(const uint8_t key[32], uint32_t counter,
                           const uint8_t nonce[12], uint8_t out[64]) {
    uint32_t st[16], wk[16];
    st[0] = 0x61707865U;
    st[1] = 0x3320646eU;
    st[2] = 0x79622d32U;
    st[3] = 0x6b206574U;
    for (int i = 0; i < 8; ++i) st[4 + i] = load_le32(key + i * 4);
    st[12] = counter;
    st[13] = load_le32(nonce);
    st[14] = load_le32(nonce + 4);
    st[15] = load_le32(nonce + 8);
    memcpy(wk, st, sizeof(wk));
    for (int i = 0; i < 10; ++i) {
        CHACHA_QR(wk[0], wk[4], wk[8],  wk[12]);
        CHACHA_QR(wk[1], wk[5], wk[9],  wk[13]);
        CHACHA_QR(wk[2], wk[6], wk[10], wk[14]);
        CHACHA_QR(wk[3], wk[7], wk[11], wk[15]);
        CHACHA_QR(wk[0], wk[5], wk[10], wk[15]);
        CHACHA_QR(wk[1], wk[6], wk[11], wk[12]);
        CHACHA_QR(wk[2], wk[7], wk[8],  wk[13]);
        CHACHA_QR(wk[3], wk[4], wk[9],  wk[14]);
    }
    for (int i = 0; i < 16; ++i) store_le32(out + i * 4, wk[i] + st[i]);
    sc_secure_zero(wk, sizeof(wk));
}

static void chacha20_xor(const uint8_t key[32], uint32_t counter,
                         const uint8_t nonce[12], const uint8_t *in,
                         size_t len, uint8_t *out) {
    uint8_t block[64];
    size_t off = 0U;
    while (off < len) {
        chacha20_block(key, counter++, nonce, block);
        size_t take = (len - off < 64U) ? (len - off) : 64U;
        for (size_t i = 0; i < take; ++i) out[off + i] = (uint8_t)(in[off + i] ^ block[i]);
        off += take;
    }
    sc_secure_zero(block, sizeof(block));
}

typedef struct {
    uint32_t r[5];
    uint32_t s[4];
    uint32_t h[5];
} poly1305_state;

static void poly1305_init(poly1305_state *st, const uint8_t key[32]) {
    st->r[0] = (load_le32(key + 0)) & 0x3ffffffU;
    st->r[1] = (load_le32(key + 3) >> 2) & 0x3ffff03U;
    st->r[2] = (load_le32(key + 6) >> 4) & 0x3ffc0ffU;
    st->r[3] = (load_le32(key + 9) >> 6) & 0x3f03fffU;
    st->r[4] = (load_le32(key + 12) >> 8) & 0x00fffffU;
    st->s[0] = load_le32(key + 16);
    st->s[1] = load_le32(key + 20);
    st->s[2] = load_le32(key + 24);
    st->s[3] = load_le32(key + 28);
    memset(st->h, 0, sizeof(st->h));
}

static void poly1305_blocks(poly1305_state *st, const uint8_t *m, size_t bytes) {
    uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
    uint32_t s1 = r1 * 5U, s2 = r2 * 5U, s3 = r3 * 5U, s4 = r4 * 5U;
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];

    while (bytes >= 16U) {
        h0 += (load_le32(m + 0)) & 0x3ffffffU;
        h1 += (load_le32(m + 3) >> 2) & 0x3ffffffU;
        h2 += (load_le32(m + 6) >> 4) & 0x3ffffffU;
        h3 += (load_le32(m + 9) >> 6) & 0x3ffffffU;
        h4 += (load_le32(m + 12) >> 8) | (1U << 24);

        uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
        uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

        uint32_t c;
        c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffffU; d1 += c;
        c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffffU; d2 += c;
        c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffffU; d3 += c;
        c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffffU; d4 += c;
        c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffffU; h0 += c * 5U;
        c = h0 >> 26; h0 &= 0x3ffffffU; h1 += c;

        m += 16U;
        bytes -= 16U;
    }
    st->h[0] = h0; st->h[1] = h1; st->h[2] = h2; st->h[3] = h3; st->h[4] = h4;
}

static void poly1305_feed_padded(poly1305_state *st, const uint8_t *data, size_t len) {
    size_t full = len & ~(size_t)15U;
    if (full > 0U) poly1305_blocks(st, data, full);
    size_t rem = len - full;
    if (rem > 0U) {
        uint8_t blk[16] = {0};
        memcpy(blk, data + full, rem);
        poly1305_blocks(st, blk, 16U);
        sc_secure_zero(blk, sizeof(blk));
    }
}

static void poly1305_final(poly1305_state *st, uint8_t tag[16]) {
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint32_t c;
    c = h1 >> 26; h1 &= 0x3ffffffU; h2 += c;
    c = h2 >> 26; h2 &= 0x3ffffffU; h3 += c;
    c = h3 >> 26; h3 &= 0x3ffffffU; h4 += c;
    c = h4 >> 26; h4 &= 0x3ffffffU; h0 += c * 5U;
    c = h0 >> 26; h0 &= 0x3ffffffU; h1 += c;

    uint32_t g0 = h0 + 5U; c = g0 >> 26; g0 &= 0x3ffffffU;
    uint32_t g1 = h1 + c;  c = g1 >> 26; g1 &= 0x3ffffffU;
    uint32_t g2 = h2 + c;  c = g2 >> 26; g2 &= 0x3ffffffU;
    uint32_t g3 = h3 + c;  c = g3 >> 26; g3 &= 0x3ffffffU;
    uint32_t g4 = h4 + c - (1U << 26);

    uint32_t mask = (g4 >> 31) - 1U;
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0;
    h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3;
    h4 = (h4 & mask) | g4;

    uint32_t w0 = (h0) | (h1 << 26);
    uint32_t w1 = (h1 >> 6) | (h2 << 20);
    uint32_t w2 = (h2 >> 12) | (h3 << 14);
    uint32_t w3 = (h3 >> 18) | (h4 << 8);

    uint64_t f;
    f = (uint64_t)w0 + st->s[0]; w0 = (uint32_t)f;
    f = (uint64_t)w1 + st->s[1] + (f >> 32); w1 = (uint32_t)f;
    f = (uint64_t)w2 + st->s[2] + (f >> 32); w2 = (uint32_t)f;
    f = (uint64_t)w3 + st->s[3] + (f >> 32); w3 = (uint32_t)f;

    store_le32(tag + 0, w0);
    store_le32(tag + 4, w1);
    store_le32(tag + 8, w2);
    store_le32(tag + 12, w3);
    sc_secure_zero(st, sizeof(*st));
}

static void chacha20_poly1305_tag(const uint8_t key[32], const uint8_t nonce[12],
                                  const uint8_t *aad, size_t aad_len,
                                  const uint8_t *ct, size_t ct_len,
                                  uint8_t tag_out[16]) {
    uint8_t otk[64];
    chacha20_block(key, 0U, nonce, otk);
    poly1305_state st;
    poly1305_init(&st, otk);
    sc_secure_zero(otk, sizeof(otk));

    if (aad && aad_len > 0U) poly1305_feed_padded(&st, aad, aad_len);
    if (ct && ct_len > 0U) poly1305_feed_padded(&st, ct, ct_len);

    uint8_t lens[16];
    store_le64(lens, (uint64_t)aad_len);
    store_le64(lens + 8, (uint64_t)ct_len);
    poly1305_blocks(&st, lens, 16U);
    poly1305_final(&st, tag_out);
}

#endif /* !SC_USE_OPENSSL */

bool sc_chacha20_poly1305_seal(const uint8_t key[32],
                               const uint8_t nonce[12],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *plaintext, size_t pt_len,
                               uint8_t *ciphertext_out,
                               uint8_t tag_out[16]) {
    if (!key || !nonce || (!plaintext && pt_len > 0U) ||
        (!ciphertext_out && pt_len > 0U) || !tag_out)
        return false;
#if defined(SC_USE_OPENSSL)
    EVP_CIPHER_CTX *cctx = EVP_CIPHER_CTX_new();
    int outl = 0, finl = 0;
    bool ok = cctx != NULL &&
              EVP_EncryptInit_ex(cctx, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
              EVP_EncryptInit_ex(cctx, NULL, NULL, key, nonce) == 1 &&
              (aad_len == 0U || EVP_EncryptUpdate(cctx, NULL, &outl, aad, (int)aad_len) == 1) &&
              (pt_len == 0U || EVP_EncryptUpdate(cctx, ciphertext_out, &outl, plaintext, (int)pt_len) == 1) &&
              EVP_EncryptFinal_ex(cctx, ciphertext_out ? (ciphertext_out + outl) : NULL, &finl) == 1 &&
              EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_GET_TAG, 16, tag_out) == 1;
    EVP_CIPHER_CTX_free(cctx);
    return ok;
#else
    if (pt_len > 0U) chacha20_xor(key, 1U, nonce, plaintext, pt_len, ciphertext_out);
    chacha20_poly1305_tag(key, nonce, aad, aad_len, ciphertext_out, pt_len, tag_out);
    return true;
#endif
}

bool sc_chacha20_poly1305_open(const uint8_t key[32],
                               const uint8_t nonce[12],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *ciphertext, size_t ct_len,
                               const uint8_t tag[16],
                               uint8_t *plaintext_out) {
    if (!key || !nonce || (!ciphertext && ct_len > 0U) ||
        !tag || (!plaintext_out && ct_len > 0U))
        return false;
#if defined(SC_USE_OPENSSL)
    EVP_CIPHER_CTX *cctx = EVP_CIPHER_CTX_new();
    int outl = 0, finl = 0;
    bool ok = cctx != NULL &&
              EVP_DecryptInit_ex(cctx, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
              EVP_DecryptInit_ex(cctx, NULL, NULL, key, nonce) == 1 &&
              (aad_len == 0U || EVP_DecryptUpdate(cctx, NULL, &outl, aad, (int)aad_len) == 1) &&
              (ct_len == 0U || EVP_DecryptUpdate(cctx, plaintext_out, &outl, ciphertext, (int)ct_len) == 1) &&
              EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_TAG, 16, (void *)tag) == 1 &&
              EVP_DecryptFinal_ex(cctx, plaintext_out ? (plaintext_out + outl) : NULL, &finl) == 1;
    EVP_CIPHER_CTX_free(cctx);
    return ok;
#else
    uint8_t expected[16];
    chacha20_poly1305_tag(key, nonce, aad, aad_len, ciphertext, ct_len, expected);
    uint8_t diff = 0U;
    for (size_t i = 0; i < 16U; ++i) diff |= (uint8_t)(expected[i] ^ tag[i]);
    sc_secure_zero(expected, sizeof(expected));
    if (diff != 0U) return false;
    if (ct_len > 0U) chacha20_xor(key, 1U, nonce, ciphertext, ct_len, plaintext_out);
    return true;
#endif
}

bool sc_crypto_selftest(void) {
    /* 1. RFC 8032 Test Vector 1 (empty message) */
    static const uint8_t tv_seed[32] = {
        0x9d, 0x61, 0xb1, 0x9d, 0xef, 0xfd, 0x5a, 0x60,
        0xba, 0x84, 0x4a, 0xf4, 0x92, 0xec, 0x2c, 0xc4,
        0x44, 0x49, 0xc5, 0x69, 0x7b, 0x32, 0x69, 0x19,
        0x70, 0x3b, 0xac, 0x03, 0x1c, 0xae, 0x7f, 0x60
    };
    static const uint8_t tv_pub[32] = {
        0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7,
        0xd5, 0x4b, 0xfe, 0xd3, 0xc9, 0x64, 0x07, 0x3a,
        0x0e, 0xe1, 0x72, 0xf3, 0xda, 0xa6, 0x23, 0x25,
        0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51, 0x1a
    };
    static const uint8_t tv_sig[64] = {
        0xe5, 0x56, 0x43, 0x00, 0xc3, 0x60, 0xac, 0x72,
        0x90, 0x86, 0xe2, 0xcc, 0x80, 0x6e, 0x82, 0x8a,
        0x84, 0x87, 0x7f, 0x1e, 0xb8, 0xe5, 0xd9, 0x74,
        0xd8, 0x73, 0xe0, 0x65, 0x22, 0x49, 0x01, 0x55,
        0x5f, 0xb8, 0x82, 0x15, 0x90, 0xa3, 0x3b, 0xac,
        0xc6, 0x1e, 0x39, 0x70, 0x1c, 0xf9, 0xb4, 0x6b,
        0xd2, 0x5b, 0xf5, 0xf0, 0x59, 0x5b, 0xbe, 0x24,
        0x65, 0x51, 0x41, 0x43, 0x8e, 0x7a, 0x10, 0x0b
    };
    uint8_t pub[32], sig[64];
    if (!sc_ed25519_public_from_seed(tv_seed, pub) || memcmp(pub, tv_pub, 32U) != 0)
        return false;
    if (!sc_ed25519_sign(tv_seed, pub, NULL, 0U, sig) || memcmp(sig, tv_sig, 64U) != 0)
        return false;
    if (!sc_ed25519_verify(pub, NULL, 0U, sig))
        return false;
    sig[10] ^= 0x01U;
    if (sc_ed25519_verify(pub, NULL, 0U, sig))
        return false;

    /* 2. X25519 ECDH agreement */
    uint8_t a_priv[32], a_pub[32], b_priv[32], b_pub[32], s1[32], s2[32];
    if (!sc_x25519_keygen(a_priv, a_pub) || !sc_x25519_keygen(b_priv, b_pub))
        return false;
    if (!sc_x25519_derive(a_priv, b_pub, s1) || !sc_x25519_derive(b_priv, a_pub, s2))
        return false;
    if (memcmp(s1, s2, 32U) != 0)
        return false;

    /* 3. RFC 8439 Section 2.8.2 ChaCha20-Poly1305 AEAD vector */
    static const uint8_t aead_key[32] = {
        0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x8b,0x8c,0x8d,0x8e,0x8f,
        0x90,0x91,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0x9b,0x9c,0x9d,0x9e,0x9f
    };
    static const uint8_t aead_nonce[12] = {
        0x07,0x00,0x00,0x00, 0x40,0x41,0x42,0x43, 0x44,0x45,0x46,0x47
    };
    static const uint8_t aead_aad[12] = {
        0x50,0x51,0x52,0x53, 0xc0,0xc1,0xc2,0xc3, 0xc4,0xc5,0xc6,0xc7
    };
    static const uint8_t aead_tag_exp[16] = {
        0x1a,0xe1,0x0b,0x59,0x4f,0x09,0xe2,0x6a,0x7e,0x90,0x2e,0xcb,0xd0,0x60,0x06,0x91
    };
    static const char aead_pt[] =
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    const size_t pt_len = sizeof(aead_pt) - 1U;
    uint8_t ct[128], pt_back[128], tag[16];
    if (!sc_chacha20_poly1305_seal(aead_key, aead_nonce, aead_aad, sizeof(aead_aad),
                                   (const uint8_t *)aead_pt, pt_len, ct, tag))
        return false;
    if (memcmp(tag, aead_tag_exp, 16U) != 0)
        return false;
    if (!sc_chacha20_poly1305_open(aead_key, aead_nonce, aead_aad, sizeof(aead_aad),
                                   ct, pt_len, tag, pt_back) ||
        memcmp(pt_back, aead_pt, pt_len) != 0)
        return false;
    ct[0] ^= 0x01U;
    if (sc_chacha20_poly1305_open(aead_key, aead_nonce, aead_aad, sizeof(aead_aad),
                                  ct, pt_len, tag, pt_back))
        return false;

    return true;
}
