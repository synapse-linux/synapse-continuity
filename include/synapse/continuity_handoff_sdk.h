// SPDX-License-Identifier: MIT
// M07: Public C17 SDK for Cross-Platform Application Activity Handoff v2.
//
// Zero external dependencies (no OpenSSL, no json-c, no POSIX-only headers in
// the public ABI). Compiles identically on Linux (GCC/Clang), Windows 10/11
// (MinGW-w64), and macOS.
#ifndef SYNAPSE_CONTINUITY_HANDOFF_SDK_H
#define SYNAPSE_CONTINUITY_HANDOFF_SDK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SYNAPSE_ACTIVITY_MIME_V2           "application/x-synapse-activity-handoff+v2"
#define SYNAPSE_ACTIVITY_WIRE_SCHEMA_V2    "synapse.continuity.activity-handoff/v2"
#define SYNAPSE_ACTIVITY_LIST_SCHEMA_V2    "synapse.continuity.activities/v2"
#define SYNAPSE_ACTIVITY_STORE_SCHEMA_V2   "synapse.continuity.activity-store/v2"
#define SYNAPSE_ACTIVITY_HANDLER_SCHEMA_V1 "synapse.continuity.activity-handler/v1"
#define SYNAPSE_ACTIVITY_RESUME_SCHEMA_V2  "synapse.continuity.activity-resume/v2"

#define SYNAPSE_ACTIVITY_DOC_MAX           8192U
#define SYNAPSE_ACTIVITY_MAX_RECORDS       32U
#define SYNAPSE_ACTIVITY_MAX_HANDLERS      32U
#define SYNAPSE_ACTIVITY_MAX_ARGS          16U
#define SYNAPSE_ACTIVITY_TTL_MIN_SEC       30U
#define SYNAPSE_ACTIVITY_TTL_MAX_SEC       3600U
#define SYNAPSE_ACTIVITY_TTL_DEFAULT_SEC   600U

typedef enum {
    SYNAPSE_ACTIVITY_FAMILY_CODE_IDE   = 0,
    SYNAPSE_ACTIVITY_FAMILY_DOCUMENT   = 1,
    SYNAPSE_ACTIVITY_FAMILY_MEDIA      = 2,
    SYNAPSE_ACTIVITY_FAMILY_WORKSPACE  = 3,
    SYNAPSE_ACTIVITY_FAMILY_WEB        = 4,
    SYNAPSE_ACTIVITY_FAMILY_COUNT      = 5
} synapse_activity_family;

typedef enum {
    SYNAPSE_OPEN_MODE_VIEW            = 0,
    SYNAPSE_OPEN_MODE_EDIT            = 1,
    SYNAPSE_OPEN_MODE_RESUME_PLAYBACK = 2,
    SYNAPSE_OPEN_MODE_COUNT           = 3
} synapse_activity_open_mode;

typedef enum {
    SYNAPSE_CONFLICT_NONE          = 0,
    SYNAPSE_CONFLICT_MATCHED       = 1,
    SYNAPSE_CONFLICT_MISMATCH      = 2,
    SYNAPSE_CONFLICT_LOCAL_MISSING = 3
} synapse_conflict_status;

typedef enum {
    SYNAPSE_CONFLICT_POLICY_ABORT          = 0,
    SYNAPSE_CONFLICT_POLICY_OPEN_LOCAL     = 1,
    SYNAPSE_CONFLICT_POLICY_SIDE_BY_SIDE   = 2,
    SYNAPSE_CONFLICT_POLICY_TRANSFER_FIRST = 3
} synapse_conflict_policy;

typedef struct {
    char id[48];
    char resource_id[128];
    char app_id[65];
    synapse_activity_family family;
    char uri[1025];
    char relative_path[512];
    char document_revision[96];
    char title[129];
    int32_t page;
    int32_t cursor_line;
    int32_t cursor_column;
    int32_t selection_start_line;
    int32_t selection_start_col;
    int32_t selection_end_line;
    int32_t selection_end_col;
    int64_t playback_position_ms;
    char logical_state_json[1024];
    synapse_activity_open_mode open_mode;
    uint64_t created_at;
    uint64_t expires_at;
    uint32_t ttl_seconds;
    char peer[48];
    char source_os[32];
    bool origin_proven;
    char trust[16];
} synapse_activity_v2;

typedef struct {
    char app_id[65];
    synapse_activity_family family;
    bool match_family; /* true when app_id is "*" or fallback by family */
    char executable[512];
    char workspace_root[512];
    char args[SYNAPSE_ACTIVITY_MAX_ARGS][128];
    size_t arg_count;
} synapse_activity_handler;

