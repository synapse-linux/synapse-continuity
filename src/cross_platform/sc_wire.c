// SPDX-License-Identifier: MIT
// Cross-platform SYC4 wire protocol and canonical JSON stores (state.json,
// trusted-peers.json, activity-handoffs.json, find-ring.json, peer-media.json).

#include "sc_wire.h"
#include "sc_crypto.h"
#include "sc_json.h"
#include "pairing_grants.h"
#include "file_stream_v2.h"
#include "clipboard_sync_v2.h"
#include "synapse/continuity_handoff_sdk.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SYC4_MAGIC "SYC4"
#define SYC4_HELLO_LEN 148U
#define SYC4_RECORD_HDR 12U
#define SYC4_MAX_RECORD (64U * 1024U)
#define SYC4_TAG_LEN 16U

enum {
    SC_TRUST_UNKNOWN = 0,
    SC_TRUST_VERIFIED = 1,
    SC_TRUST_REVOKED = 2,
    SC_TRUST_MISMATCH = 3
};

static void set_reason(char *out, size_t cap, const char *msg) {
    if (out && cap > 0U) snprintf(out, cap, "%s", msg ? msg : "failed");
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

void sc_hex_encode(const uint8_t *in, size_t len, char *out) {
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[i * 2U] = hx[(in[i] >> 4) & 0x0FU];
        out[i * 2U + 1U] = hx[in[i] & 0x0FU];
    }
    out[len * 2U] = '\0';
}

