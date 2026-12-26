// SPDX-License-Identifier: MIT
// Phase 4A: Persistent Ed25519 device identity, symmetric SAS pairing code,
// atomic mode-0600 trust/revocation store, and safe Activity Handoff validation.

#define _GNU_SOURCE

#include "trust.h"
#include "continuity_internal.h"

#include <synapse/core.h>

#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define IDENTITY_FILE "identity-ed25519.key"
#define TRUST_STORE_FILE "trusted-peers.json"
#define TRUST_SCHEMA "synapse.continuity.trust-store/v1"
#define MAX_TRUST_FILE_BYTES (256U * 1024U)

static bool copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || !src || cap == 0U) return false;
    size_t len = strnlen(src, cap);
    if (len >= cap) return false;
    memcpy(dst, src, len + 1U);
    return true;
}

static bool valid_label(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, CONTINUITY_LABEL_LEN);
    if (len >= CONTINUITY_LABEL_LEN) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20U || c == 0x7FU) return false;
    }
    return true;
}

void continuity_hex_encode(const uint8_t *in, size_t len, char *out) {
    static const char alphabet[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[i * 2U] = alphabet[(in[i] >> 4) & 0x0FU];
        out[i * 2U + 1U] = alphabet[in[i] & 0x0FU];
    }
    out[len * 2U] = '\0';
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool continuity_hex_decode_32(const char *hex, uint8_t out[32]) {
    if (!hex || strnlen(hex, 65U) != 64U) return false;
    for (size_t i = 0; i < 32U; ++i) {
        int hi = hex_nibble(hex[i * 2U]);
        int lo = hex_nibble(hex[i * 2U + 1U]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

bool continuity_pubkey_fingerprint(const uint8_t pub[32], char out[CONTINUITY_FINGERPRINT_LEN]) {
    unsigned char digest[32];
    unsigned int dlen = 0U;
    if (EVP_Digest(pub, 32U, digest, &dlen, EVP_sha256(), NULL) != 1 || dlen != 32U)
        return false;
    memcpy(out, "sha256:", 7U);
    continuity_hex_encode(digest, 32U, out + 7U);
    return true;
}

bool continuity_trust_compute_sas(const char *id_a, const uint8_t pub_a[32],
                                  const char *id_b, const uint8_t pub_b[32],
                                  char sas_out[CONTINUITY_SAS_LEN]) {
    if (!id_a || !id_b || !pub_a || !pub_b || !sas_out) return false;
    int cmp = strcmp(id_a, id_b);
    if (cmp == 0) cmp = memcmp(pub_a, pub_b, 32U);
    const char *first_id = cmp <= 0 ? id_a : id_b;
    const uint8_t *first_pub = cmp <= 0 ? pub_a : pub_b;
    const char *second_id = cmp <= 0 ? id_b : id_a;
    const uint8_t *second_pub = cmp <= 0 ? pub_b : pub_a;

    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) return false;
    unsigned char digest[32];
    unsigned int dlen = 0U;
    static const char domain[] = "synapse.continuity.sas/v1";
    bool ok = EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1 &&
              EVP_DigestUpdate(ctx, domain, sizeof(domain)) == 1 &&
              EVP_DigestUpdate(ctx, first_id, strlen(first_id) + 1U) == 1 &&
              EVP_DigestUpdate(ctx, first_pub, 32U) == 1 &&
              EVP_DigestUpdate(ctx, second_id, strlen(second_id) + 1U) == 1 &&
              EVP_DigestUpdate(ctx, second_pub, 32U) == 1 &&
              EVP_DigestFinal_ex(ctx, digest, &dlen) == 1 && dlen == 32U;
    EVP_MD_CTX_free(ctx);
    if (!ok) return false;

    uint32_t v = ((uint32_t)digest[0] << 24) | ((uint32_t)digest[1] << 16) |
                 ((uint32_t)digest[2] << 8) | (uint32_t)digest[3];
    uint32_t code = v % 1000000U;
    snprintf(sas_out, CONTINUITY_SAS_LEN, "%03u-%03u", code / 1000U, code % 1000U);
    return true;
}

static int ensure_private_dir(const char *dir) {
    char tmp[SYNAPSE_PATH_MAX];
    if (!copy_str(tmp, sizeof(tmp), dir)) return -1;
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

static int write_file_atomic_0600(const char *path, const void *data, size_t len) {
    char tmp_path[SYNAPSE_PATH_MAX];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", path, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp_path)) return -1;
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    const uint8_t *p = (const uint8_t *)data;
    size_t written = 0U;
    while (written < len) {
        ssize_t w = write(fd, p + written, len - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_path);
            return -1;
        }
        written += (size_t)w;
    }
    if (fsync(fd) != 0 || close(fd) != 0) {
        unlink(tmp_path);
        return -1;
    }
    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return -1;
    }
    return 0;
}

static char *read_regular_nofollow(const char *path, size_t max_bytes, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uint64_t)st.st_size > max_bytes) {
        close(fd);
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
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

int continuity_trust_state_dir(char *out, size_t cap) {
    char state_file[SYNAPSE_PATH_MAX];
    if (continuity_state_path(state_file, sizeof(state_file)) != 0) return -1;
    char *slash = strrchr(state_file, '/');
    if (!slash || slash == state_file) return -1;
    *slash = '\0';
    return copy_str(out, cap, state_file) ? 0 : -1;
}

void continuity_trust_wipe_identity(continuity_identity_key *id) {
    if (id) explicit_bzero(id->priv, sizeof(id->priv));
}

int continuity_trust_load_or_create_identity(const char *state_dir, continuity_identity_key *out) {
    if (!state_dir || !out) return -1;
    memset(out, 0, sizeof(*out));
    if (continuity_machine_identity(out->peer_id, sizeof(out->peer_id)) != 0) return -1;
    if (ensure_private_dir(state_dir) != 0) return -1;

    char key_path[SYNAPSE_PATH_MAX];
    int n = snprintf(key_path, sizeof(key_path), "%s/%s", state_dir, IDENTITY_FILE);
    if (n <= 0 || (size_t)n >= sizeof(key_path)) return -1;

    size_t raw_len = 0U;
    char *raw = read_regular_nofollow(key_path, 128U, &raw_len);
    if (raw != NULL) {
        while (raw_len > 0U && (raw[raw_len - 1U] == '\n' || raw[raw_len - 1U] == '\r'))
            raw[--raw_len] = '\0';
        bool decoded = continuity_hex_decode_32(raw, out->priv);
        explicit_bzero(raw, raw_len);
        free(raw);
        if (!decoded) {
            continuity_trust_wipe_identity(out);
            return -1;
        }
        EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL,
                                                      out->priv, CONTINUITY_ED25519_KEY_LEN);
        if (!pkey) {
            continuity_trust_wipe_identity(out);
            return -1;
        }
        size_t pub_len = CONTINUITY_ED25519_KEY_LEN;
        bool ok = EVP_PKEY_get_raw_public_key(pkey, out->pub, &pub_len) == 1 &&
                  pub_len == CONTINUITY_ED25519_KEY_LEN;
        EVP_PKEY_free(pkey);
        if (!ok) {
            continuity_trust_wipe_identity(out);
            return -1;
        }
    } else {
        EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
        if (!kctx) return -1;
        EVP_PKEY *pkey = NULL;
        bool gen_ok = EVP_PKEY_keygen_init(kctx) == 1 && EVP_PKEY_keygen(kctx, &pkey) == 1;
        EVP_PKEY_CTX_free(kctx);
        if (!gen_ok || !pkey) return -1;

        size_t priv_len = CONTINUITY_ED25519_KEY_LEN;
        size_t pub_len = CONTINUITY_ED25519_KEY_LEN;
        bool ext_ok = EVP_PKEY_get_raw_private_key(pkey, out->priv, &priv_len) == 1 &&
                      priv_len == CONTINUITY_ED25519_KEY_LEN &&
                      EVP_PKEY_get_raw_public_key(pkey, out->pub, &pub_len) == 1 &&
                      pub_len == CONTINUITY_ED25519_KEY_LEN;
        EVP_PKEY_free(pkey);
        if (!ext_ok) {
            continuity_trust_wipe_identity(out);
            return -1;
        }
        char priv_hex[66];
        continuity_hex_encode(out->priv, CONTINUITY_ED25519_KEY_LEN, priv_hex);
        priv_hex[64] = '\n';
        priv_hex[65] = '\0';
        int wr = write_file_atomic_0600(key_path, priv_hex, 65U);
        explicit_bzero(priv_hex, sizeof(priv_hex));
        if (wr != 0) {
            continuity_trust_wipe_identity(out);
            return -1;
        }
    }

    continuity_hex_encode(out->pub, CONTINUITY_ED25519_KEY_LEN, out->pub_hex);
    if (!continuity_pubkey_fingerprint(out->pub, out->fingerprint)) {
        continuity_trust_wipe_identity(out);
        return -1;
    }
    return 0;
}

int continuity_trust_store_load(const char *state_dir, continuity_trust_store *out) {
    if (!state_dir || !out) return -1;
    memset(out, 0, sizeof(*out));
    char path[SYNAPSE_PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s", state_dir, TRUST_STORE_FILE);
    if (n <= 0 || (size_t)n >= sizeof(path)) return -1;

    size_t raw_len = 0U;
    char *raw = read_regular_nofollow(path, MAX_TRUST_FILE_BYTES, &raw_len);
    if (!raw) {
        if (errno == ENOENT) return 0; /* Fresh empty trust store */
        return -1;
    }

    struct json_tokener *tok = json_tokener_new();
    json_object *doc = tok ? json_tokener_parse_ex(tok, raw, (int)raw_len) : NULL;
    enum json_tokener_error jerr = tok ? json_tokener_get_error(tok) : json_tokener_error_parse_null;
    if (tok) json_tokener_free(tok);
    free(raw);

    if (!doc || jerr != json_tokener_success || !json_object_is_type(doc, json_type_object)) {
        if (doc) json_object_put(doc);
        return -1;
    }

    json_object *schema = NULL, *peers = NULL;
    if (!json_object_object_get_ex(doc, "schema", &schema) ||
        !json_object_is_type(schema, json_type_string) ||
        strcmp(json_object_get_string(schema), TRUST_SCHEMA) != 0 ||
        !json_object_object_get_ex(doc, "peers", &peers) ||
        !json_object_is_type(peers, json_type_array)) {
        json_object_put(doc);
        return -1;
    }

    size_t count = json_object_array_length(peers);
    if (count > CONTINUITY_TRUST_MAX_PEERS) {
        json_object_put(doc);
        return -1;
    }

    for (size_t i = 0; i < count; ++i) {
        json_object *item = json_object_array_get_idx(peers, i);
        if (!item || !json_object_is_type(item, json_type_object)) {
            json_object_put(doc);
            return -1;
        }
        json_object *pid = NULL, *pk = NULL, *st = NULL, *lbl = NULL, *pa = NULL, *ra = NULL;
        if (!json_object_object_get_ex(item, "peerId", &pid) ||
            !json_object_is_type(pid, json_type_string) ||
            !json_object_object_get_ex(item, "pubkeyHex", &pk) ||
            !json_object_is_type(pk, json_type_string) ||
            !json_object_object_get_ex(item, "status", &st) ||
            !json_object_is_type(st, json_type_string)) {
            json_object_put(doc);
            return -1;
        }
        const char *pid_s = json_object_get_string(pid);
        const char *pk_s = json_object_get_string(pk);
        const char *st_s = json_object_get_string(st);
        if (!continuity_peer_id_valid(pid_s)) {
            json_object_put(doc);
            return -1;
        }
        continuity_trusted_peer *dst = &out->peers[out->count];
        memset(dst, 0, sizeof(*dst));
        if (!continuity_hex_decode_32(pk_s, dst->pub)) {
            json_object_put(doc);
            return -1;
        }
        copy_str(dst->peer_id, sizeof(dst->peer_id), pid_s);
        continuity_hex_encode(dst->pub, 32U, dst->pub_hex);
        continuity_pubkey_fingerprint(dst->pub, dst->fingerprint);
        if (strcmp(st_s, "trusted") == 0) dst->revoked = false;
        else if (strcmp(st_s, "revoked") == 0) dst->revoked = true;
        else {
            json_object_put(doc);
            return -1;
        }
        if (json_object_object_get_ex(item, "label", &lbl) &&
            json_object_is_type(lbl, json_type_string)) {
            const char *ls = json_object_get_string(lbl);
            if (valid_label(ls)) copy_str(dst->label, sizeof(dst->label), ls);
        }
        if (json_object_object_get_ex(item, "pairedAt", &pa) &&
            json_object_is_type(pa, json_type_int))
            dst->paired_at = (uint64_t)json_object_get_int64(pa);
        if (json_object_object_get_ex(item, "revokedAt", &ra) &&
            json_object_is_type(ra, json_type_int))
            dst->revoked_at = (uint64_t)json_object_get_int64(ra);
        out->count++;
    }
    json_object_put(doc);
    return 0;
}

int continuity_trust_store_save(const char *state_dir, const continuity_trust_store *store) {
    if (!state_dir || !store || store->count > CONTINUITY_TRUST_MAX_PEERS) return -1;
    if (ensure_private_dir(state_dir) != 0) return -1;
    char path[SYNAPSE_PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s", state_dir, TRUST_STORE_FILE);
    if (n <= 0 || (size_t)n >= sizeof(path)) return -1;

    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(TRUST_SCHEMA));
    json_object *arr = json_object_new_array();
    for (size_t i = 0; i < store->count; ++i) {
        const continuity_trusted_peer *p = &store->peers[i];
        json_object *o = json_object_new_object();
        json_object_object_add(o, "peerId", json_object_new_string(p->peer_id));
        json_object_object_add(o, "pubkeyHex", json_object_new_string(p->pub_hex));
        json_object_object_add(o, "fingerprint", json_object_new_string(p->fingerprint));
        json_object_object_add(o, "label", json_object_new_string(p->label));
        json_object_object_add(o, "status", json_object_new_string(p->revoked ? "revoked" : "trusted"));
        json_object_object_add(o, "pairedAt", json_object_new_int64((int64_t)p->paired_at));
        json_object_object_add(o, "revokedAt", json_object_new_int64((int64_t)p->revoked_at));
        json_object_array_add(arr, o);
    }
    json_object_object_add(root, "peers", arr);
    const char *text = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_NOSLASHESCAPE);
    int rc = text ? write_file_atomic_0600(path, text, strlen(text)) : -1;
    json_object_put(root);
    return rc;
}

int continuity_trust_peer_add(const char *state_dir, const char *peer_id,
                              const char *pubkey_hex, const char *label,
                              continuity_trusted_peer *out) {
    if (!state_dir || !continuity_peer_id_valid(peer_id) || !pubkey_hex) return -1;
    uint8_t raw_pub[32];
    if (!continuity_hex_decode_32(pubkey_hex, raw_pub)) return -1;
    const char *lbl = label ? label : "";
    if (!valid_label(lbl)) return -1;

    continuity_trust_store store;
    if (continuity_trust_store_load(state_dir, &store) != 0) return -1;

    for (size_t i = 0; i < store.count; ++i) {
        if (strcmp(store.peers[i].peer_id, peer_id) == 0) {
            /* Never silently overwrite a revoked or mismatched key! */
            if (store.peers[i].revoked ||
                CRYPTO_memcmp(store.peers[i].pub, raw_pub, 32U) != 0) {
                errno = EEXIST;
                return -1;
            }
            if (lbl[0] != '\0') copy_str(store.peers[i].label, sizeof(store.peers[i].label), lbl);
            if (continuity_trust_store_save(state_dir, &store) != 0) return -1;
            if (out) *out = store.peers[i];
            return 0;
        }
    }

    if (store.count >= CONTINUITY_TRUST_MAX_PEERS) {
        errno = ENOSPC;
        return -1;
    }

    continuity_trusted_peer *p = &store.peers[store.count++];
    memset(p, 0, sizeof(*p));
    copy_str(p->peer_id, sizeof(p->peer_id), peer_id);
    memcpy(p->pub, raw_pub, 32U);
    continuity_hex_encode(p->pub, 32U, p->pub_hex);
    continuity_pubkey_fingerprint(p->pub, p->fingerprint);
    copy_str(p->label, sizeof(p->label), lbl);
    p->revoked = false;
    p->paired_at = (uint64_t)time(NULL);
    p->revoked_at = 0U;

    if (continuity_trust_store_save(state_dir, &store) != 0) return -1;
    if (out) *out = *p;
    return 0;
}

int continuity_trust_peer_revoke(const char *state_dir, const char *peer_id) {
    if (!state_dir || !continuity_peer_id_valid(peer_id)) return -1;
    continuity_trust_store store;
    if (continuity_trust_store_load(state_dir, &store) != 0) return -1;
    for (size_t i = 0; i < store.count; ++i) {
        if (strcmp(store.peers[i].peer_id, peer_id) == 0) {
            store.peers[i].revoked = true;
            store.peers[i].revoked_at = (uint64_t)time(NULL);
            return continuity_trust_store_save(state_dir, &store);
        }
    }
    errno = ENOENT;
    return -1;
}

continuity_trust_verdict continuity_trust_peer_verify(const continuity_trust_store *store,
                                                      const char *peer_id,
                                                      const uint8_t raw_pub[32]) {
    if (!store || !peer_id || !raw_pub) return CONTINUITY_TRUST_UNKNOWN;
    for (size_t i = 0; i < store->count; ++i) {
        if (strcmp(store->peers[i].peer_id, peer_id) == 0) {
            if (store->peers[i].revoked) return CONTINUITY_TRUST_REVOKED;
            if (CRYPTO_memcmp(store->peers[i].pub, raw_pub, 32U) != 0)
                return CONTINUITY_TRUST_KEY_MISMATCH;
            return CONTINUITY_TRUST_VERIFIED;
        }
    }
    return CONTINUITY_TRUST_UNKNOWN;
}

static bool valid_app_id(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, 65U);
    if (len == 0U || len > 64U) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

static bool valid_handoff_uri(const char *uri) {
    if (!uri) return false;
    size_t len = strnlen(uri, 1025U);
    if (len < 6U || len > 1024U) return false;
    bool allowed_scheme = strncmp(uri, "https://", 8) == 0 ||
                          strncmp(uri, "http://", 7) == 0 ||
                          strncmp(uri, "synapse://", 10) == 0;
    if (!allowed_scheme) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)uri[i];
        if (c <= 0x20U || c == 0x7FU || c == '"' || c == '<' || c == '>' || c == '\\')
            return false;
    }
    return true;
}

int continuity_handoff_build_json(const char *app_id, const char *uri, const char *title,
                                  char *out, size_t cap) {
    if (!valid_app_id(app_id) || !valid_handoff_uri(uri) || !out || cap == 0U) return -1;
    const char *ttl = title ? title : "";
    if (strnlen(ttl, 129U) >= 129U) return -1;
    for (size_t i = 0; ttl[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)ttl[i];
        if (c < 0x20U || c == 0x7FU) return -1;
    }

    json_object *doc = json_object_new_object();
    json_object_object_add(doc, "schema", json_object_new_string("synapse.continuity.handoff/v1"));
    json_object_object_add(doc, "mime", json_object_new_string("application/x-synapse-handoff+v1"));
    json_object_object_add(doc, "appId", json_object_new_string(app_id));
    json_object_object_add(doc, "uri", json_object_new_string(uri));
    json_object_object_add(doc, "title", json_object_new_string(ttl));
    json_object_object_add(doc, "createdAt", json_object_new_int64((int64_t)time(NULL)));
    const char *text = json_object_to_json_string_ext(
        doc, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    bool ok = text != NULL && copy_str(out, cap, text);
    json_object_put(doc);
    return ok ? 0 : -1;
}
