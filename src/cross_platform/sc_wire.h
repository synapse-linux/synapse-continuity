// SPDX-License-Identifier: MIT
// Cross-platform SYC4 wire transport & canonical state/trust/suite stores
// for Windows 10/11, macOS, and Universal Linux. 100% wire- and schema-compatible
// with Synapse Linux synapse-continuity / synapse-continuityd.
#ifndef SYNAPSE_CONTINUITY_SC_WIRE_H
#define SYNAPSE_CONTINUITY_SC_WIRE_H

#include "sc_platform.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SC_VERSION "0.1.0-alpha.2"

#define SC_MIME_MESSAGE "application/x-synapse-message+v1"
#define SC_MIME_DEVICE  "application/x-synapse-device+v1"
#define SC_MIME_HANDOFF "application/x-synapse-handoff+v1"
#define SC_MIME_RING    "application/x-synapse-ring+v1"
#define SC_MIME_MEDIA   "application/x-synapse-media+v1"

typedef struct {
    char peer_id[48];
    uint8_t seed[32];
    uint8_t pub[32];
    char pub_hex[65];
    char fingerprint[72];
} sc_identity;

void sc_hex_encode(const uint8_t *in, size_t len, char *out);
bool sc_hex_decode_32(const char *hex, uint8_t out[32]);
void sc_pubkey_fingerprint(const uint8_t pub[32], char out[72]);
void sc_compute_sas(const char *id_a, const uint8_t pub_a[32],
                    const char *id_b, const uint8_t pub_b[32],
                    char sas_out[16]);

/* Identity & Trust Store (trusted-peers.json -> synapse.continuity.trust-store/v1) */
bool sc_load_or_create_identity(const char *state_dir, sc_identity *out);
int sc_trust_verify_peer(const char *state_dir, const char *peer_id, const uint8_t pub[32]);
bool sc_trust_add_peer(const char *state_dir, const char *peer_id,
                       const char *pub_hex, const char *label);
bool sc_trust_revoke_peer(const char *state_dir, const char *peer_id);
bool sc_trust_resolve_endpoint(const char *state_dir, const char *peer_id,
                               char *host_out, size_t host_cap, uint16_t *port_out);

/* SYC4 Authenticated Encrypted Peer Channel (Client & Server) */
bool sc_syc4_send_payload(const char *state_dir, const char *host, uint16_t port,
                          const char *mime, const char *file_name,
                          const uint8_t *payload, size_t payload_len,
                          bool require_trusted,
                          char *remote_peer_out, size_t rpeer_cap,
                          char *reason_out, size_t reason_cap);

bool sc_syc4_handle_incoming(const char *state_dir, sc_socket_t peer_sock,
                             const char *source_ip, bool require_trusted,
                             char *summary_json_out, size_t summary_cap,
                             char *reason_out, size_t reason_cap);

/* M05: Constant-memory O(1)-RAM chunked SYC4 streaming file transfer (v2). */
bool sc_syc4_file_stream_send(const char *state_dir, const char *host, uint16_t port,
                              const char *src_path, const char *transfer_id,
                              const char *batch_id, const char *relative_path,
                              uint32_t file_index, uint32_t file_count,
                              const char *dup_policy,
                              char *peer_id_out, size_t peer_cap,
                              char *sha256_out, size_t sha_cap,
                              uint64_t *bytes_sent_out, uint64_t *resumed_from_out,
                              uint64_t *speed_bps_out,
                              char *reason_out, size_t reason_cap);

#ifdef __cplusplus
}
#endif

#endif /* SYNAPSE_CONTINUITY_SC_WIRE_H */
