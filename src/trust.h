// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_TRUST_H
#define SYNAPSE_CONTINUITY_TRUST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CONTINUITY_TRUST_MAX_PEERS 64U
#define CONTINUITY_ED25519_KEY_LEN 32U
#define CONTINUITY_ED25519_SIG_LEN 64U
#define CONTINUITY_PUBKEY_HEX_LEN 65U
#define CONTINUITY_FINGERPRINT_LEN 72U /* "sha256:" + 64 hex + NUL */
#define CONTINUITY_SAS_LEN 8U          /* "123-456" + NUL */
#define CONTINUITY_LABEL_LEN 65U

typedef enum {
    CONTINUITY_TRUST_UNKNOWN = 0,
    CONTINUITY_TRUST_VERIFIED = 1,
    CONTINUITY_TRUST_REVOKED = 2,
    CONTINUITY_TRUST_KEY_MISMATCH = 3
} continuity_trust_verdict;

typedef struct {
    char peer_id[64];
    uint8_t priv[CONTINUITY_ED25519_KEY_LEN];
    uint8_t pub[CONTINUITY_ED25519_KEY_LEN];
    char pub_hex[CONTINUITY_PUBKEY_HEX_LEN];
    char fingerprint[CONTINUITY_FINGERPRINT_LEN];
} continuity_identity_key;

typedef struct {
    char peer_id[64];
    uint8_t pub[CONTINUITY_ED25519_KEY_LEN];
    char pub_hex[CONTINUITY_PUBKEY_HEX_LEN];
    char fingerprint[CONTINUITY_FINGERPRINT_LEN];
    char label[CONTINUITY_LABEL_LEN];
    bool revoked;
    uint64_t paired_at;
    uint64_t revoked_at;
} continuity_trusted_peer;

typedef struct {
    continuity_trusted_peer peers[CONTINUITY_TRUST_MAX_PEERS];
    size_t count;
} continuity_trust_store;

/* Resolve the state directory (parent of continuity_state_path). */
int continuity_trust_state_dir(char *out, size_t cap);

/* Load or atomically generate the local Ed25519 identity key (mode 0600). */
int continuity_trust_load_or_create_identity(const char *state_dir, continuity_identity_key *out);
void continuity_trust_wipe_identity(continuity_identity_key *id);

/* Hex/fingerprint/SAS helpers. */
bool continuity_hex_decode_32(const char *hex, uint8_t out[32]);
void continuity_hex_encode(const uint8_t *in, size_t len, char *out);
bool continuity_pubkey_fingerprint(const uint8_t pub[32], char out[CONTINUITY_FINGERPRINT_LEN]);
bool continuity_trust_compute_sas(const char *id_a, const uint8_t pub_a[32],
                                  const char *id_b, const uint8_t pub_b[32],
                                  char sas_out[CONTINUITY_SAS_LEN]);

/* Trust store persistence (mode 0600, O_NOFOLLOW, atomic rename). */
int continuity_trust_store_load(const char *state_dir, continuity_trust_store *out);
int continuity_trust_store_save(const char *state_dir, const continuity_trust_store *store);
int continuity_trust_peer_add(const char *state_dir, const char *peer_id,
                              const char *pubkey_hex, const char *label,
                              continuity_trusted_peer *out);
int continuity_trust_peer_revoke(const char *state_dir, const char *peer_id);
continuity_trust_verdict continuity_trust_peer_verify(const continuity_trust_store *store,
                                                      const char *peer_id,
                                                      const uint8_t raw_pub[32]);

/* Safe Activity Handoff document builder (application/x-synapse-handoff+v1). */
int continuity_handoff_build_json(const char *app_id, const char *uri, const char *title,
                                  char *out, size_t cap);

#endif
