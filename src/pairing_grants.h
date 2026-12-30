// SPDX-License-Identifier: MIT
// M04: Shared C17 Graphical Pairing Invite URI + ISO/IEC 18004 QR Encoder (SVG/UTF-8)
// and Granular Per-Peer Capability Authorization Grants.
#ifndef SYNAPSE_CONTINUITY_PAIRING_GRANTS_H
#define SYNAPSE_CONTINUITY_PAIRING_GRANTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CONTINUITY_PAIR_URI_SCHEMA "synapse.continuity.pair-invite/v1"
#define CONTINUITY_GRANTS_SCHEMA   "synapse.continuity.capability-grants/v1"
#define CONTINUITY_PAIR_URI_MAX    384U
#define CONTINUITY_QR_MAX_SIZE     45

typedef enum {
    CONTINUITY_SCOPE_FILES = 0,
    CONTINUITY_SCOPE_CLIPBOARD = 1,
    CONTINUITY_SCOPE_CLIPBOARD_SYNC = 2,
    CONTINUITY_SCOPE_HANDOFF = 3,
    CONTINUITY_SCOPE_INPUT = 4,
    CONTINUITY_SCOPE_MEDIA = 5,
    CONTINUITY_SCOPE_RING = 6,
    CONTINUITY_SCOPE_AI_AGENT = 7,
    CONTINUITY_SCOPE_COUNT = 8
} continuity_grant_scope;

typedef struct {
    char peer_id[64];
    uint8_t pub[32];
    char pub_hex[65];
    char fingerprint[72];
    char host[64];
    uint16_t port;
    char label[65];
} continuity_pair_invite;

typedef struct {
    bool allowed;
    bool explicit_set;   /* true when set by the user (set/revoke), false for pairing defaults */
    uint64_t expires_at; /* 0 = until revoked; >0 = UTC epoch seconds */
    uint64_t updated_at;
} continuity_scope_grant;

typedef struct {
    char peer_id[64];
    continuity_scope_grant scopes[CONTINUITY_SCOPE_COUNT];
} continuity_peer_grants;

#define CONTINUITY_MAX_GRANT_PEERS 64U

typedef struct {
    continuity_peer_grants peers[CONTINUITY_MAX_GRANT_PEERS];
    size_t count;
} continuity_grants_store;

/* Scope identifier conversions ("files", "clipboard", "clipboard-sync", "handoff",
 * "input", "media", "ring", "ai-agent"). */
const char *continuity_grant_scope_name(continuity_grant_scope scope);
bool continuity_grant_scope_parse(const char *name, continuity_grant_scope *out);
bool continuity_grant_scope_default_on_pair(continuity_grant_scope scope);

/* Build compact tamper-checked pairing URI:
 *   synapse://pair/v1?p=<peerId>&k=<b64url_pub32>&f=<sha256_prefix8>&h=<host>&t=<port>&l=<label>
 * Fits inside ISO/IEC 18004 QR Version 5-L (<= 106 bytes) or Version 7-L (<= 154 bytes). */
int continuity_pair_uri_build(const char *peer_id,
                              const uint8_t pub[32],
                              const char *host,
                              uint16_t port,
                              const char *label,
                              char *uri_out,
                              size_t uri_cap);

/* Parse and cryptographically verify fingerprint prefix on a pairing URI.
 * Accepts both compact (p/k/f/h/t/l) and verbose (peer/pub/fp/host/port/label) parameters.
 * Rejects tampered keys, malformed IDs, unsafe chars, or self-pairing (when local_peer_id != NULL). */
int continuity_pair_uri_parse(const char *uri,
                              const char *local_peer_id,
                              continuity_pair_invite *out,
                              char *reason_out,
                              size_t reason_cap);

/* Pure-C17 ISO/IEC 18004 Byte-Mode QR Code Encoder (Version 5-L: 37x37 <=106B; Version 7-L: 45x45 <=154B).
 * modules_out must hold at least CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE bytes (1=dark, 0=light).
 * Returns matrix dimension (37 or 45) on success, or -1 if len == 0 or len > 154. */
int continuity_qr_encode_bytes(const uint8_t *data,
                               size_t len,
                               uint8_t modules_out[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE]);

/* Render QR matrix as standalone vector SVG (for Qt6 QML data-URI / Win32 / HTML) or UTF-8 half-blocks. */
int continuity_qr_render_svg(const uint8_t *modules, int dim, char *svg_out, size_t svg_cap);
int continuity_qr_render_utf8(const uint8_t *modules, int dim, FILE *out);

/* Per-peer capability grants persistence (<state_dir>/capability-grants.json, mode 0600). */
int continuity_grants_load(const char *state_dir, continuity_grants_store *out);
int continuity_grants_save(const char *state_dir, const continuity_grants_store *store);

/* Ensure default grants exist for a newly paired peer without overwriting existing explicit choices. */
int continuity_grants_init_peer_defaults(const char *state_dir,
                                         const char *peer_id,
                                         uint64_t now_epoch);

/* Set or revoke a specific capability grant for a peer. */
int continuity_grants_set(const char *state_dir,
                          const char *peer_id,
                          continuity_grant_scope scope,
                          bool allowed,
                          uint64_t ttl_seconds,
                          uint64_t now_epoch);

/* Immediately revoke all capability grants for a peer (invoked automatically on trust revoke). */
int continuity_grants_revoke_all(const char *state_dir,
                                 const char *peer_id,
                                 uint64_t now_epoch);

/* Fail-closed runtime authorization check for (peer_id, scope) at now_epoch.
 * If no explicit grant record exists yet for an already-trusted peer, falls back to
 * continuity_grant_scope_default_on_pair(scope) (so high-risk scopes like `input`,
 * `clipboard-sync`, and `ai-agent` ALWAYS fail closed unless explicitly granted!). */
bool continuity_grants_check(const char *state_dir,
                             const char *peer_id,
                             continuity_grant_scope scope,
                             uint64_t now_epoch,
                             const char **reason_out);

/* True only when an explicit stored record denies (or has expired) the scope for this peer.
 * Used by paths that already carry their own explicit local consent (e.g. an armed,
 * time-bounded input receiver lease) so that revocation still wins immediately. */
bool continuity_grants_explicitly_denied(const char *state_dir,
                                         const char *peer_id,
                                         continuity_grant_scope scope,
                                         uint64_t now_epoch);

/* Map an incoming SYC4 payload MIME to the grant scope that authorizes it.
 * Returns false when no capability grant applies (authenticated device status). */
bool continuity_grant_scope_for_mime(const char *mime,
                                     bool has_file_name,
                                     continuity_grant_scope *out);

/* Serialize grants store (optionally filtered to one peer_id) as JSON or deterministic en_US text. */
int continuity_grants_write_json(FILE *out,
                                 const continuity_grants_store *store,
                                 const char *filter_peer_id,
                                 uint64_t now_epoch);
int continuity_grants_write_text(FILE *out,
                                 const continuity_grants_store *store,
                                 const char *filter_peer_id,
                                 uint64_t now_epoch);

#ifdef __cplusplus
}
#endif

#endif /* SYNAPSE_CONTINUITY_PAIRING_GRANTS_H */
