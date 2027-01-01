// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_CRYPTO_CHANNEL_H
#define SYNAPSE_CONTINUITY_CRYPTO_CHANNEL_H

#include "trust.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CONTINUITY_CRYPTO_MAX_RECORD (64U * 1024U)
#define CONTINUITY_AEAD_TAG_LEN 16U
#define CONTINUITY_AEAD_KEY_LEN 32U
#define CONTINUITY_AEAD_IV_LEN 12U

typedef struct {
    bool is_client;
    bool established;
    continuity_trust_verdict trust_verdict;
    char remote_peer_id[64];
    uint8_t remote_pub[CONTINUITY_ED25519_KEY_LEN];
    char remote_fingerprint[CONTINUITY_FINGERPRINT_LEN];
    char sas[CONTINUITY_SAS_LEN];

    uint8_t tx_key[CONTINUITY_AEAD_KEY_LEN];
    uint8_t rx_key[CONTINUITY_AEAD_KEY_LEN];
    uint8_t tx_iv[CONTINUITY_AEAD_IV_LEN];
    uint8_t rx_iv[CONTINUITY_AEAD_IV_LEN];
    uint64_t tx_seq;
    uint64_t rx_seq;
} continuity_crypto_session;

typedef struct {
    bool handshake_ok;
    bool trust_verified;
    bool encrypted_ok;
    bool sealed_ok;
    bool content_ok;
    bool tamper_rejected;
    bool unknown_rejected;
    bool revoked_rejected;
    char remote_peer_id[64];
    char remote_fingerprint[CONTINUITY_FINGERPRINT_LEN];
    char sas[CONTINUITY_SAS_LEN];
} continuity_crypto_loopback_report;

/* Wipe all derived session keys and IVs. */
void continuity_crypto_session_wipe(continuity_crypto_session *session);

/* Perform mutually authenticated X25519 + Ed25519 handshake + HKDF-SHA256.
 * When require_trusted is true, UNKNOWN / REVOKED / KEY_MISMATCH fail closed. */
int continuity_crypto_handshake(int fd, bool is_client,
                                const continuity_identity_key *local_id,
                                const continuity_trust_store *trust_store,
                                bool require_trusted,
                                continuity_crypto_session *out,
                                char *reason_out, size_t reason_cap);

/* Send / receive ChaCha20-Poly1305 AEAD encrypted records with anti-replay seq. */
int continuity_crypto_send_record(continuity_crypto_session *session, int fd,
                                  const uint8_t *plaintext, size_t len);
int continuity_crypto_recv_record(continuity_crypto_session *session, int fd,
                                  uint8_t *out, size_t cap, size_t *out_len);

/* End-to-end localhost TCP encrypted loopback + tamper/unknown/revoked checks. */
int continuity_crypto_loopback_run(continuity_crypto_loopback_report *report);

/* Phase 4B: End-to-end authenticated encrypted peer transfer over TCP.
 * Server side: authenticates peer against state_dir trust store, receives encrypted
 * metadata + payload chunks into a write-sealed memfd, and sends encrypted ACK. */
int continuity_crypto_peer_receive(int peer_fd, const char *state_dir, bool require_trusted,
                                   char *peer_id_out, size_t peer_cap,
                                   char *mime_out, size_t mime_cap,
                                   int *payload_fd, uint64_t *len_out,
                                   char *fingerprint_out, size_t fp_cap,
                                   bool *origin_proven_out,
                                   char *trust_out, size_t trust_cap,
                                   char *reason_out, size_t reason_cap);
int continuity_crypto_peer_receive_meta(int peer_fd, const char *state_dir, bool require_trusted,
                                        char *peer_id_out, size_t peer_cap,
                                        char *mime_out, size_t mime_cap,
                                        char *file_name_out, size_t fname_cap,
                                        char *sha256_out, size_t sha_cap,
                                        int *payload_fd, uint64_t *len_out,
                                        char *fingerprint_out, size_t fp_cap,
                                        bool *origin_proven_out,
                                        char *trust_out, size_t trust_cap,
                                        char *reason_out, size_t reason_cap);

#define CONTINUITY_INPUT_STREAM_MIME "application/x-synapse-input-stream+v1"

typedef int (*continuity_crypto_stream_accept_fn)(int stream_local_fd,
                                                  const char *verified_peer_id,
                                                  void *userdata);

/* Server side: handles standard one-shot encrypted transfers OR upgrades to a
 * bidirectional ChaCha20-Poly1305 AEAD stream (e.g. input-sharing/v1 under
 * --crypto required) when the authenticated client requests mode="stream". */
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
    char *reason_out, size_t reason_cap);

/* Client side: performs mutual SYC4 Ed25519 + X25519 handshake on connected
 * net_fd, verifies remote peer matches expected_peer_id and is trusted,
 * negotiates CONTINUITY_INPUT_STREAM_MIME, spawns detached AEAD bridge pump
 * (taking ownership of net_fd on success), and returns local socketpair fd. */
int continuity_crypto_input_stream_open_fd(int net_fd, const char *state_dir,
                                           const char *expected_peer_id,
                                           int *stream_fd_out,
                                           char *verified_peer_out, size_t vpeer_cap,
                                           char *reason_out, size_t reason_cap);

/* Client side: connects over TCP, runs mutual X25519+Ed25519 handshake against
 * state_dir trust store, streams encrypted metadata + file payload, and verifies ACK. */
int continuity_crypto_client_send(const char *host, uint16_t port, const char *state_dir,
                                  const char *in_path, const char *mime, bool require_trusted,
                                  char *remote_peer_out, size_t rpeer_cap,
                                  char *remote_fp_out, size_t rfp_cap,
                                  uint64_t *bytes_out,
                                  char *reason_out, size_t reason_cap);
int continuity_crypto_client_send_fd(const char *host, uint16_t port, const char *state_dir,
                                     int in_fd, uint64_t total_bytes, const char *mime,
                                     const char *file_name, const char *sha256_hex,
                                     bool require_trusted,
                                     char *remote_peer_out, size_t rpeer_cap,
                                     char *remote_fp_out, size_t rfp_cap,
                                     uint64_t *bytes_out,
                                     char *reason_out, size_t reason_cap);

/* M05: Constant-memory O(1)-RAM chunked SYC4 streaming file transfer (v2). */
int continuity_crypto_file_stream_send(
    const char *host, uint16_t port, const char *state_dir,
    const char *src_path, const char *transfer_id, const char *batch_id,
    const char *relative_path, uint32_t file_index, uint32_t file_count,
    const char *dup_policy,
    char *peer_id_out, size_t peer_cap,
    char *sha256_out, size_t sha_cap,
    uint64_t *bytes_sent_out, uint64_t *resumed_from_out,
    uint64_t *speed_bps_out,
    char *reason_out, size_t reason_cap);

#endif
