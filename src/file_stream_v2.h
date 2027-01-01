// SPDX-License-Identifier: MIT
// M05: Pure-C17 Constant-Memory Streaming Large-File & Directory Transfer v2.
// Zero OpenSSL / json-c / POSIX-only dependencies; compiles identically on Linux,
// Windows 10/11 (MinGW-w64), and macOS.
#ifndef SYNAPSE_CONTINUITY_FILE_STREAM_V2_H
#define SYNAPSE_CONTINUITY_FILE_STREAM_V2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SYNAPSE_FILE_STREAM_MIME_V2         "application/x-synapse-file-stream+v2"
#define SYNAPSE_FILE_STREAM_MODE_V2         "file-stream-v2"
#define SYNAPSE_FILE_STREAM_LIST_SCHEMA_V2  "synapse.continuity.file-streams/v2"
#define SYNAPSE_FILE_STREAM_STORE_SCHEMA_V2 "synapse.continuity.file-stream-store/v2"
#define SYNAPSE_FILE_STREAM_SEND_SCHEMA_V2  "synapse.continuity.file-stream-send/v2"
#define SYNAPSE_FILE_STREAM_SAVE_SCHEMA_V2  "synapse.continuity.file-stream-save/v2"

#define SYNAPSE_FILE_STREAM_CHUNK_SIZE      65536U
#define SYNAPSE_FILE_STREAM_MAX_RECORDS     64U

typedef enum {
    SYNAPSE_STREAM_TRANSFERRING = 0,
    SYNAPSE_STREAM_PAUSED       = 1,
    SYNAPSE_STREAM_READY        = 2,
    SYNAPSE_STREAM_SAVED        = 3,
    SYNAPSE_STREAM_CANCELLED    = 4,
    SYNAPSE_STREAM_FAILED       = 5
} synapse_stream_state;

typedef enum {
    SYNAPSE_DUP_RENAME    = 0,
    SYNAPSE_DUP_SKIP      = 1,
    SYNAPSE_DUP_OVERWRITE = 2
} synapse_dup_policy;

typedef struct {
    char transfer_id[48];
    char batch_id[48];
    char peer[48];
    char relative_path[512];
    char file_name[256];
    char sha256[65]; /* 64 lowercase hex chars + NUL */
    uint64_t total_bytes;
    uint64_t received_bytes;
    uint64_t speed_bps;
    uint64_t eta_seconds;
    uint32_t file_index;
    uint32_t file_count;
    synapse_stream_state state;
    synapse_dup_policy dup_policy;
    bool origin_proven;
    char trust[16];
    uint64_t started_at;
    uint64_t updated_at;
    char part_path[1024];
    char saved_path[1024];
} synapse_file_stream_record;

const char *synapse_fstr_state_name(synapse_stream_state state);
bool synapse_fstr_state_parse(const char *name, synapse_stream_state *out);
const char *synapse_fstr_dup_policy_name(synapse_dup_policy policy);
bool synapse_fstr_dup_policy_parse(const char *name, synapse_dup_policy *out);

bool synapse_fstr_id_valid(const char *id);
bool synapse_fstr_rel_path_valid(const char *rel_path);
bool synapse_fstr_sha256_valid(const char *hex64);

/* 64-bit portable file size helper (no 32-bit `long` truncation on Windows). */
int synapse_fstr_file_size(const char *path, uint64_t *size_out);

/* Pre-flight free disk space check (honors SYNAPSE_TEST_MAX_FREE_BYTES for tests). */
int synapse_fstr_check_free_space(const char *dir,
                                  uint64_t required_bytes,
                                  uint64_t *available_out);

/* Spool path: <state_dir>/spool-v2/<transfer_id>.part */
int synapse_fstr_part_path(const char *state_dir,
                           const char *transfer_id,
                           char *out,
                           size_t cap);

/* Atomic 0600 store APIs (<state_dir>/file-streams-v2.json) */
int synapse_fstr_load_all(const char *state_dir,
                          synapse_file_stream_record out_items[SYNAPSE_FILE_STREAM_MAX_RECORDS],
                          size_t *count_out);
int synapse_fstr_find(const char *state_dir,
                      const char *transfer_id,
                      synapse_file_stream_record *out_item);
int synapse_fstr_upsert(const char *state_dir,
                        const synapse_file_stream_record *rec);
int synapse_fstr_remove(const char *state_dir,
                        const char *transfer_id);

/* Prepare receive: checks free space, computes resumeOffset from matching .part. */
int synapse_fstr_prepare_receive(const char *state_dir,
                                 const char *peer_id,
                                 const synapse_file_stream_record *offer,
                                 bool origin_proven,
                                 const char *trust,
                                 uint64_t now_epoch,
                                 uint64_t *resume_offset_out,
                                 synapse_file_stream_record *record_out,
                                 char *reason_out,
                                 size_t reason_cap);

int synapse_fstr_update_progress(const char *state_dir,
                                 const char *transfer_id,
                                 uint64_t received_bytes,
                                 uint64_t speed_bps,
                                 uint64_t eta_seconds,
                                 synapse_stream_state state,
                                 uint64_t now_epoch);

/* Verifies streaming SHA-256 of .part; deletes .part on mismatch, marks READY on match. */
int synapse_fstr_finalize_receive(const char *state_dir,
                                  const char *transfer_id,
                                  uint64_t now_epoch,
                                  synapse_file_stream_record *record_out,
                                  char *reason_out,
                                  size_t reason_cap);

/* Pause preserves .part for resume; cancel removes .part. */
int synapse_fstr_pause_or_cancel(const char *state_dir,
                                 const char *transfer_id,
                                 bool cancel,
                                 char *reason_out,
                                 size_t reason_cap);

/* Verify SHA-256, apply duplicate policy (rename/skip/overwrite), save to out_path. */
int synapse_fstr_save(const char *state_dir,
                      const char *transfer_id,
                      const char *out_path,
                      synapse_dup_policy policy,
                      char *final_path_out,
                      size_t final_cap,
                      char *action_out,
                      size_t action_cap,
                      char *reason_out,
                      size_t reason_cap);

int synapse_fstr_write_list_json(FILE *out,
                                 const synapse_file_stream_record *items,
                                 size_t count);
int synapse_fstr_write_list_text(FILE *out,
                                 const synapse_file_stream_record *items,
                                 size_t count);

#ifdef __cplusplus
}
#endif

#endif /* SYNAPSE_CONTINUITY_FILE_STREAM_V2_H */
