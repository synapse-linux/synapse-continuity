// SPDX-License-Identifier: MIT
// M06: Pure-C17 Universal Opt-In Multi-MIME Clipboard Sync v2.
// Zero OpenSSL / json-c / POSIX-only dependencies; compiles identically on Linux,
// Windows 10/11 (MinGW-w64), and macOS.
//
// Security invariants:
//   - Opt-in only per paired peer and direction (default: off).
//   - Single-owner lease per direction ("send" / "receive").
//   - Fail-closed sensitive-content exclusion (never serialized or spooled).
//   - Anti-loop & SHA-256 deduplication ring.
//   - Zero payload bytes or Base64 in argv, logs, status, list, or snapshot JSON.
#ifndef SYNAPSE_CONTINUITY_CLIPBOARD_SYNC_V2_H
#define SYNAPSE_CONTINUITY_CLIPBOARD_SYNC_V2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SYNAPSE_CLIPSYNC_MIME_V2          "application/x-synapse-clipboard-sync+v2"
#define SYNAPSE_CLIPSYNC_FILE_REFS_MIME   "application/x-synapse-file-refs+v1"
#define SYNAPSE_CLIPSYNC_CONFIG_SCHEMA_V2 "synapse.continuity.clipboard-sync-config/v2"
#define SYNAPSE_CLIPSYNC_STATUS_SCHEMA_V2 "synapse.continuity.clipboard-sync-status/v2"
#define SYNAPSE_CLIPSYNC_PUSH_SCHEMA_V2   "synapse.continuity.clipboard-sync-push/v2"
#define SYNAPSE_CLIPSYNC_INBOX_SCHEMA_V2  "synapse.continuity.clipboard-sync-inbox/v2"
#define SYNAPSE_CLIPSYNC_APPLY_SCHEMA_V2  "synapse.continuity.clipboard-sync-apply/v2"
#define SYNAPSE_CLIPSYNC_ENVELOPE_V2      "synapse.continuity.clipboard-envelope/v2"

#define SYNAPSE_CLIPSYNC_MAX_BYTES        (2U * 1024U * 1024U) /* 2 MiB bounded cap */
#define SYNAPSE_CLIPSYNC_MAX_REPS         4U
#define SYNAPSE_CLIPSYNC_MAX_PEERS        32U
#define SYNAPSE_CLIPSYNC_MAX_INBOX        32U
#define SYNAPSE_CLIPSYNC_SEEN_RING        32U
#define SYNAPSE_CLIPSYNC_DEFAULT_TTL      300U
#define SYNAPSE_CLIPSYNC_MIN_TTL          10U
#define SYNAPSE_CLIPSYNC_MAX_TTL          86400U

typedef enum {
    SYNAPSE_CLIPDIR_OFF           = 0,
    SYNAPSE_CLIPDIR_SEND          = 1,
    SYNAPSE_CLIPDIR_RECEIVE       = 2,
    SYNAPSE_CLIPDIR_BIDIRECTIONAL = 3
} synapse_clipsync_direction;

typedef struct {
    char peer_id[48];
    synapse_clipsync_direction direction;
    uint32_t ttl_seconds;
    uint64_t updated_at;
} synapse_clipsync_peer_cfg;

typedef struct {
    uint64_t paused_until;
    char send_owner[48];
    char receive_owner[48];
    synapse_clipsync_peer_cfg peers[SYNAPSE_CLIPSYNC_MAX_PEERS];
    size_t peer_count;
} synapse_clipsync_config;

typedef struct {
    char mime[96];
    char sha256[65];
    uint64_t bytes;
    const uint8_t *data;
    size_t data_len;
} synapse_clipsync_rep_input;

typedef struct {
    char id[48];
    char peer[48];
    char origin_peer[48];
    char mime[96];
    char sha256[65];
    uint64_t bytes;
    uint32_t rep_count;
    uint32_t ttl_seconds;
    uint64_t created_at;
    uint64_t expires_at;
    bool origin_proven;
    char trust[16];
    char spool_path[1024];
} synapse_clipsync_item;

const char *synapse_clipsync_dir_name(synapse_clipsync_direction dir);
bool synapse_clipsync_dir_parse(const char *name, synapse_clipsync_direction *out);
bool synapse_clipsync_mime_allowed(const char *mime);
bool synapse_clipsync_id_valid(const char *id);
bool synapse_clipsync_is_sensitive(const char *hint);

/* Config persistence (<state_dir>/clipboard-sync-v2.json, mode 0600) */
int synapse_clipsync_config_load(const char *state_dir, synapse_clipsync_config *out);
int synapse_clipsync_config_save(const char *state_dir, const synapse_clipsync_config *cfg);
int synapse_clipsync_config_set_peer(const char *state_dir,
                                     const char *peer_id,
                                     synapse_clipsync_direction dir,
                                     uint32_t ttl_seconds,
                                     bool claim_owner,
                                     uint64_t now_epoch);
int synapse_clipsync_set_pause(const char *state_dir,
                               uint32_t seconds,
                               uint64_t now_epoch);
bool synapse_clipsync_peer_can_send(const synapse_clipsync_config *cfg,
                                    const char *peer_id,
                                    uint64_t now_epoch,
                                    const char **reason_out);
bool synapse_clipsync_peer_can_receive(const synapse_clipsync_config *cfg,
                                       const char *peer_id,
                                       uint64_t now_epoch,
                                       const char **reason_out);