typedef struct {
    synapse_conflict_status conflict_status;
    bool requires_resolution;
    bool can_launch;
    bool keep_pending;
    char local_revision[96];
    char remote_revision[96];
    char resolved_file[1024];
    char sidecar_path[1024];
    char handler_app_id[65];
    char executable[512];
    char argv[SYNAPSE_ACTIVITY_MAX_ARGS + 1][512];
    size_t argc;
    char reason[64];
} synapse_activity_resume_plan;

/* Enum conversions */
const char *synapse_activity_family_name(synapse_activity_family family);
bool synapse_activity_family_parse(const char *name, synapse_activity_family *out);
const char *synapse_activity_open_mode_name(synapse_activity_open_mode mode);
bool synapse_activity_open_mode_parse(const char *name, synapse_activity_open_mode *out);
const char *synapse_conflict_status_name(synapse_conflict_status status);
bool synapse_conflict_policy_parse(const char *name, synapse_conflict_policy *out);

/* Strict validators (fail-closed) */
bool synapse_activity_app_id_valid(const char *app_id);
bool synapse_activity_token_valid(const char *token);
bool synapse_activity_relative_path_valid(const char *rel_path);
bool synapse_activity_uri_valid(const char *uri);
bool synapse_activity_revision_valid(const char *rev);
bool synapse_activity_logical_state_valid(const char *json);

/* Streaming O(1)-RAM FIPS 180-4 SHA-256 file digest -> "sha256:<64hex>" */
int synapse_activity_hash_file_sha256(const char *path, char out_rev[96]);

/* Wire JSON serialize / parse */
int synapse_activity_to_wire_json(const synapse_activity_v2 *item,
                                  char *out,
                                  size_t cap);
int synapse_activity_from_wire_json(const char *doc,
                                    size_t len,
                                    synapse_activity_v2 *out,
                                    char *reason_out,
                                    size_t reason_cap);

/* Atomic 0600 activity store (<state_dir>/activity-handoffs-v2.json) */
int synapse_activity_record(const char *state_dir,
                            const char *peer_id,
                            const char *doc,
                            size_t len,
                            bool origin_proven,
                            const char *trust,
                            uint64_t now_epoch,
                            synapse_activity_v2 *out_item,
                            char *reason_out,
                            size_t reason_cap);
int synapse_activity_load_all(const char *state_dir,
                              synapse_activity_v2 out_items[SYNAPSE_ACTIVITY_MAX_RECORDS],
                              size_t *count_out);
int synapse_activity_find(const char *state_dir,
                          const char *id,
                          synapse_activity_v2 *out_item);
int synapse_activity_remove(const char *state_dir,
                            const char *id,
                            char *reason_out,
                            size_t reason_cap);
int synapse_activity_write_list_json(FILE *out,
                                     const synapse_activity_v2 *items,
                                     size_t count,
                                     uint64_t now_epoch);
int synapse_activity_write_list_text(FILE *out,
                                     const synapse_activity_v2 *items,
                                     size_t count,
                                     uint64_t now_epoch);

/* Declarative local handler registry (<state_dir>/activity-handlers.json) */
int synapse_activity_handler_register(const char *state_dir,
                                      const synapse_activity_handler *handler,
                                      char *reason_out,
                                      size_t reason_cap);
int synapse_activity_handler_remove(const char *state_dir,
                                    const char *app_id);
int synapse_activity_handler_load_all(const char *state_dir,
                                      synapse_activity_handler out_handlers[SYNAPSE_ACTIVITY_MAX_HANDLERS],
                                      size_t *count_out);
const synapse_activity_handler *synapse_activity_handler_match(
    const synapse_activity_handler *handlers,
    size_t count,
    const char *app_id,
    synapse_activity_family family);
int synapse_activity_handlers_write_json(FILE *out,
                                         const synapse_activity_handler *handlers,
                                         size_t count);

/* Conflict check + fixed-argv launch planner + safe non-shell launcher */
int synapse_activity_plan_resume(const char *state_dir,
                                 const synapse_activity_v2 *item,
                                 const char *local_file_override,
                                 synapse_conflict_policy policy,
                                 synapse_activity_resume_plan *out_plan);
int synapse_activity_execute_plan(const synapse_activity_resume_plan *plan);
int synapse_activity_resume_plan_write_json(FILE *out,
                                            const synapse_activity_v2 *item,
                                            const synapse_activity_resume_plan *plan,
                                            bool consumed,
                                            bool launched);

#ifdef __cplusplus
}
#endif

#endif /* SYNAPSE_CONTINUITY_HANDOFF_SDK_H */
