// SPDX-License-Identifier: MIT
// Phase 4A: Authenticated encrypted peer transport for Synapse Continuity.
// Handshake: ephemeral X25519 ECDH + mutual Ed25519 transcript signatures +
// trust-store verification + HKDF-SHA256 directional key derivation.
// Record layer: ChaCha20-Poly1305 AEAD with seq64 anti-replay nonce & AAD.

#define _GNU_SOURCE

#include "crypto_channel.h"
#include "file_stream_v2.h"
#include "pairing_grants.h"
#include "synapse/continuity_handoff_sdk.h"
#include "continuity_internal.h"
#include "peer_suite.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <netinet/in.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/memfd.h>
#endif

#define HELLO_MAGIC "SYC4"
#define HELLO_FIXED_LEN (4U + 64U + 32U + 32U + 16U) /* 148 bytes */
#define RECORD_HDR_LEN 12U /* seq(8 BE) + pt_len(4 BE) */

static void set_reason(char *buf, size_t cap, const char *msg) {
    if (buf && cap > 0U) snprintf(buf, cap, "%s", msg);
}

static void put_be32(uint8_t out[4], uint32_t v) {
    out[0] = (uint8_t)((v >> 24) & 0xFFU);
    out[1] = (uint8_t)((v >> 16) & 0xFFU);
    out[2] = (uint8_t)((v >> 8) & 0xFFU);
    out[3] = (uint8_t)(v & 0xFFU);
}

static uint32_t get_be32(const uint8_t in[4]) {
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8) | (uint32_t)in[3];
}

static void put_be64(uint8_t out[8], uint64_t v) {
    put_be32(out, (uint32_t)(v >> 32));
    put_be32(out + 4, (uint32_t)(v & 0xFFFFFFFFULL));
}

static uint64_t get_be64(const uint8_t in[8]) {
    return ((uint64_t)get_be32(in) << 32) | (uint64_t)get_be32(in + 4);
}

static int write_exact(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0U;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0U;
    while (got < len) {
        ssize_t n = recv(fd, p + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static bool derive_keys_hkdf(const uint8_t shared[32], const uint8_t transcript[32],
                             uint8_t key_material[88]) {
    EVP_KDF *kdf = EVP_KDF_fetch(NULL, "HKDF", NULL);
    if (!kdf) return false;
    EVP_KDF_CTX *kctx = EVP_KDF_CTX_new(kdf);
    EVP_KDF_free(kdf);
    if (!kctx) return false;

    static const char info[] = "synapse.continuity.aead-keys/v1";
    OSSL_PARAM params[5];
    params[0] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, "SHA256", 0);
    params[1] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, (void *)shared, 32U);
    params[2] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)transcript, 32U);
    params[3] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void *)info, sizeof(info) - 1U);
    params[4] = OSSL_PARAM_construct_end();

    bool ok = EVP_KDF_derive(kctx, key_material, 88U, params) == 1;
    EVP_KDF_CTX_free(kctx);
    return ok;
}

static bool ed25519_sign(const uint8_t priv[32], const uint8_t msg[32], uint8_t sig_out[64]) {
    EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, priv, 32U);
    if (!pkey) return false;
    EVP_MD_CTX *mctx = EVP_MD_CTX_new();
    size_t sig_len = 64U;
    bool ok = mctx != NULL &&
              EVP_DigestSignInit(mctx, NULL, NULL, NULL, pkey) == 1 &&
              EVP_DigestSign(mctx, sig_out, &sig_len, msg, 32U) == 1 &&
              sig_len == 64U;
    EVP_MD_CTX_free(mctx);
    EVP_PKEY_free(pkey);
    return ok;
}

static bool ed25519_verify(const uint8_t pub[32], const uint8_t msg[32], const uint8_t sig[64]) {
    EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pub, 32U);
    if (!pkey) return false;
    EVP_MD_CTX *mctx = EVP_MD_CTX_new();
    bool ok = mctx != NULL &&
              EVP_DigestVerifyInit(mctx, NULL, NULL, NULL, pkey) == 1 &&
              EVP_DigestVerify(mctx, sig, 64U, msg, 32U) == 1;
    EVP_MD_CTX_free(mctx);
    EVP_PKEY_free(pkey);
    return ok;
}

static void build_nonce(const uint8_t base_iv[12], uint64_t seq, uint8_t nonce[12]) {
    memcpy(nonce, base_iv, 12U);
    uint8_t seq_be[8];
    put_be64(seq_be, seq);
    for (size_t i = 0; i < 8U; ++i)
        nonce[4U + i] ^= seq_be[i];
}

void continuity_crypto_session_wipe(continuity_crypto_session *session) {
    if (!session) return;
    explicit_bzero(session->tx_key, sizeof(session->tx_key));
    explicit_bzero(session->rx_key, sizeof(session->rx_key));
    explicit_bzero(session->tx_iv, sizeof(session->tx_iv));
    explicit_bzero(session->rx_iv, sizeof(session->rx_iv));
    session->established = false;
}