static int hex_nib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool sc_hex_decode_32(const char *hex, uint8_t out[32]) {
    if (!hex || strlen(hex) != 64U) return false;
    for (size_t i = 0; i < 32U; ++i) {
        int hi = hex_nib(hex[i * 2U]);
        int lo = hex_nib(hex[i * 2U + 1U]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

void sc_pubkey_fingerprint(const uint8_t pub[32], char out[72]) {
    uint8_t digest[32];
    sc_sha256(pub, 32U, digest);
    memcpy(out, "sha256:", 7U);
    sc_hex_encode(digest, 32U, out + 7U);
}

void sc_compute_sas(const char *id_a, const uint8_t pub_a[32],
                    const char *id_b, const uint8_t pub_b[32],
                    char sas_out[16]) {
    int cmp = strcmp(id_a, id_b);
    if (cmp == 0) cmp = memcmp(pub_a, pub_b, 32U);
    const char *first_id = cmp <= 0 ? id_a : id_b;
    const uint8_t *first_pub = cmp <= 0 ? pub_a : pub_b;
    const char *second_id = cmp <= 0 ? id_b : id_a;
    const uint8_t *second_pub = cmp <= 0 ? pub_b : pub_a;

    static const char domain[] = "synapse.continuity.sas/v1";
    sc_sha256_ctx ctx;
    uint8_t digest[32];
    sc_sha256_init(&ctx);
    sc_sha256_update(&ctx, domain, sizeof(domain));
    sc_sha256_update(&ctx, first_id, strlen(first_id) + 1U);
    sc_sha256_update(&ctx, first_pub, 32U);
    sc_sha256_update(&ctx, second_id, strlen(second_id) + 1U);
    sc_sha256_update(&ctx, second_pub, 32U);
    sc_sha256_final(&ctx, digest);

    uint32_t v = get_be32(digest) % 1000000U;
    snprintf(sas_out, 16U, "%03u-%03u", v / 1000U, v % 1000U);
}

/* =========================================================================
 * 1. Persistent Ed25519 Identity & Trust Store (compatible with trust.c)
 * ========================================================================= */

bool sc_load_or_create_identity(const char *state_dir, sc_identity *out) {
    if (!state_dir || !out) return false;
    memset(out, 0, sizeof(*out));
    if (!sc_mkdir_private_p(state_dir)) return false;
    if (!sc_machine_peer_id(state_dir, out->peer_id, sizeof(out->peer_id))) return false;

    char key_path[SC_PATH_MAX];
    snprintf(key_path, sizeof(key_path), "%s/identity-ed25519.key", state_dir);

    size_t flen = 0U;
    uint8_t *raw = sc_read_file_bounded(key_path, 256U, &flen);
    if (raw) {
        while (flen > 0U && (raw[flen - 1U] == '\n' || raw[flen - 1U] == '\r' || raw[flen - 1U] == ' '))
            raw[--flen] = '\0';
        bool ok = (flen == 64U) && sc_hex_decode_32((const char *)raw, out->seed) &&
                  sc_ed25519_public_from_seed(out->seed, out->pub);
        sc_secure_zero(raw, flen);
        free(raw);
        if (ok) {
            sc_hex_encode(out->pub, 32U, out->pub_hex);
            sc_pubkey_fingerprint(out->pub, out->fingerprint);
            return true;
        }
    }

    if (!sc_ed25519_keygen(out->seed, out->pub)) return false;
    char seed_hex[66];
    sc_hex_encode(out->seed, 32U, seed_hex);
    seed_hex[64] = '\n';
    seed_hex[65] = '\0';
    bool saved = sc_write_file_atomic_private(key_path, seed_hex, 65U);
    sc_secure_zero(seed_hex, sizeof(seed_hex));
    if (!saved) return false;

    sc_hex_encode(out->pub, 32U, out->pub_hex);
    sc_pubkey_fingerprint(out->pub, out->fingerprint);
    return true;
}

static sc_json *load_json_store(const char *state_dir, const char *fname, const char *schema) {
    char path[SC_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", state_dir, fname);
    size_t len = 0U;
    uint8_t *buf = sc_read_file_bounded(path, 512U * 1024U, &len);
    if (!buf) return NULL;
    sc_json *doc = sc_json_parse((const char *)buf, len);
    free(buf);
    if (!doc || sc_json_get_type(doc) != SC_JSON_OBJECT) {
        sc_json_free(doc);
        return NULL;
    }
    const char *got_schema = sc_json_obj_str(doc, "schema", "");
    if (strcmp(got_schema, schema) != 0) {
        sc_json_free(doc);
        return NULL;
    }
    return doc;
}

static bool save_json_store(const char *state_dir, const char *fname, const sc_json *doc) {
    size_t len = 0U;
    char *txt = sc_json_stringify(doc, &len);
    if (!txt) return false;
    char path[SC_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", state_dir, fname);
    bool ok = sc_write_file_atomic_private(path, txt, len);
    free(txt);
    return ok;
}

int sc_trust_verify_peer(const char *state_dir, const char *peer_id, const uint8_t pub[32]) {
    sc_json *doc = load_json_store(state_dir, "trusted-peers.json", "synapse.continuity.trust-store/v1");
    if (!doc) return SC_TRUST_UNKNOWN;
    const sc_json *peers = sc_json_object_get(doc, "peers");
    size_t n = sc_json_array_len(peers);
    int verdict = SC_TRUST_UNKNOWN;
    for (size_t i = 0; i < n; ++i) {
        const sc_json *p = sc_json_array_at(peers, i);
        const char *pid = sc_json_obj_str(p, "peerId", "");
        if (strcmp(pid, peer_id) != 0) continue;
        const char *status = sc_json_obj_str(p, "status", "trusted");
        uint8_t stored_pub[32];
        if (!sc_hex_decode_32(sc_json_obj_str(p, "pubkeyHex", ""), stored_pub)) {
            verdict = SC_TRUST_MISMATCH;
            break;
        }
        if (strcmp(status, "revoked") == 0) {
            verdict = SC_TRUST_REVOKED;
            break;
        }
        verdict = (memcmp(stored_pub, pub, 32U) == 0) ? SC_TRUST_VERIFIED : SC_TRUST_MISMATCH;
        break;
    }
    sc_json_free(doc);
    return verdict;
}

bool sc_trust_add_peer(const char *state_dir, const char *peer_id,
                       const char *pub_hex, const char *label) {
    uint8_t pub[32];
    if (!sc_peer_id_valid(peer_id) || !sc_hex_decode_32(pub_hex, pub)) return false;
    char low_hex[65], fp[72];
    sc_hex_encode(pub, 32U, low_hex);
    sc_pubkey_fingerprint(pub, fp);

    sc_json *doc = load_json_store(state_dir, "trusted-peers.json", "synapse.continuity.trust-store/v1");
    if (!doc) {
        doc = sc_json_new_object();
        sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.trust-store/v1"));
        sc_json_object_set(doc, "peers", sc_json_new_array());
    }
    sc_json *peers = sc_json_object_get_mut(doc, "peers");
    if (!peers) {
        peers = sc_json_new_array();
        sc_json_object_set(doc, "peers", peers);
    }

    uint64_t now = sc_now_epoch();
    bool updated = false;
    for (size_t i = 0; i < sc_json_array_len(peers); ++i) {
        sc_json *p = sc_json_array_at_mut(peers, i);
        if (strcmp(sc_json_obj_str(p, "peerId", ""), peer_id) == 0) {
            sc_json_object_set(p, "pubkeyHex", sc_json_new_string(low_hex));
            sc_json_object_set(p, "fingerprint", sc_json_new_string(fp));
            sc_json_object_set(p, "label", sc_json_new_string(label ? label : ""));
            sc_json_object_set(p, "status", sc_json_new_string("trusted"));
            sc_json_object_set(p, "pairedAt", sc_json_new_int((int64_t)now));
            sc_json_object_set(p, "revokedAt", sc_json_new_int(0));
            updated = true;
            break;
        }
    }
    if (!updated) {
        sc_json *p = sc_json_new_object();
        sc_json_object_set(p, "peerId", sc_json_new_string(peer_id));
        sc_json_object_set(p, "pubkeyHex", sc_json_new_string(low_hex));
        sc_json_object_set(p, "fingerprint", sc_json_new_string(fp));
        sc_json_object_set(p, "label", sc_json_new_string(label ? label : ""));
        sc_json_object_set(p, "status", sc_json_new_string("trusted"));
        sc_json_object_set(p, "pairedAt", sc_json_new_int((int64_t)now));
        sc_json_object_set(p, "revokedAt", sc_json_new_int(0));
        sc_json_array_append(peers, p);
    }
    bool ok = save_json_store(state_dir, "trusted-peers.json", doc);
    sc_json_free(doc);
    return ok;
}

bool sc_trust_revoke_peer(const char *state_dir, const char *peer_id) {
    if (!sc_peer_id_valid(peer_id)) return false;
    sc_json *doc = load_json_store(state_dir, "trusted-peers.json", "synapse.continuity.trust-store/v1");
    if (!doc) return false;
    sc_json *peers = sc_json_object_get_mut(doc, "peers");
    bool found = false;
    for (size_t i = 0; i < sc_json_array_len(peers); ++i) {
        sc_json *p = sc_json_array_at_mut(peers, i);
        if (strcmp(sc_json_obj_str(p, "peerId", ""), peer_id) == 0) {
            sc_json_object_set(p, "status", sc_json_new_string("revoked"));
            sc_json_object_set(p, "revokedAt", sc_json_new_int((int64_t)sc_now_epoch()));
            found = true;
            break;
        }
    }
    bool ok = found && save_json_store(state_dir, "trusted-peers.json", doc);
    sc_json_free(doc);
    return ok;
}

bool sc_trust_resolve_endpoint(const char *state_dir, const char *peer_id,
                               char *host_out, size_t host_cap, uint16_t *port_out) {
    /* Optional endpoint book in endpoints.json for LAN environments without mDNS */
    sc_json *doc = load_json_store(state_dir, "endpoints.json", "synapse.continuity.endpoints/v1");
    if (!doc) return false;
    const sc_json *eps = sc_json_object_get(doc, "endpoints");
    bool found = false;
    for (size_t i = 0; i < sc_json_array_len(eps); ++i) {
        const sc_json *e = sc_json_array_at(eps, i);
        if (strcmp(sc_json_obj_str(e, "peerId", ""), peer_id) == 0) {
            const char *h = sc_json_obj_str(e, "host", "");
            int64_t p = sc_json_obj_int(e, "port", 0);
            if (h[0] && p > 0 && p <= 65535) {
                snprintf(host_out, host_cap, "%s", h);
                *port_out = (uint16_t)p;
                found = true;
                break;
            }
        }
    }
    sc_json_free(doc);
    return found;
}

/* =========================================================================
 * 2. SYC4 Handshake & ChaCha20-Poly1305 Record Framing
 * ========================================================================= */

typedef struct {
    char remote_peer_id[48];
    uint8_t remote_pub[32];
    char remote_fp[72];
    int trust_verdict;
    uint8_t tx_key[32];
    uint8_t rx_key[32];
    uint8_t tx_iv[12];
    uint8_t rx_iv[12];
    uint64_t tx_seq;
    uint64_t rx_seq;
} syc4_session;

static void build_nonce(const uint8_t base_iv[12], uint64_t seq, uint8_t nonce[12]) {
    memcpy(nonce, base_iv, 12U);
    uint8_t seq_be[8];
    put_be64(seq_be, seq);
    for (size_t i = 0; i < 8U; ++i) nonce[4U + i] ^= seq_be[i];
}

static bool syc4_handshake(sc_socket_t sock, bool is_client, const char *state_dir,
                           const sc_identity *local_id, bool require_trusted,
                           syc4_session *sess, char *reason_out, size_t reason_cap) {
    memset(sess, 0, sizeof(*sess));
    uint8_t eph_priv[32], eph_pub[32];
    if (!sc_x25519_keygen(eph_priv, eph_pub)) {
        set_reason(reason_out, reason_cap, "x25519-keygen-failed");
        return false;
    }

    uint8_t local_hello[SYC4_HELLO_LEN];
    memset(local_hello, 0, sizeof(local_hello));
    memcpy(local_hello, SYC4_MAGIC, 4U);
    snprintf((char *)(local_hello + 4U), 64U, "%s", local_id->peer_id);
    memcpy(local_hello + 68U, local_id->pub, 32U);
    memcpy(local_hello + 100U, eph_pub, 32U);
    if (!sc_random_bytes(local_hello + 132U, 16U)) {
        sc_secure_zero(eph_priv, 32U);
        set_reason(reason_out, reason_cap, "rng-failed");
        return false;
    }

    uint8_t remote_hello[SYC4_HELLO_LEN];
    int io_rc = is_client
        ? (sc_socket_send_exact(sock, local_hello, SYC4_HELLO_LEN) |
           sc_socket_recv_exact(sock, remote_hello, SYC4_HELLO_LEN))
        : (sc_socket_recv_exact(sock, remote_hello, SYC4_HELLO_LEN) |
           sc_socket_send_exact(sock, local_hello, SYC4_HELLO_LEN));
    if (io_rc != 0) {
        sc_secure_zero(eph_priv, 32U);
        set_reason(reason_out, reason_cap, "hello-io-failed");
        return false;
    }

    if (memcmp(remote_hello, SYC4_MAGIC, 4U) != 0) {
        sc_secure_zero(eph_priv, 32U);
        set_reason(reason_out, reason_cap, "bad-hello-magic");
        return false;
    }
    remote_hello[4U + 63U] = '\0';
    const char *r_pid = (const char *)(remote_hello + 4U);
    if (!sc_peer_id_valid(r_pid) || strcmp(r_pid, local_id->peer_id) == 0) {
        sc_secure_zero(eph_priv, 32U);
        set_reason(reason_out, reason_cap, "invalid-remote-peer-id");
        return false;
    }
    size_t r_pid_len = strlen(r_pid);
    if (r_pid_len >= sizeof(sess->remote_peer_id)) {
        sc_secure_zero(eph_priv, 32U);
        set_reason(reason_out, reason_cap, "invalid-remote-peer-id");
        return false;
    }
    memcpy(sess->remote_peer_id, r_pid, r_pid_len + 1U);
    memcpy(sess->remote_pub, remote_hello + 68U, 32U);
    sc_pubkey_fingerprint(sess->remote_pub, sess->remote_fp);

    static const char domain[] = "synapse.continuity.crypto/v1";
    const uint8_t *c_hello = is_client ? local_hello : remote_hello;
    const uint8_t *s_hello = is_client ? remote_hello : local_hello;
    sc_sha256_ctx tctx;
    uint8_t transcript[32];
    sc_sha256_init(&tctx);
    sc_sha256_update(&tctx, domain, sizeof(domain));
    sc_sha256_update(&tctx, c_hello, SYC4_HELLO_LEN);
    sc_sha256_update(&tctx, s_hello, SYC4_HELLO_LEN);
    sc_sha256_final(&tctx, transcript);

    uint8_t local_sig[64], remote_sig[64];
    if (!sc_ed25519_sign(local_id->seed, local_id->pub, transcript, 32U, local_sig)) {
        sc_secure_zero(eph_priv, 32U);
        set_reason(reason_out, reason_cap, "sign-failed");
        return false;
    }
    io_rc = is_client
        ? (sc_socket_send_exact(sock, local_sig, 64U) |
           sc_socket_recv_exact(sock, remote_sig, 64U))
        : (sc_socket_recv_exact(sock, remote_sig, 64U) |
           sc_socket_send_exact(sock, local_sig, 64U));
    if (io_rc != 0) {
        sc_secure_zero(eph_priv, 32U);
        set_reason(reason_out, reason_cap, "sig-io-failed");
        return false;
    }
    if (!sc_ed25519_verify(sess->remote_pub, transcript, 32U, remote_sig)) {
        sc_secure_zero(eph_priv, 32U);
        set_reason(reason_out, reason_cap, "signature-invalid");
        return false;
    }

    sess->trust_verdict = sc_trust_verify_peer(state_dir, sess->remote_peer_id, sess->remote_pub);
    if (require_trusted && sess->trust_verdict != SC_TRUST_VERIFIED) {
        sc_secure_zero(eph_priv, 32U);
        set_reason(reason_out, reason_cap,
                   sess->trust_verdict == SC_TRUST_REVOKED ? "peer-revoked"
                   : (sess->trust_verdict == SC_TRUST_MISMATCH ? "peer-key-mismatch" : "peer-untrusted"));
        return false;
    }

    uint8_t shared[32], km[88];
    bool dh_ok = sc_x25519_derive(eph_priv, remote_hello + 100U, shared);
    sc_secure_zero(eph_priv, 32U);
    if (!dh_ok) {
        set_reason(reason_out, reason_cap, "x25519-derive-failed");
        return false;
    }

    static const char info[] = "synapse.continuity.aead-keys/v1";
    bool kdf_ok = sc_hkdf_sha256(shared, 32U, transcript, 32U,
                                 (const uint8_t *)info, sizeof(info) - 1U, km, 88U);
    sc_secure_zero(shared, 32U);
    if (!kdf_ok) {
        set_reason(reason_out, reason_cap, "hkdf-failed");
        return false;
    }

    if (is_client) {
        memcpy(sess->tx_key, km, 32U);
        memcpy(sess->rx_key, km + 32U, 32U);
        memcpy(sess->tx_iv, km + 64U, 12U);
        memcpy(sess->rx_iv, km + 76U, 12U);
    } else {
        memcpy(sess->rx_key, km, 32U);
        memcpy(sess->tx_key, km + 32U, 32U);
        memcpy(sess->rx_iv, km + 64U, 12U);
        memcpy(sess->tx_iv, km + 76U, 12U);
    }
    sc_secure_zero(km, sizeof(km));
    sess->tx_seq = 1U;
    sess->rx_seq = 1U;
    return true;
}

static bool syc4_send_record(syc4_session *sess, sc_socket_t sock,
                             const uint8_t *pt, size_t len) {
    if (len > SYC4_MAX_RECORD) return false;
    uint8_t *wire = (uint8_t *)malloc(SYC4_RECORD_HDR + len + SYC4_TAG_LEN);
    if (!wire) return false;
    put_be64(wire, sess->tx_seq);
    put_be32(wire + 8U, (uint32_t)len);

    uint8_t nonce[12];
    build_nonce(sess->tx_iv, sess->tx_seq, nonce);
    bool ok = sc_chacha20_poly1305_seal(sess->tx_key, nonce, wire, SYC4_RECORD_HDR,
                                        pt, len, wire + SYC4_RECORD_HDR,
                                        wire + SYC4_RECORD_HDR + len) &&
              sc_socket_send_exact(sock, wire, SYC4_RECORD_HDR + len + SYC4_TAG_LEN) == 0;
    free(wire);
    if (ok) sess->tx_seq++;
    return ok;
}

static bool syc4_recv_record(syc4_session *sess, sc_socket_t sock,
                             uint8_t *out, size_t cap, size_t *len_out) {
    uint8_t hdr[SYC4_RECORD_HDR];
    if (sc_socket_recv_exact(sock, hdr, sizeof(hdr)) != 0) return false;
    uint64_t seq = get_be64(hdr);
    uint32_t pt_len = get_be32(hdr + 8U);
    if (seq != sess->rx_seq || pt_len > SYC4_MAX_RECORD || pt_len > cap) return false;

    uint8_t *ct = (uint8_t *)malloc((size_t)pt_len + SYC4_TAG_LEN);
    if (!ct) return false;
    if (sc_socket_recv_exact(sock, ct, (size_t)pt_len + SYC4_TAG_LEN) != 0) {
        free(ct);
        return false;
    }
    uint8_t nonce[12];
    build_nonce(sess->rx_iv, seq, nonce);
    bool ok = sc_chacha20_poly1305_open(sess->rx_key, nonce, hdr, SYC4_RECORD_HDR,
                                        ct, pt_len, ct + pt_len, out);
    free(ct);
    if (!ok) return false;
    sess->rx_seq++;
    *len_out = (size_t)pt_len;
    return true;
}

bool sc_syc4_send_payload(const char *state_dir, const char *host, uint16_t port,
                          const char *mime, const char *file_name,
                          const uint8_t *payload, size_t payload_len,
                          bool require_trusted,
                          char *remote_peer_out, size_t rpeer_cap,
                          char *reason_out, size_t reason_cap) {
    if (!state_dir || !host || port == 0U || !mime || !payload ||
        payload_len == 0U || payload_len > SC_TRANSFER_MAX_BYTES) {
        set_reason(reason_out, reason_cap, "invalid-arguments");
        return false;
    }
    sc_identity local_id;
    if (!sc_load_or_create_identity(state_dir, &local_id)) {
        set_reason(reason_out, reason_cap, "identity-load");
        return false;
    }

    uint8_t sha[32];
    char sha_hex[65];
    sc_sha256(payload, payload_len, sha);
    sc_hex_encode(sha, 32U, sha_hex);

    sc_socket_t sock = sc_tcp_connect(host, port, 5000);
    if (sock == SC_INVALID_SOCKET) {
        sc_secure_zero(&local_id, sizeof(local_id));
        set_reason(reason_out, reason_cap, "connect-failed");
        return false;
    }

    syc4_session sess;
    if (!syc4_handshake(sock, true, state_dir, &local_id, require_trusted,
                        &sess, reason_out, reason_cap)) {
        sc_secure_zero(&sess, sizeof(sess));
        sc_secure_zero(&local_id, sizeof(local_id));
        sc_socket_close(sock);
        return false;
    }
    sc_secure_zero(&local_id, sizeof(local_id));

    sc_json *meta = sc_json_new_object();
    sc_json_object_set(meta, "mime", sc_json_new_string(mime));
    sc_json_object_set(meta, "bytes", sc_json_new_int((int64_t)payload_len));
    if (file_name && file_name[0])
        sc_json_object_set(meta, "fileName", sc_json_new_string(file_name));
    sc_json_object_set(meta, "sha256", sc_json_new_string(sha_hex));
    size_t mlen = 0U;
    char *mstr = sc_json_stringify(meta, &mlen);
    sc_json_free(meta);

    bool ok = mstr && syc4_send_record(&sess, sock, (const uint8_t *)mstr, mlen);
    free(mstr);
    if (!ok) {
        set_reason(reason_out, reason_cap, "meta-send");
        sc_secure_zero(&sess, sizeof(sess));
        sc_socket_close(sock);
        return false;
    }

    size_t off = 0U;
    while (off < payload_len) {
        size_t chunk = (payload_len - off > 32768U) ? 32768U : (payload_len - off);
        if (!syc4_send_record(&sess, sock, payload + off, chunk)) {
            set_reason(reason_out, reason_cap, "chunk-send");
            sc_secure_zero(&sess, sizeof(sess));
            sc_socket_close(sock);
            return false;
        }
        off += chunk;
    }

    uint8_t ack[128];
    size_t ack_len = 0U;
    if (!syc4_recv_record(&sess, sock, ack, sizeof(ack) - 1U, &ack_len)) {
        set_reason(reason_out, reason_cap, "ack-missing");
        sc_secure_zero(&sess, sizeof(sess));
        sc_socket_close(sock);
        return false;
    }
    ack[ack_len] = '\0';
    if (!strstr((const char *)ack, "\"ok\":true")) {
        /* Surface the receiver's refusal code (e.g. capability-denied-by-user) when it is a
         * bounded [a-z0-9-] token; otherwise keep the generic reason. */
        char peer_err[48] = {0};
        const char *ep = strstr((const char *)ack, "\"error\":\"");
        if (ep) {
            ep += 9;
            size_t n = 0U;
            while (ep[n] && ep[n] != '"' && n + 1U < sizeof(peer_err)) {
                char c = ep[n];
                if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) { n = 0U; break; }
                peer_err[n] = c;
                ++n;
            }
            peer_err[n] = '\0';
        }
        set_reason(reason_out, reason_cap, peer_err[0] ? peer_err : "ack-rejected");
        sc_secure_zero(&sess, sizeof(sess));
        sc_socket_close(sock);
        return false;
    }

    if (remote_peer_out && rpeer_cap > 0U)
        snprintf(remote_peer_out, rpeer_cap, "%s", sess.remote_peer_id);
    set_reason(reason_out, reason_cap, "ok");
    sc_secure_zero(&sess, sizeof(sess));
    sc_socket_close(sock);
    return true;
}

/* =========================================================================
 * 3. Server Receive & Canonical Store Routing (state.json / suite stores)
 * ========================================================================= */

static sc_json *load_or_init_state(const char *state_dir) {
    sc_json *doc = load_json_store(state_dir, "state.json", "synapse.continuity.state/v1");
    if (doc) return doc;
    doc = sc_json_new_object();
    sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.state/v1"));
    sc_json_object_set(doc, "revision", sc_json_new_int(1));
    sc_json_object_set(doc, "mutationEnabled", sc_json_new_bool(false));
    sc_json_object_set(doc, "peers", sc_json_new_array());
    sc_json_object_set(doc, "leases", sc_json_new_array());
    sc_json_object_set(doc, "plans", sc_json_new_array());
    sc_json_object_set(doc, "transfers", sc_json_new_array());
    sc_json_object_set(doc, "messages", sc_json_new_array());
    sc_json_object_set(doc, "peerStatus", sc_json_new_array());
    sc_json_object_set(doc, "routes", sc_json_new_array());
    return doc;
}

bool sc_syc4_handle_incoming(const char *state_dir, sc_socket_t peer_sock,
                             const char *source_ip, bool require_trusted,
                             char *summary_json_out, size_t summary_cap,
                             char *reason_out, size_t reason_cap) {
    (void)source_ip;
    if (summary_json_out && summary_cap > 0U) summary_json_out[0] = '\0';
    sc_socket_set_timeout_ms(peer_sock, 5000);

    sc_identity local_id;
    if (!sc_load_or_create_identity(state_dir, &local_id)) {
        set_reason(reason_out, reason_cap, "identity-load");
        return false;
    }

    syc4_session sess;
    if (!syc4_handshake(peer_sock, false, state_dir, &local_id, require_trusted,
                        &sess, reason_out, reason_cap)) {
        sc_secure_zero(&sess, sizeof(sess));
        sc_secure_zero(&local_id, sizeof(local_id));
        return false;
    }
    sc_secure_zero(&local_id, sizeof(local_id));

    uint8_t meta_buf[1024];
    size_t meta_len = 0U;
    if (!syc4_recv_record(&sess, peer_sock, meta_buf, sizeof(meta_buf) - 1U, &meta_len)) {
        sc_secure_zero(&sess, sizeof(sess));
        set_reason(reason_out, reason_cap, "meta-decrypt");
        return false;
    }
    meta_buf[meta_len] = '\0';
    sc_json *meta = sc_json_parse((const char *)meta_buf, meta_len);
    if (!meta) {
        sc_secure_zero(&sess, sizeof(sess));
        set_reason(reason_out, reason_cap, "meta-json");
        return false;
    }

    const char *mime_raw = sc_json_obj_str(meta, "mime", "");
    const char *mode_raw = sc_json_obj_str(meta, "mode", "");
    if (strcmp(mime_raw, SYNAPSE_FILE_STREAM_MIME_V2) == 0 &&
        strcmp(mode_raw, SYNAPSE_FILE_STREAM_MODE_V2) == 0) {
        if (sess.trust_verdict != SC_TRUST_VERIFIED) {
            const char nack[] = "{\"ok\":false,\"error\":\"peer-untrusted\"}";
            (void)syc4_send_record(&sess, peer_sock, (const uint8_t *)nack, sizeof(nack) - 1U);
            sc_json_free(meta);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, "peer-untrusted");
            return false;
        }
        const char *greason = "authorized";
        if (!continuity_grants_check(state_dir, sess.remote_peer_id, CONTINUITY_SCOPE_FILES,
                                     sc_now_epoch(), &greason)) {
            char nack[128];
            int nl = snprintf(nack, sizeof(nack), "{\"ok\":false,\"error\":\"%s\",\"scope\":\"files\"}", greason);
            if (nl > 0 && (size_t)nl < sizeof(nack))
                (void)syc4_send_record(&sess, peer_sock, (const uint8_t *)nack, (size_t)nl);
            sc_json_free(meta);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, greason);
            return false;
        }
        synapse_file_stream_record offer;
        memset(&offer, 0, sizeof(offer));
        snprintf(offer.transfer_id, sizeof(offer.transfer_id), "%s", sc_json_obj_str(meta, "transferId", ""));
        snprintf(offer.batch_id, sizeof(offer.batch_id), "%s", sc_json_obj_str(meta, "batchId", ""));
        snprintf(offer.relative_path, sizeof(offer.relative_path), "%s", sc_json_obj_str(meta, "relativePath", ""));
        sc_sanitize_basename(sc_json_obj_str(meta, "fileName", ""), offer.file_name, sizeof(offer.file_name));
        snprintf(offer.sha256, sizeof(offer.sha256), "%s", sc_json_obj_str(meta, "sha256", ""));
        offer.total_bytes = (uint64_t)sc_json_obj_int(meta, "totalBytes", 0);
        offer.file_index = (uint32_t)sc_json_obj_int(meta, "fileIndex", 0);
        offer.file_count = (uint32_t)sc_json_obj_int(meta, "fileCount", 1);
        (void)synapse_fstr_dup_policy_parse(sc_json_obj_str(meta, "duplicatePolicy", "rename"), &offer.dup_policy);
        sc_json_free(meta);

        uint64_t resume_offset = 0U;
        synapse_file_stream_record rec;
        char prep_reason[64] = {0};
        if (synapse_fstr_prepare_receive(state_dir, sess.remote_peer_id, &offer,
                                         true, "verified", sc_now_epoch(),
                                         &resume_offset, &rec,
                                         prep_reason, sizeof(prep_reason)) != 0) {
            char nack[160];
            int nl = snprintf(nack, sizeof(nack), "{\"ok\":false,\"error\":\"%s\"}",
                              prep_reason[0] ? prep_reason : "stream-prepare-failed");
            if (nl > 0 && (size_t)nl < sizeof(nack))
                (void)syc4_send_record(&sess, peer_sock, (const uint8_t *)nack, (size_t)nl);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, prep_reason[0] ? prep_reason : "stream-prepare-failed");
            return false;
        }
        char grant_msg[160];
        int gl = snprintf(grant_msg, sizeof(grant_msg),
                          "{\"ok\":true,\"resumeOffset\":%" PRIu64 ",\"maxChunk\":%u}",
                          resume_offset, (unsigned)SYNAPSE_FILE_STREAM_CHUNK_SIZE);
        if (gl <= 0 || !syc4_send_record(&sess, peer_sock, (const uint8_t *)grant_msg, (size_t)gl)) {
            (void)synapse_fstr_update_progress(state_dir, rec.transfer_id, resume_offset, 0U, 0U,
                                               SYNAPSE_STREAM_PAUSED, sc_now_epoch());
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, "stream-grant-send");
            return false;
        }
        FILE *pfp = fopen(rec.part_path, resume_offset > 0U ? "r+b" : "wb");
        if (!pfp ||
#if defined(_WIN32)
            _fseeki64(pfp, (__int64)resume_offset, SEEK_SET) != 0
#else
            fseeko(pfp, (off_t)resume_offset, SEEK_SET) != 0
#endif
        ) {
            if (pfp) fclose(pfp);
            (void)synapse_fstr_update_progress(state_dir, rec.transfer_id, resume_offset, 0U, 0U,
                                               SYNAPSE_STREAM_PAUSED, sc_now_epoch());
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, "spool-open-failed");
            return false;
        }
        uint8_t *chunk = (uint8_t *)malloc(SYC4_MAX_RECORD);
        if (!chunk) {
            fclose(pfp);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, "no-memory");
            return false;
        }
        uint64_t received = resume_offset, last_prog = received, t_start = sc_now_epoch();
        bool ok = true;
        while (received < rec.total_bytes) {
            size_t got = 0U;
            if (!syc4_recv_record(&sess, peer_sock, chunk, SYC4_MAX_RECORD, &got) ||
                got == 0U || received + got > rec.total_bytes) {
                ok = false;
                break;
            }
            if (fwrite(chunk, 1U, got, pfp) != got) { ok = false; break; }
            received += got;
            if (received - last_prog >= (512U * 1024U)) {
                uint64_t elapsed = sc_now_epoch() - t_start;
                uint64_t speed = (received - resume_offset) / (elapsed > 0U ? elapsed : 1U);
                uint64_t eta = speed > 0U ? (rec.total_bytes - received) / speed : 0U;
                (void)synapse_fstr_update_progress(state_dir, rec.transfer_id, received, speed, eta,
                                                   SYNAPSE_STREAM_TRANSFERRING, sc_now_epoch());
                last_prog = received;
            }
        }
        free(chunk);
        (void)fflush(pfp);
        fclose(pfp);
        if (!ok) {
            (void)synapse_fstr_update_progress(state_dir, rec.transfer_id, received, 0U, 0U,
                                               SYNAPSE_STREAM_PAUSED, sc_now_epoch());
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, "stream-interrupted-paused");
            return false;
        }
        char fin_reason[64] = {0};
        if (synapse_fstr_finalize_receive(state_dir, rec.transfer_id, sc_now_epoch(),
                                          &rec, fin_reason, sizeof(fin_reason)) != 0) {
            char nack[128];
            int nl = snprintf(nack, sizeof(nack), "{\"ok\":false,\"error\":\"%s\"}",
                              fin_reason[0] ? fin_reason : "sha256-mismatch");
            if (nl > 0 && (size_t)nl < sizeof(nack))
                (void)syc4_send_record(&sess, peer_sock, (const uint8_t *)nack, (size_t)nl);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, fin_reason[0] ? fin_reason : "sha256-mismatch");
            return false;
        }
        char ack[256];
        int al = snprintf(ack, sizeof(ack),
                          "{\"ok\":true,\"transferId\":\"%s\",\"sha256\":\"%s\",\"bytes\":%" PRIu64 "}",
                          rec.transfer_id, rec.sha256, rec.total_bytes);
        if (al > 0 && (size_t)al < sizeof(ack))
            (void)syc4_send_record(&sess, peer_sock, (const uint8_t *)ack, (size_t)al);
        if (summary_json_out && summary_cap > 0U) {
            snprintf(summary_json_out, summary_cap,
                     "{\"schema\":\"synapse.continuity.file-stream-receive/v2\","
                     "\"transferId\":\"%s\",\"batchId\":\"%s\",\"peer\":\"%s\","
                     "\"relativePath\":\"%s\",\"fileName\":\"%s\","
                     "\"bytes\":%" PRIu64 ",\"resumedFrom\":%" PRIu64 ","
                     "\"sha256\":\"%s\",\"trust\":\"verified\",\"originProven\":true,\"encrypted\":true}",
                     rec.transfer_id, rec.batch_id, sess.remote_peer_id,
                     rec.relative_path, rec.file_name, rec.total_bytes, resume_offset, rec.sha256);
        }
        sc_secure_zero(&sess, sizeof(sess));
        set_reason(reason_out, reason_cap, "ok");
        return true;
    }
    int64_t declared_i64 = sc_json_obj_int(meta, "bytes", 0);
    char mime[64] = {0}, file_name[256] = {0}, declared_sha[65] = {0};
    snprintf(mime, sizeof(mime), "%s", mime_raw);
    const char *fn = sc_json_obj_str(meta, "fileName", "");
    if (fn[0]) sc_sanitize_basename(fn, file_name, sizeof(file_name));
    snprintf(declared_sha, sizeof(declared_sha), "%s", sc_json_obj_str(meta, "sha256", ""));
    sc_json_free(meta);

    if (!mime[0] || declared_i64 <= 0 || (uint64_t)declared_i64 > SC_TRANSFER_MAX_BYTES) {
        sc_secure_zero(&sess, sizeof(sess));
        set_reason(reason_out, reason_cap, "meta-invalid");
        return false;
    }

    size_t declared = (size_t)declared_i64;
    uint8_t *payload = (uint8_t *)malloc(declared + 1U);
    uint8_t *chunk = (uint8_t *)malloc(SYC4_MAX_RECORD);
    if (!payload || !chunk) {
        free(payload);
        free(chunk);
        sc_secure_zero(&sess, sizeof(sess));
        set_reason(reason_out, reason_cap, "no-memory");
        return false;
    }

    size_t got_total = 0U;
    while (got_total < declared) {
        size_t got = 0U;
        if (!syc4_recv_record(&sess, peer_sock, chunk, SYC4_MAX_RECORD, &got) ||
            got == 0U || got_total + got > declared) {
            free(payload);
            free(chunk);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, "chunk-decrypt");
            return false;
        }
        memcpy(payload + got_total, chunk, got);
        got_total += got;
    }
    free(chunk);
    payload[declared] = '\0';

    uint8_t calc_sha[32];
    char calc_hex[65];
    sc_sha256(payload, declared, calc_sha);
    sc_hex_encode(calc_sha, 32U, calc_hex);
    if (declared_sha[0] && strcmp(declared_sha, calc_hex) != 0) {
        const char nack[] = "{\"ok\":false,\"error\":\"sha256-mismatch\"}";
        (void)syc4_send_record(&sess, peer_sock, (const uint8_t *)nack, sizeof(nack) - 1U);
        free(payload);
        sc_secure_zero(&sess, sizeof(sess));
        set_reason(reason_out, reason_cap, "sha256-mismatch");
        return false;
    }

    const char ack[] = "{\"ok\":true}";
    {
        /* M04: per-peer capability grants are checked before the payload is acknowledged,
         * so a denied sender receives an explicit refusal instead of a silent drop. */
        continuity_grant_scope gscope;
        const char *greason = "authorized";
        if (continuity_grant_scope_for_mime(mime, file_name[0] != '\0', &gscope) &&
            !continuity_grants_check(state_dir, sess.remote_peer_id, gscope, sc_now_epoch(), &greason)) {
            char nack[128];
            int nl = snprintf(nack, sizeof(nack), "{\"ok\":false,\"error\":\"%s\",\"scope\":\"%s\"}",
                              greason, continuity_grant_scope_name(gscope));
            if (nl > 0 && (size_t)nl < sizeof(nack)) {
                (void)syc4_send_record(&sess, peer_sock, (const uint8_t *)nack, (size_t)nl);
            }
            free(payload);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, greason);
            return false;
        }
    }
    (void)syc4_send_record(&sess, peer_sock, (const uint8_t *)ack, sizeof(ack) - 1U);

    bool verified = (sess.trust_verdict == SC_TRUST_VERIFIED);
    const char *trust_str = verified ? "verified" : "unattested";
    uint64_t now = sc_now_epoch();
    uint16_t rnd16 = 0U;
    (void)sc_random_bytes((uint8_t *)&rnd16, sizeof(rnd16));

    /* Route payload by declared Synapse MIME type */
    if (strcmp(mime, SC_MIME_DEVICE) == 0) {
        sc_json *rep = sc_json_parse((const char *)payload, declared);
        const char *rep_schema = rep ? sc_json_obj_str(rep, "schema", "") : "";
        const char *rep_peer = rep ? sc_json_obj_str(rep, "peer", "") : "";
        if (!rep || strcmp(rep_schema, "synapse.continuity.device/v1") != 0 ||
            !sc_peer_id_valid(rep_peer)) {
            sc_json_free(rep);
            free(payload);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, "status-document");
            return false;
        }
        {
            sc_json *st = load_or_init_state(state_dir);
            sc_json *ps = sc_json_object_get_mut(st, "peerStatus");
            for (size_t i = 0; i < sc_json_array_len(ps); ++i) {
                if (strcmp(sc_json_obj_str(sc_json_array_at(ps, i), "peer", ""),
                           sess.remote_peer_id) == 0) {
                    sc_json_array_remove(ps, i);
                    break;
                }
            }
            /* Transport identity is authoritative; declared body peer cannot spoof key. */
            sc_json_object_set(rep, "peer", sc_json_new_string(sess.remote_peer_id));
            sc_json_object_set(rep, "reportedAt", sc_json_new_int((int64_t)now));
            sc_json_object_set(rep, "originProven", sc_json_new_bool(verified));
            sc_json_object_set(rep, "trust", sc_json_new_string(trust_str));
            sc_json_array_append(ps, rep);
            save_json_store(state_dir, "state.json", st);
            sc_json_free(st);
        }
    } else if (strcmp(mime, SC_MIME_MESSAGE) == 0) {
        sc_json *mdoc = sc_json_parse((const char *)payload, declared);
        if (mdoc) {
            sc_json *st = load_or_init_state(state_dir);
            sc_json *msgs = sc_json_object_get_mut(st, "messages");
            char mid[48];
            snprintf(mid, sizeof(mid), "message-%" PRIu64 "-%04x", now, (unsigned)rnd16);
            sc_json *entry = sc_json_new_object();
            sc_json_object_set(entry, "id", sc_json_new_string(mid));
            sc_json_object_set(entry, "peer", sc_json_new_string(sess.remote_peer_id));
            sc_json_object_set(entry, "kind", sc_json_new_string(sc_json_obj_str(mdoc, "kind", "text")));
            sc_json_object_set(entry, "title", sc_json_new_string(sc_json_obj_str(mdoc, "title", "")));
            sc_json_object_set(entry, "body", sc_json_new_string(sc_json_obj_str(mdoc, "body", "")));
            sc_json_object_set(entry, "bytes", sc_json_new_int((int64_t)strlen(sc_json_obj_str(mdoc, "body", ""))));
            sc_json_object_set(entry, "originProven", sc_json_new_bool(verified));
            sc_json_object_set(entry, "trust", sc_json_new_string(trust_str));
            sc_json_object_set(entry, "notifiedAt", sc_json_new_int(0));
            sc_json_object_set(entry, "notifyId", sc_json_new_int(0));
            sc_json_array_append(msgs, entry);
            save_json_store(state_dir, "state.json", st);
            sc_json_free(st);
            sc_json_free(mdoc);
        }
    } else if (strcmp(mime, SYNAPSE_CLIPSYNC_MIME_V2) == 0) {
        synapse_clipsync_item item;
        char rec_reason[64] = {0};
        if (synapse_clipsync_receive(state_dir, local_id.peer_id, sess.remote_peer_id,
                                     (const char *)payload, declared,
                                     verified, trust_str, now,
                                     &item, rec_reason, sizeof(rec_reason)) != 0) {
            free(payload);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, rec_reason[0] ? rec_reason : "clipsync-receive");
            return false;
        }
        if (summary_json_out && summary_cap > 0U) {
            snprintf(summary_json_out, summary_cap,
                     "{\"schema\":\"synapse.continuity.clipboard-sync-receive/v2\","
                     "\"id\":\"%s\",\"peer\":\"%s\",\"originPeer\":\"%s\","
                     "\"mime\":\"%s\",\"bytes\":%llu,\"sha256\":\"%s\","
                     "\"redacted\":true,\"encrypted\":true}",
                     item.id, sess.remote_peer_id, item.origin_peer,
                     item.mime, (unsigned long long)item.bytes, item.sha256);
        }
        free(payload);
        set_reason(reason_out, reason_cap, "ok");
        sc_secure_zero(&sess, sizeof(sess));
        return true;
    } else if (strcmp(mime, SYNAPSE_ACTIVITY_MIME_V2) == 0) {
        synapse_activity_v2 item;
        char rec_reason[64] = {0};
        if (synapse_activity_record(state_dir, sess.remote_peer_id,
                                    (const char *)payload, declared,
                                    verified, trust_str, now,
                                    &item, rec_reason, sizeof(rec_reason)) != 0) {
            free(payload);
            sc_secure_zero(&sess, sizeof(sess));
            set_reason(reason_out, reason_cap, rec_reason[0] ? rec_reason : "activity-record");
            return false;
        }
        if (summary_json_out && summary_cap > 0U) {
            snprintf(summary_json_out, summary_cap,
                     "{\"schema\":\"synapse.continuity.activity-receive/v2\","
                     "\"id\":\"%s\",\"peer\":\"%s\",\"appId\":\"%s\","
                     "\"family\":\"%s\",\"resourceId\":\"%s\","
                     "\"documentRevision\":\"%s\",\"trust\":\"%s\","
                     "\"originProven\":%s,\"encrypted\":true}",
                     item.id, sess.remote_peer_id, item.app_id,
                     synapse_activity_family_name(item.family),
                     item.resource_id, item.document_revision,
                     item.trust, item.origin_proven ? "true" : "false");
        }
        free(payload);
        set_reason(reason_out, reason_cap, "ok");
        sc_secure_zero(&sess, sizeof(sess));
        return true;
    } else if (strcmp(mime, SC_MIME_HANDOFF) == 0) {
        sc_json *hdoc = sc_json_parse((const char *)payload, declared);
        const char *uri = sc_json_obj_str(hdoc, "uri", "");
        if (hdoc && sc_uri_safe_allowlisted(uri)) {
            sc_json *store = load_json_store(state_dir, "activity-handoffs.json",
                                             "synapse.continuity.handoff-store/v1");
            if (!store) {
                store = sc_json_new_object();
                sc_json_object_set(store, "schema", sc_json_new_string("synapse.continuity.handoff-store/v1"));
                sc_json_object_set(store, "items", sc_json_new_array());
            }
            sc_json *items = sc_json_object_get_mut(store, "items");
            char hid[48];
            snprintf(hid, sizeof(hid), "handoff-%" PRIu64 "-%04x", now, (unsigned)rnd16);
            int64_t ttl = sc_json_obj_int(hdoc, "ttlSeconds", 300);
            if (ttl < 30) ttl = 30;
            if (ttl > 3600) ttl = 3600;
            sc_json *it = sc_json_new_object();
            sc_json_object_set(it, "id", sc_json_new_string(hid));
            sc_json_object_set(it, "peer", sc_json_new_string(sess.remote_peer_id));
            sc_json_object_set(it, "appId", sc_json_new_string(sc_json_obj_str(hdoc, "appId", "org.synapse.browser")));
            sc_json_object_set(it, "uri", sc_json_new_string(uri));
            sc_json_object_set(it, "title", sc_json_new_string(sc_json_obj_str(hdoc, "title", "")));
            sc_json_object_set(it, "createdAt", sc_json_new_int((int64_t)now));
            sc_json_object_set(it, "expiresAt", sc_json_new_int((int64_t)now + ttl));
            sc_json_object_set(it, "ttlSeconds", sc_json_new_int(ttl));
            sc_json_object_set(it, "originProven", sc_json_new_bool(verified));
            sc_json_object_set(it, "trust", sc_json_new_string(trust_str));
            sc_json_array_append(items, it);
            save_json_store(state_dir, "activity-handoffs.json", store);
            sc_json_free(store);
        }
        sc_json_free(hdoc);
    } else if (strcmp(mime, SC_MIME_RING) == 0) {
        sc_json *rdoc = sc_json_parse((const char *)payload, declared);
        sc_json *store = load_json_store(state_dir, "find-ring.json",
                                         "synapse.continuity.ring-store/v1");
        if (rdoc && store && sc_json_obj_bool(store, "armed", false) &&
            (uint64_t)sc_json_obj_int(store, "armedUntil", 0) > now) {
            bool req_ver = sc_json_obj_bool(store, "requireVerified", true);
            if (!req_ver || verified) {
                sc_json *events = sc_json_object_get_mut(store, "events");
                if (!events) {
                    events = sc_json_new_array();
                    sc_json_object_set(store, "events", events);
                }
                char rid[48];
                snprintf(rid, sizeof(rid), "ring-%" PRIu64 "-%04x", now, (unsigned)rnd16);
                const char *note = sc_json_obj_str(rdoc, "note", "");
                sc_json *ev = sc_json_new_object();
                sc_json_object_set(ev, "id", sc_json_new_string(rid));
                sc_json_object_set(ev, "peer", sc_json_new_string(sess.remote_peer_id));
                sc_json_object_set(ev, "note", sc_json_new_string(note));
                sc_json_object_set(ev, "receivedAt", sc_json_new_int((int64_t)now));
                sc_json_object_set(ev, "alertedAt", sc_json_new_int((int64_t)now));
                sc_json_object_set(ev, "notifyId", sc_json_new_int(1));
                sc_json_object_set(ev, "originProven", sc_json_new_bool(verified));
                sc_json_object_set(ev, "trust", sc_json_new_string(trust_str));
                sc_json_array_append(events, ev);
                save_json_store(state_dir, "find-ring.json", store);
                (void)sc_trigger_attention_ring(sess.remote_peer_id, note);
            }
        }
        sc_json_free(store);
        sc_json_free(rdoc);
    } else if (strcmp(mime, SC_MIME_MEDIA) == 0) {
        sc_json *mrep = sc_json_parse((const char *)payload, declared);
        if (mrep) {
            sc_json *store = load_json_store(state_dir, "peer-media.json",
                                             "synapse.continuity.peer-media-store/v1");
            if (!store) {
                store = sc_json_new_object();
                sc_json_object_set(store, "schema", sc_json_new_string("synapse.continuity.peer-media-store/v1"));
                sc_json_object_set(store, "reports", sc_json_new_array());
            }
            sc_json *reps = sc_json_object_get_mut(store, "reports");
            for (size_t i = 0; i < sc_json_array_len(reps); ++i) {
                if (strcmp(sc_json_obj_str(sc_json_array_at(reps, i), "peer", ""),
                           sess.remote_peer_id) == 0) {
                    sc_json_array_remove(reps, i);
                    break;
                }
            }
            sc_json_object_set(mrep, "peer", sc_json_new_string(sess.remote_peer_id));
            sc_json_object_set(mrep, "reportedAt", sc_json_new_int((int64_t)now));
            sc_json_object_set(mrep, "originProven", sc_json_new_bool(verified));
            sc_json_object_set(mrep, "trust", sc_json_new_string(trust_str));
            sc_json_array_append(reps, mrep);
            save_json_store(state_dir, "peer-media.json", store);
            sc_json_free(store);
        }
    } else {
        /* Standard file or clipboard transfer -> spool under transfers/<id>.payload */
        char trx_dir[SC_PATH_MAX], trx_path[SC_PATH_MAX + 128U], tid[48];
        int d_n = snprintf(trx_dir, sizeof(trx_dir), "%s/transfers", state_dir);
        if (d_n > 0 && (size_t)d_n < sizeof(trx_dir)) sc_mkdir_private_p(trx_dir);
        snprintf(tid, sizeof(tid), "transfer-%" PRIu64 "-%04x", now, (unsigned)rnd16);
        int p_n = snprintf(trx_path, sizeof(trx_path), "%s/%s.payload", trx_dir, tid);
        if (p_n > 0 && (size_t)p_n < SC_PATH_MAX && sc_write_file_atomic_private(trx_path, payload, declared)) {
            sc_json *st = load_or_init_state(state_dir);
            sc_json *trxs = sc_json_object_get_mut(st, "transfers");
            sc_json *t = sc_json_new_object();
            sc_json_object_set(t, "id", sc_json_new_string(tid));
            sc_json_object_set(t, "peer", sc_json_new_string(sess.remote_peer_id));
            sc_json_object_set(t, "mime", sc_json_new_string(mime));
            sc_json_object_set(t, "bytes", sc_json_new_int((int64_t)declared));
            sc_json_object_set(t, "path", sc_json_new_string(trx_path));
            sc_json_object_set(t, "fileName", sc_json_new_string(file_name));
            sc_json_object_set(t, "sha256", sc_json_new_string(calc_hex));
            sc_json_object_set(t, "originProven", sc_json_new_bool(verified));
            sc_json_object_set(t, "trust", sc_json_new_string(trust_str));
            sc_json_array_append(trxs, t);
            save_json_store(state_dir, "state.json", st);
            sc_json_free(st);
        }
    }

    if (summary_json_out && summary_cap > 0U) {
        snprintf(summary_json_out, summary_cap,
                 "{\"schema\":\"synapse.continuity.peer-arrival/v1\",\"peer\":\"%s\","
                 "\"mime\":\"%s\",\"bytes\":%zu,\"trust\":\"%s\",\"encrypted\":true}",
                 sess.remote_peer_id, mime, declared, trust_str);
    }

    free(payload);
    sc_secure_zero(&sess, sizeof(sess));
    set_reason(reason_out, reason_cap, "ok");
    return true;
}