/* Anti-loop SHA-256 deduplication ring (<state_dir>/clipsync-v2-seen.json, mode 0600) */
bool synapse_clipsync_seen_has(const char *state_dir, const char *sha256_hex);
int synapse_clipsync_seen_add(const char *state_dir, const char *sha256_hex, uint64_t now_epoch);

/* Build wire JSON envelope (returns heap buffer via *out_buf; caller frees).
 * Enforces MIME allowlist, size cap, and sensitive-content exclusion. */
int synapse_clipsync_build_envelope(const char *origin_peer,
                                    const synapse_clipsync_rep_input *reps,
                                    size_t rep_count,
                                    uint32_t ttl_seconds,
                                    const char *sensitive_hint,
                                    uint64_t now_epoch,
                                    char *id_out,
                                    size_t id_cap,
                                    char *sha256_out,
                                    size_t sha256_cap,
                                    char **envelope_out,
                                    size_t *envelope_len_out,
                                    char *reason_out,
                                    size_t reason_cap);

/* Validate and receive an incoming wire envelope into private 0600 spool.
 * Enforces directional opt-in, pause window, sensitive exclusion, anti-loop
 * SHA-256 deduplication, originPeer != local_peer_id, and TTL bounds. */
int synapse_clipsync_receive(const char *state_dir,
                             const char *local_peer_id,
                             const char *remote_peer_id,
                             const char *envelope,
                             size_t envelope_len,
                             bool origin_proven,
                             const char *trust,
                             uint64_t now_epoch,
                             synapse_clipsync_item *out_item,
                             char *reason_out,
                             size_t reason_cap);

/* Inbox / TTL / Apply / Dismiss */
int synapse_clipsync_list(const char *state_dir,
                          uint64_t now_epoch,
                          synapse_clipsync_item out_items[SYNAPSE_CLIPSYNC_MAX_INBOX],
                          size_t *count_out);
int synapse_clipsync_apply(const char *state_dir,
                           const char *id,
                           const char *out_path,
                           uint64_t now_epoch,
                           synapse_clipsync_item *out_item,
                           char *reason_out,
                           size_t reason_cap);
int synapse_clipsync_dismiss(const char *state_dir, const char *id);

/* Zero-leakage JSON serializers (NEVER emit payload bytes or Base64) */
int synapse_clipsync_write_status_json(FILE *out,
                                       const char *state_dir,
                                       uint64_t now_epoch);
int synapse_clipsync_write_list_json(FILE *out,
                                     const char *state_dir,
                                     uint64_t now_epoch);
int synapse_clipsync_write_snapshot_summary_json(FILE *out,
                                                 const char *state_dir,
                                                 uint64_t now_epoch);

/* M06-UI: Multimedia Clipboard History & Quick Picker Store
 * (private 0600 metadata + spool; PNG IHDR dims, #HEX color, URL/files/code/text) */
#define SYNAPSE_CLIPHIST_SCHEMA_V1   "synapse.continuity.clipboard-history/v1"
#define SYNAPSE_CLIPHIST_MAX_ITEMS   64U
#define SYNAPSE_CLIPHIST_MAX_SPOOL   (16U * 1024U * 1024U)
#define SYNAPSE_CLIPHIST_PREVIEW_MAX 164U

typedef struct {
    char id[48];
    char origin_peer[48];
    char origin_label[64];
    char mime[96];
    char kind[16];       /* "image" | "color" | "url" | "files" | "code" | "text" */
    char sha256[65];
    uint64_t bytes;
    bool pinned;
    uint64_t created_at;
    uint32_t width;      /* PNG IHDR width (0 if not PNG) */
    uint32_t height;     /* PNG IHDR height (0 if not PNG) */
    char color_hex[16];  /* "#RGB" or "#RRGGBB" when kind == "color" */
    char preview[SYNAPSE_CLIPHIST_PREVIEW_MAX];
    char spool_path[1024];
} synapse_cliphist_entry;

void synapse_cliphist_classify(const char *mime,
                               const uint8_t *data,
                               size_t len,
                               char kind_out[16],
                               uint32_t *w_out,
                               uint32_t *h_out,
                               char color_out[16],
                               char preview_out[SYNAPSE_CLIPHIST_PREVIEW_MAX]);

int synapse_cliphist_record(const char *state_dir,
                            const char *origin_peer,
                            const char *origin_label,
                            const char *mime,
                            const uint8_t *data,
                            size_t len,
                            const char *sensitive_hint,
                            uint64_t now_epoch,
                            synapse_cliphist_entry *out_entry,
                            char *reason_out,
                            size_t reason_cap);

int synapse_cliphist_list(const char *state_dir,
                          const char *query,
                          const char *kind_filter,
                          synapse_cliphist_entry out_items[SYNAPSE_CLIPHIST_MAX_ITEMS],
                          size_t *count_out);

int synapse_cliphist_set_pin(const char *state_dir, const char *id, bool pinned);
int synapse_cliphist_delete(const char *state_dir, const char *id);
int synapse_cliphist_clear(const char *state_dir, bool include_pinned);

int synapse_cliphist_restore(const char *state_dir,
                             const char *id,
                             const char *out_path,
                             synapse_cliphist_entry *out_entry,
                             char *reason_out,
                             size_t reason_cap);

int synapse_cliphist_write_json(FILE *out,
                                const char *state_dir,
                                const char *query,
                                const char *kind_filter,
                                bool include_preview);

#ifdef __cplusplus
}
#endif

#endif /* SYNAPSE_CONTINUITY_CLIPBOARD_SYNC_V2_H */