int continuity_crypto_handshake(int fd, bool is_client,
                                const continuity_identity_key *local_id,
                                const continuity_trust_store *trust_store,
                                bool require_trusted,
                                continuity_crypto_session *out,
                                char *reason_out, size_t reason_cap) {
    if (fd < 0 || !local_id || !out) return -1;
    memset(out, 0, sizeof(*out));
    out->is_client = is_client;

    /* 1. Generate ephemeral X25519 key pair */
    EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, NULL);
    EVP_PKEY *eph = NULL;
    if (!kctx || EVP_PKEY_keygen_init(kctx) != 1 || EVP_PKEY_keygen(kctx, &eph) != 1) {
        if (kctx) EVP_PKEY_CTX_free(kctx);
        set_reason(reason_out, reason_cap, "x25519-keygen-failed");
        return -1;
    }
    EVP_PKEY_CTX_free(kctx);

    uint8_t local_eph_pub[32];
    size_t eph_len = 32U;
    if (EVP_PKEY_get_raw_public_key(eph, local_eph_pub, &eph_len) != 1 || eph_len != 32U) {
        EVP_PKEY_free(eph);
        set_reason(reason_out, reason_cap, "x25519-pub-failed");
        return -1;
    }

    uint8_t local_hello[HELLO_FIXED_LEN];
    memset(local_hello, 0, sizeof(local_hello));
    memcpy(local_hello, HELLO_MAGIC, 4U);
    snprintf((char *)(local_hello + 4U), 64U, "%s", local_id->peer_id);
    memcpy(local_hello + 68U, local_id->pub, 32U);
    memcpy(local_hello + 100U, local_eph_pub, 32U);
    if (RAND_bytes(local_hello + 132U, 16) != 1) {
        EVP_PKEY_free(eph);
        set_reason(reason_out, reason_cap, "rng-failed");
        return -1;
    }

    /* 2. Exchange HELLO messages (client sends first, server replies) */
    uint8_t remote_hello[HELLO_FIXED_LEN];
    if (is_client) {
        if (write_exact(fd, local_hello, sizeof(local_hello)) != 0 ||
            read_exact(fd, remote_hello, sizeof(remote_hello)) != 0) {
            EVP_PKEY_free(eph);
            set_reason(reason_out, reason_cap, "hello-io-failed");
            return -1;
        }
    } else {
        if (read_exact(fd, remote_hello, sizeof(remote_hello)) != 0 ||
            write_exact(fd, local_hello, sizeof(local_hello)) != 0) {
            EVP_PKEY_free(eph);
            set_reason(reason_out, reason_cap, "hello-io-failed");
            return -1;
        }
    }

    if (memcmp(remote_hello, HELLO_MAGIC, 4U) != 0) {
        EVP_PKEY_free(eph);
        set_reason(reason_out, reason_cap, "bad-hello-magic");
        return -1;
    }
    remote_hello[4U + 63U] = '\0';
    const char *r_peer_id = (const char *)(remote_hello + 4U);
    if (!continuity_peer_id_valid(r_peer_id)) {
        EVP_PKEY_free(eph);
        set_reason(reason_out, reason_cap, "invalid-remote-peer-id");
        return -1;
    }
    size_t rlen = strnlen(r_peer_id, sizeof(out->remote_peer_id));
    if (rlen >= sizeof(out->remote_peer_id)) {
        EVP_PKEY_free(eph);
        set_reason(reason_out, reason_cap, "invalid-remote-peer-id");
        return -1;
    }
    memcpy(out->remote_peer_id, r_peer_id, rlen + 1U);
    memcpy(out->remote_pub, remote_hello + 68U, 32U);
    continuity_pubkey_fingerprint(out->remote_pub, out->remote_fingerprint);
    continuity_trust_compute_sas(local_id->peer_id, local_id->pub,
                                 out->remote_peer_id, out->remote_pub, out->sas);

    /* 3. Compute canonical transcript hash: SHA256(domain || client_hello || server_hello) */
    const uint8_t *c_hello = is_client ? local_hello : remote_hello;
    const uint8_t *s_hello = is_client ? remote_hello : local_hello;
    uint8_t transcript[32];
    unsigned int tlen = 0U;
    EVP_MD_CTX *tctx = EVP_MD_CTX_new();
    static const char domain[] = "synapse.continuity.crypto/v1";
    bool th_ok = tctx != NULL &&
                 EVP_DigestInit_ex(tctx, EVP_sha256(), NULL) == 1 &&
                 EVP_DigestUpdate(tctx, domain, sizeof(domain)) == 1 &&
                 EVP_DigestUpdate(tctx, c_hello, HELLO_FIXED_LEN) == 1 &&
                 EVP_DigestUpdate(tctx, s_hello, HELLO_FIXED_LEN) == 1 &&
                 EVP_DigestFinal_ex(tctx, transcript, &tlen) == 1 && tlen == 32U;
    EVP_MD_CTX_free(tctx);
    if (!th_ok) {
        EVP_PKEY_free(eph);
        set_reason(reason_out, reason_cap, "transcript-failed");
        return -1;
    }

    /* 4. Exchange and verify mutual Ed25519 signatures over transcript */
    uint8_t local_sig[64];
    uint8_t remote_sig[64];
    if (!ed25519_sign(local_id->priv, transcript, local_sig)) {
        EVP_PKEY_free(eph);
        set_reason(reason_out, reason_cap, "sign-failed");
        return -1;
    }
    if (is_client) {
        if (write_exact(fd, local_sig, 64U) != 0 || read_exact(fd, remote_sig, 64U) != 0) {
            EVP_PKEY_free(eph);
            set_reason(reason_out, reason_cap, "sig-io-failed");
            return -1;
        }
    } else {
        if (read_exact(fd, remote_sig, 64U) != 0 || write_exact(fd, local_sig, 64U) != 0) {
            EVP_PKEY_free(eph);
            set_reason(reason_out, reason_cap, "sig-io-failed");
            return -1;
        }
    }
    if (!ed25519_verify(out->remote_pub, transcript, remote_sig)) {
        EVP_PKEY_free(eph);
        set_reason(reason_out, reason_cap, "signature-invalid");
        return -1;
    }

    /* 5. Enforce peer trust policy (fail closed on unknown/revoked/mismatch) */
    out->trust_verdict = trust_store
        ? continuity_trust_peer_verify(trust_store, out->remote_peer_id, out->remote_pub)
        : CONTINUITY_TRUST_UNKNOWN;
    if (require_trusted && out->trust_verdict != CONTINUITY_TRUST_VERIFIED) {
        EVP_PKEY_free(eph);
        if (out->trust_verdict == CONTINUITY_TRUST_REVOKED)
            set_reason(reason_out, reason_cap, "peer-revoked");
        else if (out->trust_verdict == CONTINUITY_TRUST_KEY_MISMATCH)
            set_reason(reason_out, reason_cap, "peer-key-mismatch");
        else
            set_reason(reason_out, reason_cap, "peer-untrusted");
        return -1;
    }

    /* 6. Compute X25519 shared secret and derive directional AEAD keys via HKDF-SHA256 */
    EVP_PKEY *remote_eph = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL,
                                                       remote_hello + 100U, 32U);
    if (!remote_eph) {
        EVP_PKEY_free(eph);
        set_reason(reason_out, reason_cap, "remote-x25519-invalid");
        return -1;
    }
    EVP_PKEY_CTX *dctx = EVP_PKEY_CTX_new(eph, NULL);
    uint8_t shared[32];
    size_t slen = 32U;
    bool dh_ok = dctx != NULL &&
                 EVP_PKEY_derive_init(dctx) == 1 &&
                 EVP_PKEY_derive_set_peer(dctx, remote_eph) == 1 &&
                 EVP_PKEY_derive(dctx, shared, &slen) == 1 && slen == 32U;
    EVP_PKEY_CTX_free(dctx);
    EVP_PKEY_free(remote_eph);
    EVP_PKEY_free(eph);
    if (!dh_ok) {
        explicit_bzero(shared, sizeof(shared));
        set_reason(reason_out, reason_cap, "x25519-derive-failed");
        return -1;
    }

    uint8_t km[88];
    bool hkdf_ok = derive_keys_hkdf(shared, transcript, km);
    explicit_bzero(shared, sizeof(shared));
    if (!hkdf_ok) {
        explicit_bzero(km, sizeof(km));
        set_reason(reason_out, reason_cap, "hkdf-failed");
        return -1;
    }

    /* Layout: c2s_key[32] | s2c_key[32] | c2s_iv[12] | s2c_iv[12] */
    if (is_client) {
        memcpy(out->tx_key, km, 32U);
        memcpy(out->rx_key, km + 32U, 32U);
        memcpy(out->tx_iv, km + 64U, 12U);
        memcpy(out->rx_iv, km + 76U, 12U);
    } else {
        memcpy(out->rx_key, km, 32U);
        memcpy(out->tx_key, km + 32U, 32U);
        memcpy(out->rx_iv, km + 64U, 12U);
        memcpy(out->tx_iv, km + 76U, 12U);
    }
    explicit_bzero(km, sizeof(km));

    out->tx_seq = 1U;
    out->rx_seq = 1U;
    out->established = true;
    set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int continuity_crypto_send_record(continuity_crypto_session *session, int fd,
                                  const uint8_t *plaintext, size_t len) {
    if (!session || !session->established || fd < 0 || (!plaintext && len > 0U) ||
        len > CONTINUITY_CRYPTO_MAX_RECORD)
        return -1;

    uint8_t hdr[RECORD_HDR_LEN];
    put_be64(hdr, session->tx_seq);
    put_be32(hdr + 8U, (uint32_t)len);

    uint8_t nonce[12];
    build_nonce(session->tx_iv, session->tx_seq, nonce);

    uint8_t *wire = malloc(RECORD_HDR_LEN + len + CONTINUITY_AEAD_TAG_LEN);
    if (!wire) return -1;
    memcpy(wire, hdr, RECORD_HDR_LEN);

    EVP_CIPHER_CTX *cctx = EVP_CIPHER_CTX_new();
    int outl = 0, finl = 0;
    bool ok = cctx != NULL &&
              EVP_EncryptInit_ex(cctx, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
              EVP_EncryptInit_ex(cctx, NULL, NULL, session->tx_key, nonce) == 1 &&
              EVP_EncryptUpdate(cctx, NULL, &outl, hdr, (int)RECORD_HDR_LEN) == 1 &&
              (len == 0U || EVP_EncryptUpdate(cctx, wire + RECORD_HDR_LEN, &outl, plaintext, (int)len) == 1) &&
              EVP_EncryptFinal_ex(cctx, wire + RECORD_HDR_LEN + outl, &finl) == 1 &&
              EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_GET_TAG, CONTINUITY_AEAD_TAG_LEN,
                                  wire + RECORD_HDR_LEN + len) == 1;
    EVP_CIPHER_CTX_free(cctx);
    if (!ok) {
        free(wire);
        return -1;
    }

    int rc = write_exact(fd, wire, RECORD_HDR_LEN + len + CONTINUITY_AEAD_TAG_LEN);
    free(wire);
    if (rc == 0) session->tx_seq++;
    return rc;
}

int continuity_crypto_recv_record(continuity_crypto_session *session, int fd,
                                  uint8_t *out, size_t cap, size_t *out_len) {
    if (!session || !session->established || fd < 0 || !out || !out_len) return -1;
    uint8_t hdr[RECORD_HDR_LEN];
    if (read_exact(fd, hdr, sizeof(hdr)) != 0) return -1;

    uint64_t seq = get_be64(hdr);
    uint32_t pt_len = get_be32(hdr + 8U);
    if (seq != session->rx_seq || pt_len > CONTINUITY_CRYPTO_MAX_RECORD || pt_len > cap)
        return -1;

    uint8_t *ct = malloc((size_t)pt_len + CONTINUITY_AEAD_TAG_LEN);
    if (!ct) return -1;
    if (read_exact(fd, ct, (size_t)pt_len + CONTINUITY_AEAD_TAG_LEN) != 0) {
        free(ct);
        return -1;
    }

    uint8_t nonce[12];
    build_nonce(session->rx_iv, seq, nonce);
    EVP_CIPHER_CTX *cctx = EVP_CIPHER_CTX_new();
    int outl = 0, finl = 0;
    bool ok = cctx != NULL &&
              EVP_DecryptInit_ex(cctx, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
              EVP_DecryptInit_ex(cctx, NULL, NULL, session->rx_key, nonce) == 1 &&
              EVP_DecryptUpdate(cctx, NULL, &outl, hdr, (int)RECORD_HDR_LEN) == 1 &&
              (pt_len == 0U || EVP_DecryptUpdate(cctx, out, &outl, ct, (int)pt_len) == 1) &&
              EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_TAG, CONTINUITY_AEAD_TAG_LEN,
                                  ct + pt_len) == 1 &&
              EVP_DecryptFinal_ex(cctx, out + outl, &finl) == 1;
    EVP_CIPHER_CTX_free(cctx);
    free(ct);
    if (!ok) return -1;

    session->rx_seq++;
    *out_len = (size_t)pt_len;
    return 0;
}

/* ---- Deterministic localhost TCP encrypted loopback + security checks ---- */