bool sc_syc4_file_stream_send(const char *state_dir, const char *host, uint16_t port,
                              const char *src_path, const char *transfer_id,
                              const char *batch_id, const char *relative_path,
                              uint32_t file_index, uint32_t file_count,
                              const char *dup_policy,
                              char *peer_id_out, size_t peer_cap,
                              char *sha256_out, size_t sha_cap,
                              uint64_t *bytes_sent_out, uint64_t *resumed_from_out,
                              uint64_t *speed_bps_out,
                              char *reason_out, size_t reason_cap) {
    uint64_t total_bytes = 0U;
    if (!state_dir || !host || port == 0U || !src_path || !transfer_id ||
        synapse_fstr_file_size(src_path, &total_bytes) != 0 || total_bytes == 0U) {
        set_reason(reason_out, reason_cap, "stream-file-invalid");
        return false;
    }
    char rev[96] = {0};
    if (synapse_activity_hash_file_sha256(src_path, rev) != 0 || strncmp(rev, "sha256:", 7) != 0) {
        set_reason(reason_out, reason_cap, "sha256-compute");
        return false;
    }
    const char *sha64 = rev + 7;
    if (sha256_out && sha_cap > 0U) snprintf(sha256_out, sha_cap, "%s", sha64);
    char fname[256] = {0};
    sc_sanitize_basename(src_path, fname, sizeof(fname));

    sc_identity local_id;
    if (!sc_load_or_create_identity(state_dir, &local_id)) {
        set_reason(reason_out, reason_cap, "identity-load");
        return false;
    }
    sc_socket_t sock = sc_tcp_connect(host, port, 5000);
    if (sock == SC_INVALID_SOCKET) {
        sc_secure_zero(&local_id, sizeof(local_id));
        set_reason(reason_out, reason_cap, "connect");
        return false;
    }
    sc_socket_set_timeout_ms(sock, 10000);
    syc4_session sess;
    bool hok = syc4_handshake(sock, true, state_dir, &local_id, true, &sess, reason_out, reason_cap);
    sc_secure_zero(&local_id, sizeof(local_id));
    if (!hok) { sc_socket_close(sock); return false; }
    if (peer_id_out && peer_cap > 0U) snprintf(peer_id_out, peer_cap, "%s", sess.remote_peer_id);

    sc_json *offer = sc_json_new_object();
    sc_json_object_set(offer, "mime", sc_json_new_string(SYNAPSE_FILE_STREAM_MIME_V2));
    sc_json_object_set(offer, "mode", sc_json_new_string(SYNAPSE_FILE_STREAM_MODE_V2));
    sc_json_object_set(offer, "transferId", sc_json_new_string(transfer_id));
    sc_json_object_set(offer, "batchId", sc_json_new_string(batch_id ? batch_id : transfer_id));
    sc_json_object_set(offer, "relativePath", sc_json_new_string(relative_path ? relative_path : fname));
    sc_json_object_set(offer, "fileName", sc_json_new_string(fname));
    sc_json_object_set(offer, "totalBytes", sc_json_new_int((int64_t)total_bytes));
    sc_json_object_set(offer, "sha256", sc_json_new_string(sha64));
    sc_json_object_set(offer, "fileIndex", sc_json_new_int((int64_t)file_index));
    sc_json_object_set(offer, "fileCount", sc_json_new_int((int64_t)file_count));
    sc_json_object_set(offer, "duplicatePolicy", sc_json_new_string(dup_policy ? dup_policy : "rename"));
    size_t olen = 0U;
    char *ostr = sc_json_stringify(offer, &olen);
    sc_json_free(offer);
    bool sent_ok = ostr && syc4_send_record(&sess, sock, (const uint8_t *)ostr, olen);
    free(ostr);
    if (!sent_ok) { sc_secure_zero(&sess, sizeof(sess)); sc_socket_close(sock); set_reason(reason_out, reason_cap, "offer-send"); return false; }

    uint8_t resp[512];
    size_t rlen = 0U;
    if (!syc4_recv_record(&sess, sock, resp, sizeof(resp) - 1U, &rlen)) {
        sc_secure_zero(&sess, sizeof(sess)); sc_socket_close(sock); set_reason(reason_out, reason_cap, "grant-missing"); return false;
    }
    resp[rlen] = '\0';
    sc_json *gr = sc_json_parse((const char *)resp, rlen);
    if (!gr || !sc_json_obj_bool(gr, "ok", false)) {
        const char *er = gr ? sc_json_obj_str(gr, "error", "grant-rejected") : "grant-rejected";
        set_reason(reason_out, reason_cap, er);
        sc_json_free(gr);
        sc_secure_zero(&sess, sizeof(sess)); sc_socket_close(sock);
        return false;
    }
    uint64_t resume = (uint64_t)sc_json_obj_int(gr, "resumeOffset", 0);
    if (resume > total_bytes) resume = 0U;
    sc_json_free(gr);
    if (resumed_from_out) *resumed_from_out = resume;

    FILE *sfp = fopen(src_path, "rb");
    if (!sfp ||
#if defined(_WIN32)
        _fseeki64(sfp, (__int64)resume, SEEK_SET) != 0
#else
        fseeko(sfp, (off_t)resume, SEEK_SET) != 0
#endif
    ) {
        if (sfp) fclose(sfp);
        sc_secure_zero(&sess, sizeof(sess)); sc_socket_close(sock); set_reason(reason_out, reason_cap, "source-seek-failed"); return false;
    }
    uint64_t abort_after = 0U;
    const char *env_abort = getenv("SYNAPSE_TEST_ABORT_AFTER_BYTES");
    if (env_abort && env_abort[0]) abort_after = (uint64_t)strtoull(env_abort, NULL, 10);

    uint8_t *chunk = (uint8_t *)malloc(SYNAPSE_FILE_STREAM_CHUNK_SIZE);
    if (!chunk) { fclose(sfp); sc_secure_zero(&sess, sizeof(sess)); sc_socket_close(sock); set_reason(reason_out, reason_cap, "no-memory"); return false; }
    uint64_t sent = 0U, t_start = sc_now_epoch();
    while (resume + sent < total_bytes) {
        size_t to_read = SYNAPSE_FILE_STREAM_CHUNK_SIZE;
        if (abort_after > 0U && sent + to_read > abort_after) to_read = (size_t)(abort_after - sent);
        if (to_read == 0U) { free(chunk); fclose(sfp); sc_secure_zero(&sess, sizeof(sess)); sc_socket_close(sock); set_reason(reason_out, reason_cap, "test-aborted-mid-stream"); return false; }
        size_t n = fread(chunk, 1U, to_read, sfp);
        if (n == 0U || !syc4_send_record(&sess, sock, chunk, n)) {
            free(chunk); fclose(sfp); sc_secure_zero(&sess, sizeof(sess)); sc_socket_close(sock);
            set_reason(reason_out, reason_cap, "chunk-send-failed"); return false;
        }
        sent += n;
        if (abort_after > 0U && sent >= abort_after) {
            free(chunk); fclose(sfp); sc_secure_zero(&sess, sizeof(sess)); sc_socket_close(sock);
            set_reason(reason_out, reason_cap, "test-aborted-mid-stream"); return false;
        }
    }
    free(chunk);
    fclose(sfp);

    uint8_t ack[256];
    size_t ack_len = 0U;
    if (!syc4_recv_record(&sess, sock, ack, sizeof(ack) - 1U, &ack_len)) {
        sc_secure_zero(&sess, sizeof(sess)); sc_socket_close(sock); set_reason(reason_out, reason_cap, "ack-missing"); return false;
    }
    ack[ack_len] = '\0';
    bool ok = (strstr((const char *)ack, "\"ok\":true") != NULL);
    sc_secure_zero(&sess, sizeof(sess));
    sc_socket_close(sock);
    if (!ok) { set_reason(reason_out, reason_cap, "ack-rejected"); return false; }
    uint64_t elapsed = sc_now_epoch() - t_start;
    if (bytes_sent_out) *bytes_sent_out = sent;
    if (speed_bps_out) *speed_bps_out = sent / (elapsed > 0U ? elapsed : 1U);
    set_reason(reason_out, reason_cap, "ok");
    return true;
}
