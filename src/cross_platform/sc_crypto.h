// SPDX-License-Identifier: MIT
// Cross-platform C17 cryptographic primitives for Synapse Continuity (SYC4 wire protocol).
// Supports OpenSSL libcrypto (SC_USE_OPENSSL) and a zero-dependency first-party MIT C17
// implementation of SHA-256, SHA-512, HKDF-SHA256, X25519 (RFC 7748), Ed25519 (RFC 8032),
// and ChaCha20-Poly1305 AEAD (RFC 8439) for standalone Windows / macOS / Linux builds.
#ifndef SYNAPSE_CONTINUITY_SC_CRYPTO_H
#define SYNAPSE_CONTINUITY_SC_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void sc_secure_zero(void *ptr, size_t len);
bool sc_random_bytes(uint8_t *out, size_t len);

/* SHA-256 (FIPS 180-4) */
typedef struct {
    uint32_t state[8];
    uint64_t count;
    uint8_t buf[64];
} sc_sha256_ctx;

void sc_sha256_init(sc_sha256_ctx *ctx);
void sc_sha256_update(sc_sha256_ctx *ctx, const void *data, size_t len);
void sc_sha256_final(sc_sha256_ctx *ctx, uint8_t out[32]);
void sc_sha256(const void *data, size_t len, uint8_t out[32]);
void sc_hmac_sha256(const uint8_t *key, size_t key_len,
                    const void *data, size_t data_len,
                    uint8_t out[32]);
bool sc_hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                    const uint8_t *salt, size_t salt_len,
                    const uint8_t *info, size_t info_len,
                    uint8_t *okm, size_t okm_len);

/* X25519 ECDH (RFC 7748) */
bool sc_x25519_keygen(uint8_t priv_out[32], uint8_t pub_out[32]);
bool sc_x25519_derive(const uint8_t local_priv[32],
                      const uint8_t remote_pub[32],
                      uint8_t shared_out[32]);

/* Ed25519 Signatures (RFC 8032) */
bool sc_ed25519_public_from_seed(const uint8_t seed[32], uint8_t pub_out[32]);
bool sc_ed25519_keygen(uint8_t seed_out[32], uint8_t pub_out[32]);
bool sc_ed25519_sign(const uint8_t seed[32], const uint8_t pub[32],
                     const uint8_t *msg, size_t msg_len,
                     uint8_t sig_out[64]);
bool sc_ed25519_verify(const uint8_t pub[32],
                       const uint8_t *msg, size_t msg_len,
                       const uint8_t sig[64]);

/* ChaCha20-Poly1305 IETF AEAD (RFC 8439) */
bool sc_chacha20_poly1305_seal(const uint8_t key[32],
                               const uint8_t nonce[12],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *plaintext, size_t pt_len,
                               uint8_t *ciphertext_out,
                               uint8_t tag_out[16]);

bool sc_chacha20_poly1305_open(const uint8_t key[32],
                               const uint8_t nonce[12],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *ciphertext, size_t ct_len,
                               const uint8_t tag[16],
                               uint8_t *plaintext_out);

/* Deterministic RFC vector & AEAD tamper self-test */
bool sc_crypto_selftest(void);

#ifdef __cplusplus
}
#endif

#endif /* SYNAPSE_CONTINUITY_SC_CRYPTO_H */