struct loopback_server_args {
    int listen_fd;
    const continuity_identity_key *server_id;
    const continuity_trust_store *server_store;
    bool flip_ciphertext_bit;
    int result;
    continuity_crypto_session session;
    char reason[48];
    uint8_t received[256];
    size_t received_len;
};

static void *loopback_server_thread(void *arg) {
    struct loopback_server_args *a = (struct loopback_server_args *)arg;
    int conn = accept(a->listen_fd, NULL, NULL);
    if (conn < 0) {
        a->result = -1;
        return NULL;
    }
    a->result = continuity_crypto_handshake(conn, false, a->server_id, a->server_store,
                                            true, &a->session, a->reason, sizeof(a->reason));
    if (a->result == 0) {
        a->result = continuity_crypto_recv_record(&a->session, conn, a->received,
                                                  sizeof(a->received), &a->received_len);
    }
    continuity_crypto_session_wipe(&a->session);
    close(conn);
    return NULL;
}

static bool generate_ephemeral_id(const char *peer_id, continuity_identity_key *out) {
    memset(out, 0, sizeof(*out));
    snprintf(out->peer_id, sizeof(out->peer_id), "%s", peer_id);
    EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
    EVP_PKEY *pkey = NULL;
    if (!kctx || EVP_PKEY_keygen_init(kctx) != 1 || EVP_PKEY_keygen(kctx, &pkey) != 1) {
        if (kctx) EVP_PKEY_CTX_free(kctx);
        return false;
    }
    EVP_PKEY_CTX_free(kctx);
    size_t pl = 32U, ql = 32U;
    bool ok = EVP_PKEY_get_raw_private_key(pkey, out->priv, &pl) == 1 &&
              EVP_PKEY_get_raw_public_key(pkey, out->pub, &ql) == 1;
    EVP_PKEY_free(pkey);
    if (!ok) return false;
    continuity_hex_encode(out->pub, 32U, out->pub_hex);
    return continuity_pubkey_fingerprint(out->pub, out->fingerprint);
}

static int make_loopback_listener(uint16_t *port_out) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &alen) != 0) {
        close(fd);
        return -1;
    }
    *port_out = ntohs(addr.sin_port);
    return fd;
}

static int connect_loopback(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void add_peer_to_mem_store(continuity_trust_store *store,
                                  const continuity_identity_key *id, bool revoked) {
    continuity_trusted_peer *p = &store->peers[store->count++];
    memset(p, 0, sizeof(*p));
    snprintf(p->peer_id, sizeof(p->peer_id), "%s", id->peer_id);
    memcpy(p->pub, id->pub, 32U);
    snprintf(p->pub_hex, sizeof(p->pub_hex), "%s", id->pub_hex);
    snprintf(p->fingerprint, sizeof(p->fingerprint), "%s", id->fingerprint);
    p->revoked = revoked;
}

int continuity_crypto_loopback_run(continuity_crypto_loopback_report *report) {
    if (!report) return -1;
    memset(report, 0, sizeof(*report));

    continuity_identity_key client_id, server_id, rogue_id;
    if (!generate_ephemeral_id("peer-client00000001", &client_id) ||
        !generate_ephemeral_id("peer-server00000002", &server_id) ||
        !generate_ephemeral_id("peer-unknown0000003", &rogue_id))
        return -1;

    continuity_trust_store client_store = {0}, server_store = {0};
    add_peer_to_mem_store(&client_store, &server_id, false);
    add_peer_to_mem_store(&server_store, &client_id, false);

    /* 1. Happy path: mutually authenticated X25519 + Ed25519 + ChaCha20-Poly1305 + sealed memfd */
    uint16_t port = 0;
    int lfd = make_loopback_listener(&port);
    if (lfd < 0) goto cleanup;

    struct loopback_server_args srv = {0};
    srv.listen_fd = lfd;
    srv.server_id = &server_id;
    srv.server_store = &server_store;
    pthread_t th;
    if (pthread_create(&th, NULL, loopback_server_thread, &srv) != 0) {
        close(lfd);
        goto cleanup;
    }
    int cfd = connect_loopback(port);
    const char payload[] = "{\"schema\":\"synapse.continuity.handoff/v1\",\"uri\":\"https://synapse-linux.github.io/\"}";
    continuity_crypto_session csess;
    char reason[48] = "";
    int hc = cfd >= 0 ? continuity_crypto_handshake(cfd, true, &client_id, &client_store,
                                                    true, &csess, reason, sizeof(reason)) : -1;
    int sc = (hc == 0) ? continuity_crypto_send_record(&csess, cfd, (const uint8_t *)payload,
                                                       sizeof(payload) - 1U) : -1;
    if (cfd >= 0) close(cfd);
    pthread_join(th, NULL);
    close(lfd);

    if (hc == 0 && sc == 0 && srv.result == 0) {
        report->handshake_ok = true;
        report->trust_verified = (csess.trust_verdict == CONTINUITY_TRUST_VERIFIED);
        report->encrypted_ok = true;
        snprintf(report->remote_peer_id, sizeof(report->remote_peer_id), "%s", csess.remote_peer_id);
        snprintf(report->remote_fingerprint, sizeof(report->remote_fingerprint), "%s", csess.remote_fingerprint);
        snprintf(report->sas, sizeof(report->sas), "%s", csess.sas);

        int mfd = (int)syscall(SYS_memfd_create, "synapse-crypto", MFD_ALLOW_SEALING);
        if (mfd >= 0) {
            if (write(mfd, srv.received, srv.received_len) == (ssize_t)srv.received_len &&
                fcntl(mfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) == 0) {
                report->sealed_ok = true;
                report->content_ok = (srv.received_len == sizeof(payload) - 1U &&
                                      memcmp(srv.received, payload, srv.received_len) == 0);
            }
            close(mfd);
        }
    }
    continuity_crypto_session_wipe(&csess);

    /* 2. Negative control: tampered AEAD ciphertext must fail Poly1305 verification */
    {
        int sp[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0) {
            continuity_crypto_session a = {0}, b = {0};
            a.established = b.established = true;
            memset(a.tx_key, 0x42, 32U);
            memset(b.rx_key, 0x42, 32U);
            memset(a.tx_iv, 0x11, 12U);
            memset(b.rx_iv, 0x11, 12U);
            a.tx_seq = b.rx_seq = 1U;

            const char msg[] = "tamper-test-payload";
            if (continuity_crypto_send_record(&a, sp[0], (const uint8_t *)msg, sizeof(msg) - 1U) == 0) {
                uint8_t raw[RECORD_HDR_LEN + sizeof(msg) - 1U + CONTINUITY_AEAD_TAG_LEN];
                if (read_exact(sp[1], raw, sizeof(raw)) == 0) {
                    raw[RECORD_HDR_LEN + 2U] ^= 0x01U; /* Flip 1 bit in ciphertext */
                    int sp2[2];
                    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp2) == 0) {
                        (void)write_exact(sp2[0], raw, sizeof(raw));
                        uint8_t dec[64];
                        size_t dlen = 0U;
                        report->tamper_rejected =
                            (continuity_crypto_recv_record(&b, sp2[1], dec, sizeof(dec), &dlen) != 0);
                        close(sp2[0]);
                        close(sp2[1]);
                    }
                }
            }
            continuity_crypto_session_wipe(&a);
            continuity_crypto_session_wipe(&b);
            close(sp[0]);
            close(sp[1]);
        }
    }

    /* 3. Negative control: untrusted unknown peer must be rejected */
    {
        uint16_t p2 = 0;
        int l2 = make_loopback_listener(&p2);
        if (l2 >= 0) {
            struct loopback_server_args s2 = {0};
            s2.listen_fd = l2;
            s2.server_id = &server_id;
            s2.server_store = &server_store;
            pthread_t t2;
            if (pthread_create(&t2, NULL, loopback_server_thread, &s2) == 0) {
                int c2 = connect_loopback(p2);
                continuity_crypto_session rs = {0};
                char r2[48] = "";
                if (c2 >= 0) {
                    (void)continuity_crypto_handshake(c2, true, &rogue_id, &client_store,
                                                      true, &rs, r2, sizeof(r2));
                    close(c2);
                }
                pthread_join(t2, NULL);
                report->unknown_rejected = (s2.result != 0 && strcmp(s2.reason, "peer-untrusted") == 0);
                continuity_crypto_session_wipe(&rs);
            }
            close(l2);
        }
    }

    /* 4. Negative control: revoked peer must be rejected fail-closed */
    {
        server_store.peers[0].revoked = true;
        uint16_t p3 = 0;
        int l3 = make_loopback_listener(&p3);
        if (l3 >= 0) {
            struct loopback_server_args s3 = {0};
            s3.listen_fd = l3;
            s3.server_id = &server_id;
            s3.server_store = &server_store;
            pthread_t t3;
            if (pthread_create(&t3, NULL, loopback_server_thread, &s3) == 0) {
                int c3 = connect_loopback(p3);
                continuity_crypto_session cs3 = {0};
                char r3[48] = "";
                if (c3 >= 0) {
                    (void)continuity_crypto_handshake(c3, true, &client_id, &client_store,
                                                      true, &cs3, r3, sizeof(r3));
                    close(c3);
                }
                pthread_join(t3, NULL);
                report->revoked_rejected = (s3.result != 0 && strcmp(s3.reason, "peer-revoked") == 0);
                continuity_crypto_session_wipe(&cs3);
            }
            close(l3);
        }
    }

cleanup:
    continuity_trust_wipe_identity(&client_id);
    continuity_trust_wipe_identity(&server_id);
    continuity_trust_wipe_identity(&rogue_id);

    return (report->handshake_ok && report->trust_verified && report->encrypted_ok &&
            report->sealed_ok && report->content_ok && report->tamper_rejected &&
            report->unknown_rejected && report->revoked_rejected) ? 0 : -1;
}

/* ---- Phase 4B: End-to-end encrypted peer transfer over TCP ---- */

static void copy_bounded_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strnlen(src, cap - 1U);
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void set_socket_io_timeout(int fd, int seconds) {
    struct timeval tv;
    tv.tv_sec = seconds;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

typedef struct {
    int local_fd;
    int net_fd;
    continuity_crypto_session sess;
} crypto_stream_bridge;

static int write_all_local(int fd, const uint8_t *buf, size_t len) {
    size_t off = 0U;
    while (off < len) {
        ssize_t w = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        off += (size_t)w;
    }
    return 0;
}

static void *crypto_stream_bridge_main(void *arg) {
    crypto_stream_bridge *b = (crypto_stream_bridge *)arg;
    set_socket_io_timeout(b->local_fd, 5);
    set_socket_io_timeout(b->net_fd, 5);

    uint8_t *buf = malloc(CONTINUITY_CRYPTO_MAX_RECORD);
    if (buf) {
        for (;;) {
            struct pollfd pfds[2];
            pfds[0].fd = b->local_fd;
            pfds[0].events = POLLIN;
            pfds[0].revents = 0;
            pfds[1].fd = b->net_fd;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;

            int pr = poll(pfds, 2, 1000);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pfds[0].revents & POLLIN) {
                ssize_t n = read(b->local_fd, buf, 16384U);
                if (n <= 0) break;
                if (continuity_crypto_send_record(&b->sess, b->net_fd, buf, (size_t)n) != 0)
                    break;
            } else if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                break;
            }
            if (pfds[1].revents & POLLIN) {
                size_t got = 0U;
                if (continuity_crypto_recv_record(&b->sess, b->net_fd, buf,
                                                  CONTINUITY_CRYPTO_MAX_RECORD, &got) != 0 ||
                    got == 0U)
                    break;
                if (write_all_local(b->local_fd, buf, got) != 0)
                    break;
            } else if (pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                break;
            }
        }
        free(buf);
    }

    (void)shutdown(b->local_fd, SHUT_RDWR);
    (void)shutdown(b->net_fd, SHUT_RDWR);
    close(b->local_fd);
    close(b->net_fd);
    continuity_crypto_session_wipe(&b->sess);
    free(b);
    return NULL;
}

static int spawn_crypto_stream_bridge(int net_fd, const continuity_crypto_session *sess,
                                      int *app_fd_out) {
    int sv[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return -1;

    crypto_stream_bridge *b = calloc(1, sizeof(*b));
    if (!b) {
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    b->local_fd = sv[1];
    b->net_fd = net_fd;
    b->sess = *sess;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t tid;
    int prc = pthread_create(&tid, &attr, crypto_stream_bridge_main, b);
    pthread_attr_destroy(&attr);
    if (prc != 0) {
        continuity_crypto_session_wipe(&b->sess);
        free(b);
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    *app_fd_out = sv[0];
    return 0;
}

int continuity_crypto_peer_receive_meta_or_stream(
    int peer_fd, const char *state_dir, bool require_trusted,
    char *peer_id_out, size_t peer_cap,
    char *mime_out, size_t mime_cap,
    char *file_name_out, size_t fname_cap,
    char *sha256_out, size_t sha_cap,
    int *payload_fd, uint64_t *len_out,
    char *fingerprint_out, size_t fp_cap,
    bool *origin_proven_out,
    char *trust_out, size_t trust_cap,
    continuity_crypto_stream_accept_fn stream_accept_cb,
    void *stream_userdata,
    bool *stream_upgraded_out,
    char *reason_out, size_t reason_cap) {
    if (stream_upgraded_out) *stream_upgraded_out = false;
    if (file_name_out && fname_cap > 0U) file_name_out[0] = '\0';
    if (sha256_out && sha_cap > 0U) sha256_out[0] = '\0';
    if (peer_id_out && peer_cap) peer_id_out[0] = '\0';
    if (mime_out && mime_cap) mime_out[0] = '\0';
    if (fingerprint_out && fp_cap) fingerprint_out[0] = '\0';
    if (payload_fd) *payload_fd = -1;
    if (len_out) *len_out = 0;
    if (origin_proven_out) *origin_proven_out = false;
    copy_bounded_str(trust_out, trust_cap, "unattested");

    if (peer_fd < 0 || !state_dir || !peer_id_out || !mime_out || !payload_fd || !len_out) {
        set_reason(reason_out, reason_cap, "invalid-arguments");
        return -1;
    }

    set_socket_io_timeout(peer_fd, 5);

    continuity_identity_key local_id;
    continuity_trust_store store;
    if (continuity_trust_load_or_create_identity(state_dir, &local_id) != 0) {
        set_reason(reason_out, reason_cap, "identity-load");
        return -1;
    }
    if (continuity_trust_store_load(state_dir, &store) != 0) {
        continuity_trust_wipe_identity(&local_id);
        set_reason(reason_out, reason_cap, "trust-store-load");
        return -1;
    }

    continuity_crypto_session sess;
    memset(&sess, 0, sizeof(sess));
    if (continuity_crypto_handshake(peer_fd, false, &local_id, &store, require_trusted,
                                    &sess, reason_out, reason_cap) != 0) {
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    if (strcmp(sess.remote_peer_id, local_id.peer_id) == 0) {
        set_reason(reason_out, reason_cap, "self-loop");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    uint8_t meta_buf[1024];
    size_t meta_len = 0;
    if (continuity_crypto_recv_record(&sess, peer_fd, meta_buf, sizeof(meta_buf) - 1U, &meta_len) != 0) {
        set_reason(reason_out, reason_cap, "meta-decrypt");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    meta_buf[meta_len] = '\0';

    struct json_tokener *tok = json_tokener_new();
    json_object *meta = tok ? json_tokener_parse_ex(tok, (const char *)meta_buf, (int)meta_len) : NULL;
    enum json_tokener_error jerr = tok ? json_tokener_get_error(tok) : json_tokener_error_parse_null;
    if (tok) json_tokener_free(tok);
    if (!meta || jerr != json_tokener_success || !json_object_is_type(meta, json_type_object)) {
        if (meta) json_object_put(meta);
        set_reason(reason_out, reason_cap, "meta-json");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    json_object *j_mime = NULL, *j_bytes = NULL, *j_mode = NULL;
    if (!json_object_object_get_ex(meta, "mime", &j_mime) ||
        !json_object_is_type(j_mime, json_type_string)) {
        json_object_put(meta);
        set_reason(reason_out, reason_cap, "meta-fields");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    const char *mime_str = json_object_get_string(j_mime);
    if (strcmp(mime_str, CONTINUITY_INPUT_STREAM_MIME) == 0 &&
        json_object_object_get_ex(meta, "mode", &j_mode) &&
        json_object_is_type(j_mode, json_type_string) &&
        strcmp(json_object_get_string(j_mode), "stream") == 0) {
        json_object_put(meta);
        if (sess.trust_verdict != CONTINUITY_TRUST_VERIFIED || !stream_accept_cb) {
            const char nack[] = "{\"ok\":false,\"error\":\"input-stream-refused\"}";
            (void)continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)nack, sizeof(nack) - 1U);
            set_reason(reason_out, reason_cap, "input-stream-refused");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        const char ack[] = "{\"ok\":true,\"mode\":\"stream\"}";
        if (continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)ack, sizeof(ack) - 1U) != 0) {
            set_reason(reason_out, reason_cap, "stream-ack-send");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        int app_fd = -1;
        if (spawn_crypto_stream_bridge(peer_fd, &sess, &app_fd) != 0) {
            set_reason(reason_out, reason_cap, "stream-bridge-spawn");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        /* Ownership of peer_fd & sess key material transferred to detached bridge thread. */
        char verified_peer[64];
        copy_bounded_str(verified_peer, sizeof(verified_peer), sess.remote_peer_id);
        copy_bounded_str(peer_id_out, peer_cap, sess.remote_peer_id);
        copy_bounded_str(mime_out, mime_cap, CONTINUITY_INPUT_STREAM_MIME);
        copy_bounded_str(fingerprint_out, fp_cap, sess.remote_fingerprint);
        if (origin_proven_out) *origin_proven_out = true;
        copy_bounded_str(trust_out, trust_cap, "verified");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);

        if (stream_accept_cb(app_fd, verified_peer, stream_userdata) != 0) {
            close(app_fd);
            set_reason(reason_out, reason_cap, "input-session-refused");
            return -1;
        }
        if (stream_upgraded_out) *stream_upgraded_out = true;
        set_reason(reason_out, reason_cap, "ok");
        return 0;
    }

    /* M05: Constant-memory O(1)-RAM chunked file-stream-v2 receive path */
    if (strcmp(mime_str, SYNAPSE_FILE_STREAM_MIME_V2) == 0 &&
        json_object_object_get_ex(meta, "mode", &j_mode) &&
        json_object_is_type(j_mode, json_type_string) &&
        strcmp(json_object_get_string(j_mode), SYNAPSE_FILE_STREAM_MODE_V2) == 0) {
        if (sess.trust_verdict != CONTINUITY_TRUST_VERIFIED) {
            const char nack[] = "{\"ok\":false,\"error\":\"peer-untrusted\"}";
            (void)continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)nack, sizeof(nack) - 1U);
            json_object_put(meta);
            set_reason(reason_out, reason_cap, "peer-untrusted");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        const char *greason = "authorized";
        if (!continuity_grants_check(state_dir, sess.remote_peer_id, CONTINUITY_SCOPE_FILES,
                                     (uint64_t)time(NULL), &greason)) {
            char nack[128];
            int nl = snprintf(nack, sizeof(nack), "{\"ok\":false,\"error\":\"%s\",\"scope\":\"files\"}", greason);
            if (nl > 0 && (size_t)nl < sizeof(nack)) {
                (void)continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)nack, (size_t)nl);
            }
            json_object_put(meta);
            set_reason(reason_out, reason_cap, greason);
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }

        synapse_file_stream_record offer;
        memset(&offer, 0, sizeof(offer));
        json_object *jo = NULL;
        if (json_object_object_get_ex(meta, "transferId", &jo) && json_object_is_type(jo, json_type_string))
            copy_bounded_str(offer.transfer_id, sizeof(offer.transfer_id), json_object_get_string(jo));
        if (json_object_object_get_ex(meta, "batchId", &jo) && json_object_is_type(jo, json_type_string))
            copy_bounded_str(offer.batch_id, sizeof(offer.batch_id), json_object_get_string(jo));
        if (json_object_object_get_ex(meta, "relativePath", &jo) && json_object_is_type(jo, json_type_string))
            copy_bounded_str(offer.relative_path, sizeof(offer.relative_path), json_object_get_string(jo));
        if (json_object_object_get_ex(meta, "fileName", &jo) && json_object_is_type(jo, json_type_string))
            copy_bounded_str(offer.file_name, sizeof(offer.file_name), json_object_get_string(jo));
        if (json_object_object_get_ex(meta, "sha256", &jo) && json_object_is_type(jo, json_type_string))
            copy_bounded_str(offer.sha256, sizeof(offer.sha256), json_object_get_string(jo));
        if (json_object_object_get_ex(meta, "totalBytes", &jo) && json_object_is_type(jo, json_type_int))
            offer.total_bytes = (uint64_t)json_object_get_int64(jo);
        if (json_object_object_get_ex(meta, "fileIndex", &jo) && json_object_is_type(jo, json_type_int))
            offer.file_index = (uint32_t)json_object_get_int64(jo);
        if (json_object_object_get_ex(meta, "fileCount", &jo) && json_object_is_type(jo, json_type_int))
            offer.file_count = (uint32_t)json_object_get_int64(jo);
        if (json_object_object_get_ex(meta, "duplicatePolicy", &jo) && json_object_is_type(jo, json_type_string))
            (void)synapse_fstr_dup_policy_parse(json_object_get_string(jo), &offer.dup_policy);
        json_object_put(meta);

        uint64_t resume_offset = 0U;
        synapse_file_stream_record rec;
        char prep_reason[64] = "";
        if (synapse_fstr_prepare_receive(state_dir, sess.remote_peer_id, &offer,
                                         true, "verified", (uint64_t)time(NULL),
                                         &resume_offset, &rec,
                                         prep_reason, sizeof(prep_reason)) != 0) {
            char nack[160];
            int nl = snprintf(nack, sizeof(nack), "{\"ok\":false,\"error\":\"%s\"}",
                              prep_reason[0] ? prep_reason : "stream-prepare-failed");
            if (nl > 0 && (size_t)nl < sizeof(nack)) {
                (void)continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)nack, (size_t)nl);
            }
            set_reason(reason_out, reason_cap, prep_reason[0] ? prep_reason : "stream-prepare-failed");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }

        char grant_msg[160];
        int gl = snprintf(grant_msg, sizeof(grant_msg),
                          "{\"ok\":true,\"resumeOffset\":%llu,\"maxChunk\":%u}",
                          (unsigned long long)resume_offset, (unsigned)SYNAPSE_FILE_STREAM_CHUNK_SIZE);
        if (gl <= 0 || continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)grant_msg, (size_t)gl) != 0) {
            (void)synapse_fstr_update_progress(state_dir, rec.transfer_id, resume_offset, 0U, 0U,
                                               SYNAPSE_STREAM_PAUSED, (uint64_t)time(NULL));
            set_reason(reason_out, reason_cap, "stream-grant-send");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }

        int pfd = open(rec.part_path, O_WRONLY | O_CREAT, 0600);
        if (pfd < 0 || ftruncate(pfd, (off_t)resume_offset) != 0 ||
            lseek(pfd, (off_t)resume_offset, SEEK_SET) < 0) {
            if (pfd >= 0) close(pfd);
            (void)synapse_fstr_update_progress(state_dir, rec.transfer_id, resume_offset, 0U, 0U,
                                               SYNAPSE_STREAM_PAUSED, (uint64_t)time(NULL));
            set_reason(reason_out, reason_cap, "spool-open-failed");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }

        uint8_t *chunk = malloc(CONTINUITY_CRYPTO_MAX_RECORD);
        if (!chunk) {
            close(pfd);
            set_reason(reason_out, reason_cap, "no-memory");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }

        uint64_t received = resume_offset;
        uint64_t last_progress = received;
        uint64_t t_start = (uint64_t)time(NULL);
        bool stream_ok = true;
        while (received < rec.total_bytes) {
            size_t got = 0U;
            if (continuity_crypto_recv_record(&sess, peer_fd, chunk, CONTINUITY_CRYPTO_MAX_RECORD, &got) != 0 ||
                got == 0U || received + got > rec.total_bytes) {
                stream_ok = false;
                break;
            }
            size_t off = 0U;
            while (off < got) {
                ssize_t w = write(pfd, chunk + off, got - off);
                if (w <= 0) { stream_ok = false; break; }
                off += (size_t)w;
            }
            if (!stream_ok) break;
            received += got;
            if (received - last_progress >= (512U * 1024U)) {
                uint64_t elapsed = (uint64_t)time(NULL) - t_start;
                uint64_t speed = (received - resume_offset) / (elapsed > 0U ? elapsed : 1U);
                uint64_t eta = speed > 0U ? (rec.total_bytes - received) / speed : 0U;
                (void)synapse_fstr_update_progress(state_dir, rec.transfer_id, received, speed, eta,
                                                   SYNAPSE_STREAM_TRANSFERRING, (uint64_t)time(NULL));
                last_progress = received;
            }
        }
        free(chunk);
        (void)fsync(pfd);
        close(pfd);

        if (!stream_ok) {
            (void)synapse_fstr_update_progress(state_dir, rec.transfer_id, received, 0U, 0U,
                                               SYNAPSE_STREAM_PAUSED, (uint64_t)time(NULL));
            set_reason(reason_out, reason_cap, "stream-interrupted-paused");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }

        char fin_reason[64] = "";
        if (synapse_fstr_finalize_receive(state_dir, rec.transfer_id, (uint64_t)time(NULL),
                                          &rec, fin_reason, sizeof(fin_reason)) != 0) {
            char nack[128];
            int nl = snprintf(nack, sizeof(nack), "{\"ok\":false,\"error\":\"%s\"}",
                              fin_reason[0] ? fin_reason : "sha256-mismatch");
            if (nl > 0 && (size_t)nl < sizeof(nack)) {
                (void)continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)nack, (size_t)nl);
            }
            set_reason(reason_out, reason_cap, fin_reason[0] ? fin_reason : "sha256-mismatch");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }

        char ack[256];
        int al = snprintf(ack, sizeof(ack),
                          "{\"ok\":true,\"transferId\":\"%s\",\"sha256\":\"%s\",\"bytes\":%llu}",
                          rec.transfer_id, rec.sha256, (unsigned long long)rec.total_bytes);
        if (al > 0 && (size_t)al < sizeof(ack)) {
            (void)continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)ack, (size_t)al);
        }
        printf("{\"schema\":\"synapse.continuity.file-stream-receive/v2\",\"transferId\":\"%s\","
               "\"batchId\":\"%s\",\"peer\":\"%s\",\"relativePath\":\"%s\",\"fileName\":\"%s\","
               "\"bytes\":%llu,\"resumedFrom\":%llu,\"sha256\":\"%s\",\"trust\":\"verified\","
               "\"originProven\":true,\"encrypted\":true}\n",
               rec.transfer_id, rec.batch_id, sess.remote_peer_id,
               rec.relative_path, rec.file_name,
               (unsigned long long)rec.total_bytes, (unsigned long long)resume_offset,
               rec.sha256);
        fflush(stdout);
        close(peer_fd);
        if (stream_upgraded_out) *stream_upgraded_out = true;
        set_reason(reason_out, reason_cap, "ok");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return 0;
    }

    if (!json_object_object_get_ex(meta, "bytes", &j_bytes) ||
        !json_object_is_type(j_bytes, json_type_int)) {
        json_object_put(meta);
        set_reason(reason_out, reason_cap, "meta-fields");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    int64_t declared_i64 = json_object_get_int64(j_bytes);
    if (!continuity_mime_valid(mime_str) || declared_i64 <= 0 ||
        (uint64_t)declared_i64 > CONTINUITY_NATIVE_MAX_TRANSFER) {
        json_object_put(meta);
        set_reason(reason_out, reason_cap, "meta-invalid");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    uint64_t declared = (uint64_t)declared_i64;
    copy_bounded_str(mime_out, mime_cap, mime_str);

    char declared_fname[CONTINUITY_FILE_NAME_LEN] = "";
    char declared_sha[CONTINUITY_SHA256_HEX_LEN] = "";
    json_object *j_fname = NULL, *j_sha = NULL;
    if (json_object_object_get_ex(meta, "fileName", &j_fname) && j_fname &&
        !json_object_is_type(j_fname, json_type_null)) {
        const char *fn = json_object_is_type(j_fname, json_type_string)
                             ? json_object_get_string(j_fname)
                             : NULL;
        if (!fn || !continuity_file_name_valid(fn)) {
            json_object_put(meta);
            set_reason(reason_out, reason_cap, "meta-filename");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        copy_bounded_str(declared_fname, sizeof(declared_fname), fn);
    }
    if (json_object_object_get_ex(meta, "sha256", &j_sha) && j_sha &&
        !json_object_is_type(j_sha, json_type_null)) {
        const char *sh = json_object_is_type(j_sha, json_type_string)
                             ? json_object_get_string(j_sha)
                             : NULL;
        if (!sh || !continuity_sha256_hex_valid(sh)) {
            json_object_put(meta);
            set_reason(reason_out, reason_cap, "meta-sha256");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        copy_bounded_str(declared_sha, sizeof(declared_sha), sh);
    }
    json_object_put(meta);

    int memfd = (int)syscall(SYS_memfd_create, "synapse-crypto-rx", MFD_ALLOW_SEALING);
    if (memfd < 0) {
        set_reason(reason_out, reason_cap, "memfd");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    uint8_t *chunk = malloc(CONTINUITY_CRYPTO_MAX_RECORD);
    if (!chunk) {
        close(memfd);
        set_reason(reason_out, reason_cap, "no-memory");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    uint64_t received = 0;
    while (received < declared) {
        size_t got = 0;
        if (continuity_crypto_recv_record(&sess, peer_fd, chunk, CONTINUITY_CRYPTO_MAX_RECORD, &got) != 0) {
            free(chunk);
            close(memfd);
            set_reason(reason_out, reason_cap, "chunk-decrypt");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        if (got == 0U || received + got > declared) {
            free(chunk);
            close(memfd);
            set_reason(reason_out, reason_cap, "chunk-overflow");
            continuity_crypto_session_wipe(&sess);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        size_t off = 0;
        while (off < got) {
            ssize_t w = write(memfd, chunk + off, got - off);
            if (w <= 0) {
                free(chunk);
                close(memfd);
                set_reason(reason_out, reason_cap, "memfd-write");
                continuity_crypto_session_wipe(&sess);
                continuity_trust_wipe_identity(&local_id);
                return -1;
            }
            off += (size_t)w;
        }
        received += got;
    }
    free(chunk);

    char computed_sha[CONTINUITY_SHA256_HEX_LEN] = "";
    if (continuity_fd_sha256_hex(memfd, received, computed_sha) != 0) {
        close(memfd);
        set_reason(reason_out, reason_cap, "sha256-compute");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    if (declared_sha[0] && strcmp(declared_sha, computed_sha) != 0) {
        const char nack[] = "{\"ok\":false,\"error\":\"sha256-mismatch\"}";
        (void)continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)nack, sizeof(nack) - 1U);
        close(memfd);
        set_reason(reason_out, reason_cap, "sha256-mismatch");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    if (fcntl(memfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(memfd);
        set_reason(reason_out, reason_cap, "sealing");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    const char ack[] = "{\"ok\":true}";
    (void)continuity_crypto_send_record(&sess, peer_fd, (const uint8_t *)ack, sizeof(ack) - 1U);

    copy_bounded_str(peer_id_out, peer_cap, sess.remote_peer_id);
    copy_bounded_str(fingerprint_out, fp_cap, sess.remote_fingerprint);
    if (file_name_out && fname_cap > 0U) copy_bounded_str(file_name_out, fname_cap, declared_fname);
    if (sha256_out && sha_cap > 0U) copy_bounded_str(sha256_out, sha_cap, computed_sha);
    bool verified = (sess.trust_verdict == CONTINUITY_TRUST_VERIFIED);
    if (origin_proven_out) *origin_proven_out = verified;
    copy_bounded_str(trust_out, trust_cap, verified ? "verified" : "unattested");
    *payload_fd = memfd;
    *len_out = received;
    set_reason(reason_out, reason_cap, "ok");

    continuity_crypto_session_wipe(&sess);
    continuity_trust_wipe_identity(&local_id);
    return 0;
}

int continuity_crypto_file_stream_send(
    const char *host, uint16_t port, const char *state_dir,
    const char *src_path, const char *transfer_id, const char *batch_id,
    const char *relative_path, uint32_t file_index, uint32_t file_count,
    const char *dup_policy,
    char *peer_id_out, size_t peer_cap,
    char *sha256_out, size_t sha_cap,
    uint64_t *bytes_sent_out, uint64_t *resumed_from_out,
    uint64_t *speed_bps_out,
    char *reason_out, size_t reason_cap) {
    if (!host || port == 0U || !state_dir || !src_path || !transfer_id) {
        set_reason(reason_out, reason_cap, "stream-send-args");
        return -1;
    }
    uint64_t total_bytes = 0U;
    if (synapse_fstr_file_size(src_path, &total_bytes) != 0 || total_bytes == 0U) {
        set_reason(reason_out, reason_cap, "stream-file-invalid");
        return -1;
    }
    char rev[96] = {0};
    if (synapse_activity_hash_file_sha256(src_path, rev) != 0 || strncmp(rev, "sha256:", 7) != 0) {
        set_reason(reason_out, reason_cap, "sha256-compute");
        return -1;
    }
    const char *sha64 = rev + 7;
    if (sha256_out && sha_cap > 0U) copy_bounded_str(sha256_out, sha_cap, sha64);

    char fname[256] = {0};
    const char *slash = strrchr(src_path, '/');
    copy_bounded_str(fname, sizeof(fname), slash ? slash + 1 : src_path);

    continuity_identity_key local_id;
    continuity_trust_store store;
    if (continuity_trust_load_or_create_identity(state_dir, &local_id) != 0 ||
        continuity_trust_store_load(state_dir, &store) != 0) {
        set_reason(reason_out, reason_cap, "trust-load");
        return -1;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        continuity_trust_wipe_identity(&local_id);
        set_reason(reason_out, reason_cap, "socket");
        return -1;
    }
    struct timeval tv = { .tv_sec = 10, .tv_usec = 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        continuity_trust_wipe_identity(&local_id);
        set_reason(reason_out, reason_cap, "connect");
        return -1;
    }

    continuity_crypto_session sess;
    int hrc = continuity_crypto_handshake(fd, true, &local_id, &store, true,
                                          &sess, reason_out, reason_cap);
    continuity_trust_wipe_identity(&local_id);
    if (hrc != 0) {
        close(fd);
        return -1;
    }
    if (peer_id_out && peer_cap > 0U) copy_bounded_str(peer_id_out, peer_cap, sess.remote_peer_id);

    json_object *offer = json_object_new_object();
    json_object_object_add(offer, "mime", json_object_new_string(SYNAPSE_FILE_STREAM_MIME_V2));
    json_object_object_add(offer, "mode", json_object_new_string(SYNAPSE_FILE_STREAM_MODE_V2));
    json_object_object_add(offer, "transferId", json_object_new_string(transfer_id));
    json_object_object_add(offer, "batchId", json_object_new_string(batch_id ? batch_id : transfer_id));
    json_object_object_add(offer, "relativePath", json_object_new_string(relative_path ? relative_path : fname));
    json_object_object_add(offer, "fileName", json_object_new_string(fname));
    json_object_object_add(offer, "totalBytes", json_object_new_int64((int64_t)total_bytes));
    json_object_object_add(offer, "sha256", json_object_new_string(sha64));
    json_object_object_add(offer, "fileIndex", json_object_new_int((int)file_index));
    json_object_object_add(offer, "fileCount", json_object_new_int((int)file_count));
    json_object_object_add(offer, "duplicatePolicy", json_object_new_string(dup_policy ? dup_policy : "rename"));
    const char *offer_str = json_object_to_json_string_ext(offer, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    int src_rc = offer_str ? continuity_crypto_send_record(&sess, fd, (const uint8_t *)offer_str, strlen(offer_str)) : -1;
    json_object_put(offer);
    if (src_rc != 0) {
        continuity_crypto_session_wipe(&sess);
        close(fd);
        set_reason(reason_out, reason_cap, "offer-send");
        return -1;
    }

    uint8_t resp[512];
    size_t rlen = 0U;
    if (continuity_crypto_recv_record(&sess, fd, resp, sizeof(resp) - 1U, &rlen) != 0) {
        continuity_crypto_session_wipe(&sess);
        close(fd);
        set_reason(reason_out, reason_cap, "grant-missing");
        return -1;
    }
    resp[rlen] = '\0';
    json_object *gr = json_tokener_parse((const char *)resp);
    json_object *jok = NULL, *joff = NULL, *jerr = NULL;
    if (!gr || !json_object_object_get_ex(gr, "ok", &jok) || !json_object_get_boolean(jok)) {
        if (gr && json_object_object_get_ex(gr, "error", &jerr) && json_object_is_type(jerr, json_type_string))
            set_reason(reason_out, reason_cap, json_object_get_string(jerr));
        else
            set_reason(reason_out, reason_cap, "grant-rejected");
        if (gr) json_object_put(gr);
        continuity_crypto_session_wipe(&sess);
        close(fd);
        return -1;
    }
    uint64_t resume_offset = 0U;
    if (json_object_object_get_ex(gr, "resumeOffset", &joff) && json_object_is_type(joff, json_type_int)) {
        int64_t ro = json_object_get_int64(joff);
        if (ro > 0 && (uint64_t)ro <= total_bytes) resume_offset = (uint64_t)ro;
    }
    json_object_put(gr);
    if (resumed_from_out) *resumed_from_out = resume_offset;

    int sfd = open(src_path, O_RDONLY);
    if (sfd < 0 || lseek(sfd, (off_t)resume_offset, SEEK_SET) < 0) {
        if (sfd >= 0) close(sfd);
        continuity_crypto_session_wipe(&sess);
        close(fd);
        set_reason(reason_out, reason_cap, "source-seek-failed");
        return -1;
    }

    uint64_t abort_after = 0U;
    const char *env_abort = getenv("SYNAPSE_TEST_ABORT_AFTER_BYTES");
    if (env_abort && env_abort[0]) abort_after = strtoull(env_abort, NULL, 10);

    uint8_t *chunk = malloc(SYNAPSE_FILE_STREAM_CHUNK_SIZE);
    if (!chunk) {
        close(sfd);
        continuity_crypto_session_wipe(&sess);
        close(fd);
        set_reason(reason_out, reason_cap, "no-memory");
        return -1;
    }

    uint64_t sent = 0U;
    uint64_t t_start = (uint64_t)time(NULL);
    while (resume_offset + sent < total_bytes) {
        size_t to_read = SYNAPSE_FILE_STREAM_CHUNK_SIZE;
        if (abort_after > 0U && sent + to_read > abort_after) {
            to_read = (size_t)(abort_after - sent);
        }
        if (to_read == 0U) {
            free(chunk);
            close(sfd);
            continuity_crypto_session_wipe(&sess);
            close(fd);
            set_reason(reason_out, reason_cap, "test-aborted-mid-stream");
            return -1;
        }
        ssize_t n = read(sfd, chunk, to_read);
        if (n <= 0 || continuity_crypto_send_record(&sess, fd, chunk, (size_t)n) != 0) {
            free(chunk);
            close(sfd);
            continuity_crypto_session_wipe(&sess);
            close(fd);
            set_reason(reason_out, reason_cap, "chunk-send-failed");
            return -1;
        }
        sent += (uint64_t)n;
        if (abort_after > 0U && sent >= abort_after) {
            free(chunk);
            close(sfd);
            continuity_crypto_session_wipe(&sess);
            close(fd);
            set_reason(reason_out, reason_cap, "test-aborted-mid-stream");
            return -1;
        }
    }
    free(chunk);
    close(sfd);

    uint8_t ack[256];
    size_t ack_len = 0U;
    if (continuity_crypto_recv_record(&sess, fd, ack, sizeof(ack) - 1U, &ack_len) != 0) {
        continuity_crypto_session_wipe(&sess);
        close(fd);
        set_reason(reason_out, reason_cap, "ack-missing");
        return -1;
    }
    ack[ack_len] = '\0';
    bool ack_ok = (strstr((const char *)ack, "\"ok\":true") != NULL);
    continuity_crypto_session_wipe(&sess);
    close(fd);
    if (!ack_ok) {
        set_reason(reason_out, reason_cap, "ack-rejected");
        return -1;
    }
    uint64_t elapsed = (uint64_t)time(NULL) - t_start;
    if (bytes_sent_out) *bytes_sent_out = sent;
    if (speed_bps_out) *speed_bps_out = sent / (elapsed > 0U ? elapsed : 1U);
    set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int continuity_crypto_peer_receive_meta(int peer_fd, const char *state_dir, bool require_trusted,
                                        char *peer_id_out, size_t peer_cap,
                                        char *mime_out, size_t mime_cap,
                                        char *file_name_out, size_t fname_cap,
                                        char *sha256_out, size_t sha_cap,
                                        int *payload_fd, uint64_t *len_out,
                                        char *fingerprint_out, size_t fp_cap,
                                        bool *origin_proven_out,
                                        char *trust_out, size_t trust_cap,
                                        char *reason_out, size_t reason_cap) {
    return continuity_crypto_peer_receive_meta_or_stream(
        peer_fd, state_dir, require_trusted,
        peer_id_out, peer_cap, mime_out, mime_cap,
        file_name_out, fname_cap, sha256_out, sha_cap,
        payload_fd, len_out, fingerprint_out, fp_cap,
        origin_proven_out, trust_out, trust_cap,
        NULL, NULL, NULL, reason_out, reason_cap);
}

int continuity_crypto_input_stream_open_fd(int net_fd, const char *state_dir,
                                           const char *expected_peer_id,
                                           int *stream_fd_out,
                                           char *verified_peer_out, size_t vpeer_cap,
                                           char *reason_out, size_t reason_cap) {
    if (stream_fd_out) *stream_fd_out = -1;
    if (verified_peer_out && vpeer_cap) verified_peer_out[0] = '\0';
    if (net_fd < 0 || !state_dir || !expected_peer_id || !stream_fd_out) {
        set_reason(reason_out, reason_cap, "invalid-arguments");
        return -1;
    }
    set_socket_io_timeout(net_fd, 5);

    continuity_identity_key local_id;
    continuity_trust_store store;
    if (continuity_trust_load_or_create_identity(state_dir, &local_id) != 0 ||
        continuity_trust_store_load(state_dir, &store) != 0) {
        continuity_trust_wipe_identity(&local_id);
        set_reason(reason_out, reason_cap, "identity-or-trust-load");
        return -1;
    }

    continuity_crypto_session sess;
    memset(&sess, 0, sizeof(sess));
    if (continuity_crypto_handshake(net_fd, true, &local_id, &store, true,
                                    &sess, reason_out, reason_cap) != 0) {
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    if (sess.trust_verdict != CONTINUITY_TRUST_VERIFIED ||
        strcmp(sess.remote_peer_id, expected_peer_id) != 0) {
        set_reason(reason_out, reason_cap, "peer-identity-mismatch");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    const char req[] = "{\"mime\":\"" CONTINUITY_INPUT_STREAM_MIME "\",\"mode\":\"stream\"}";
    if (continuity_crypto_send_record(&sess, net_fd, (const uint8_t *)req, sizeof(req) - 1U) != 0) {
        set_reason(reason_out, reason_cap, "stream-req-send");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    uint8_t ack_buf[128];
    size_t ack_len = 0U;
    if (continuity_crypto_recv_record(&sess, net_fd, ack_buf, sizeof(ack_buf) - 1U, &ack_len) != 0) {
        set_reason(reason_out, reason_cap, "stream-ack-recv");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    ack_buf[ack_len] = '\0';
    if (strstr((const char *)ack_buf, "\"ok\":true") == NULL) {
        set_reason(reason_out, reason_cap, "stream-refused");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    int app_fd = -1;
    if (spawn_crypto_stream_bridge(net_fd, &sess, &app_fd) != 0) {
        set_reason(reason_out, reason_cap, "stream-bridge-spawn");
        continuity_crypto_session_wipe(&sess);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    copy_bounded_str(verified_peer_out, vpeer_cap, sess.remote_peer_id);
    continuity_crypto_session_wipe(&sess);
    continuity_trust_wipe_identity(&local_id);
    *stream_fd_out = app_fd;
    set_reason(reason_out, reason_cap, "ok");
    return 0;
}

int continuity_crypto_peer_receive(int peer_fd, const char *state_dir, bool require_trusted,
                                   char *peer_id_out, size_t peer_cap,
                                   char *mime_out, size_t mime_cap,
                                   int *payload_fd, uint64_t *len_out,
                                   char *fingerprint_out, size_t fp_cap,
                                   bool *origin_proven_out,
                                   char *trust_out, size_t trust_cap,
                                   char *reason_out, size_t reason_cap) {
    return continuity_crypto_peer_receive_meta(peer_fd, state_dir, require_trusted,
                                               peer_id_out, peer_cap,
                                               mime_out, mime_cap,
                                               NULL, 0U, NULL, 0U,
                                               payload_fd, len_out,
                                               fingerprint_out, fp_cap,
                                               origin_proven_out, trust_out, trust_cap,
                                               reason_out, reason_cap);
}

int continuity_crypto_client_send_fd(const char *host, uint16_t port, const char *state_dir,
                                     int in_fd, uint64_t total, const char *mime,
                                     const char *file_name, const char *sha256_hex,
                                     bool require_trusted,
                                     char *remote_peer_out, size_t rpeer_cap,
                                     char *remote_fp_out, size_t rfp_cap,
                                     uint64_t *bytes_out,
                                     char *reason_out, size_t reason_cap) {
    if (remote_peer_out && rpeer_cap) remote_peer_out[0] = '\0';
    if (remote_fp_out && rfp_cap) remote_fp_out[0] = '\0';
    if (bytes_out) *bytes_out = 0;

    if (!host || port == 0U || !state_dir || in_fd < 0 ||
        total == 0U || total > CONTINUITY_NATIVE_MAX_TRANSFER ||
        !continuity_mime_valid(mime)) {
        set_reason(reason_out, reason_cap, "invalid-arguments");
        return -1;
    }
    if (file_name && file_name[0] && !continuity_file_name_valid(file_name)) {
        set_reason(reason_out, reason_cap, "invalid-filename");
        return -1;
    }
    if (sha256_hex && sha256_hex[0] && !continuity_sha256_hex_valid(sha256_hex)) {
        set_reason(reason_out, reason_cap, "invalid-sha256");
        return -1;
    }
    if (lseek(in_fd, 0, SEEK_SET) < 0) {
        set_reason(reason_out, reason_cap, "input-lseek");
        return -1;
    }

    union {
        struct sockaddr_in v4;
        struct sockaddr_in6 v6;
    } addr;
    memset(&addr, 0, sizeof(addr));
    int family = AF_INET;
    socklen_t alen = 0;
    if (inet_pton(AF_INET, host, &addr.v4.sin_addr) == 1) {
        addr.v4.sin_family = AF_INET;
        addr.v4.sin_port = htons(port);
        alen = sizeof(addr.v4);
        family = AF_INET;
    } else if (inet_pton(AF_INET6, host, &addr.v6.sin6_addr) == 1) {
        addr.v6.sin6_family = AF_INET6;
        addr.v6.sin6_port = htons(port);
        alen = sizeof(addr.v6);
        family = AF_INET6;
    } else {
        set_reason(reason_out, reason_cap, "invalid-address");
        return -1;
    }

    continuity_identity_key local_id;
    continuity_trust_store store;
    if (continuity_trust_load_or_create_identity(state_dir, &local_id) != 0 ||
        continuity_trust_store_load(state_dir, &store) != 0) {
        continuity_trust_wipe_identity(&local_id);
        set_reason(reason_out, reason_cap, "identity-or-trust-load");
        return -1;
    }

    int fd = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        continuity_trust_wipe_identity(&local_id);
        set_reason(reason_out, reason_cap, "socket");
        return -1;
    }
    set_socket_io_timeout(fd, 5);
    if (connect(fd, (struct sockaddr *)&addr, alen) != 0) {
        close(fd);
        continuity_trust_wipe_identity(&local_id);
        set_reason(reason_out, reason_cap, "connect-failed");
        return -1;
    }

    continuity_crypto_session sess;
    memset(&sess, 0, sizeof(sess));
    if (continuity_crypto_handshake(fd, true, &local_id, &store, require_trusted,
                                    &sess, reason_out, reason_cap) != 0) {
        continuity_crypto_session_wipe(&sess);
        close(fd);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    json_object *meta = json_object_new_object();
    json_object_object_add(meta, "mime", json_object_new_string(mime));
    json_object_object_add(meta, "bytes", json_object_new_int64((int64_t)total));
    if (file_name && file_name[0])
        json_object_object_add(meta, "fileName", json_object_new_string(file_name));
    if (sha256_hex && sha256_hex[0])
        json_object_object_add(meta, "sha256", json_object_new_string(sha256_hex));
    const char *meta_str = json_object_to_json_string_ext(
        meta, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    int mrc = meta_str ? continuity_crypto_send_record(&sess, fd, (const uint8_t *)meta_str,
                                                       strlen(meta_str))
                       : -1;
    json_object_put(meta);
    if (mrc != 0) {
        set_reason(reason_out, reason_cap, "meta-send");
        continuity_crypto_session_wipe(&sess);
        close(fd);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    const size_t chunk_cap = 32768U;
    uint8_t *buf = malloc(chunk_cap);
    if (!buf) {
        set_reason(reason_out, reason_cap, "no-memory");
        continuity_crypto_session_wipe(&sess);
        close(fd);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    uint64_t sent = 0;
    while (sent < total) {
        ssize_t n = read(in_fd, buf, chunk_cap);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            set_reason(reason_out, reason_cap, "input-read");
            continuity_crypto_session_wipe(&sess);
            close(fd);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        if (n == 0) break;
        if (continuity_crypto_send_record(&sess, fd, buf, (size_t)n) != 0) {
            free(buf);
            set_reason(reason_out, reason_cap, "chunk-send");
            continuity_crypto_session_wipe(&sess);
            close(fd);
            continuity_trust_wipe_identity(&local_id);
            return -1;
        }
        sent += (uint64_t)n;
    }
    free(buf);

    if (sent != total) {
        set_reason(reason_out, reason_cap, "short-read");
        continuity_crypto_session_wipe(&sess);
        close(fd);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    uint8_t ack_buf[128];
    size_t ack_len = 0;
    if (continuity_crypto_recv_record(&sess, fd, ack_buf, sizeof(ack_buf) - 1U, &ack_len) != 0) {
        set_reason(reason_out, reason_cap, "ack-missing");
        continuity_crypto_session_wipe(&sess);
        close(fd);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }
    ack_buf[ack_len] = '\0';
    if (strstr((const char *)ack_buf, "\"ok\":true") == NULL) {
        set_reason(reason_out, reason_cap, "ack-rejected");
        continuity_crypto_session_wipe(&sess);
        close(fd);
        continuity_trust_wipe_identity(&local_id);
        return -1;
    }

    copy_bounded_str(remote_peer_out, rpeer_cap, sess.remote_peer_id);
    copy_bounded_str(remote_fp_out, rfp_cap, sess.remote_fingerprint);
    if (bytes_out) *bytes_out = sent;
    set_reason(reason_out, reason_cap, "ok");

    continuity_crypto_session_wipe(&sess);
    close(fd);
    continuity_trust_wipe_identity(&local_id);
    return 0;
}

int continuity_crypto_client_send(const char *host, uint16_t port, const char *state_dir,
                                  const char *in_path, const char *mime, bool require_trusted,
                                  char *remote_peer_out, size_t rpeer_cap,
                                  char *remote_fp_out, size_t rfp_cap,
                                  uint64_t *bytes_out,
                                  char *reason_out, size_t reason_cap) {
    if (remote_peer_out && rpeer_cap) remote_peer_out[0] = '\0';
    if (remote_fp_out && rfp_cap) remote_fp_out[0] = '\0';
    if (bytes_out) *bytes_out = 0;

    if (!host || port == 0U || !state_dir || !in_path || !continuity_mime_valid(mime)) {
        set_reason(reason_out, reason_cap, "invalid-arguments");
        return -1;
    }

    int in_fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (in_fd < 0) {
        set_reason(reason_out, reason_cap, "input-open");
        return -1;
    }
    struct stat st;
    if (fstat(in_fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uint64_t)st.st_size > CONTINUITY_NATIVE_MAX_TRANSFER) {
        close(in_fd);
        set_reason(reason_out, reason_cap, "input-invalid");
        return -1;
    }
    uint64_t total = (uint64_t)st.st_size;
    char sha256[CONTINUITY_SHA256_HEX_LEN] = "";
    char fname[CONTINUITY_FILE_NAME_LEN] = "";
    if (continuity_fd_sha256_hex(in_fd, total, sha256) != 0) {
        close(in_fd);
        set_reason(reason_out, reason_cap, "sha256-compute");
        return -1;
    }
    if (strncmp(mime, "application/x-synapse-", 22) != 0) {
        (void)continuity_file_basename_sanitize(in_path, fname, sizeof(fname));
    }
    int rc = continuity_crypto_client_send_fd(host, port, state_dir, in_fd, total, mime,
                                              fname[0] ? fname : NULL, sha256,
                                              require_trusted, remote_peer_out, rpeer_cap,
                                              remote_fp_out, rfp_cap, bytes_out,
                                              reason_out, reason_cap);
    close(in_fd);
    return rc;
}
