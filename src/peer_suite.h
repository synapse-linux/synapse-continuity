// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_PEER_SUITE_H
#define SYNAPSE_CONTINUITY_PEER_SUITE_H

#include "continuity_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Cross-Node Media Snapshot (media-control/v1) ---- */
#define CONTINUITY_MEDIA_MIME "application/x-synapse-media+v1"
#define SYNAPSE_PEER_MEDIA_REPORT_SCHEMA "synapse.continuity.peer-media-report/v1"
#define SYNAPSE_PEER_MEDIA_LIST_SCHEMA "synapse.continuity.peer-media/v1"
#define CONTINUITY_MEDIA_DOC_MAX 8192U
#define CONTINUITY_PEER_MEDIA_MAX_REPORTS 16U
#define CONTINUITY_PEER_MEDIA_MAX_PLAYERS 4U
#define CONTINUITY_PEER_MEDIA_SUMMARY_LEN 128U

typedef struct {
    char id[CONTINUITY_MEDIA_PLAYER_ID_LEN];
    char service[CONTINUITY_MEDIA_SERVICE_LEN];
    char desktop_entry[CONTINUITY_MEDIA_DESKTOP_LEN];
    char playback_status[CONTINUITY_MEDIA_STATUS_LEN];
    char title[CONTINUITY_PEER_MEDIA_SUMMARY_LEN];
    char artist[CONTINUITY_PEER_MEDIA_SUMMARY_LEN];
    int can_control;
    int can_play;
    int can_pause;
    int can_go_next;
    int can_go_previous;
    int can_seek;
} continuity_peer_media_player;

typedef struct {
    char peer[CONTINUITY_PEER_ID_LEN];
    bool available;
    char reason[32];
    uint64_t player_count;
    size_t stored_count;
    continuity_peer_media_player players[CONTINUITY_PEER_MEDIA_MAX_PLAYERS];
    uint64_t reported_at;
    bool origin_proven;
    char trust[16];
} continuity_peer_media_report;

int continuity_peer_media_report_write(const continuity_media_inventory *inventory,
                                       const char *peer_id, uint64_t reported_at,
                                       char *out, size_t cap);
int continuity_peer_media_record(const char *state_dir, const char *peer_id,
                                 const char *doc, size_t len,
                                 bool origin_proven, const char *trust,
                                 continuity_peer_media_report *out_report,
                                 char *reason, size_t reason_cap);
int continuity_peer_media_print(const char *state_dir, output_format format);

/* ---- Registered Activity Handoff (activity-handoff/v1) ---- */
#define CONTINUITY_HANDOFF_MIME "application/x-synapse-handoff+v1"
#define SYNAPSE_HANDOFF_WIRE_SCHEMA "synapse.continuity.handoff/v1"
#define SYNAPSE_HANDOFF_LIST_SCHEMA "synapse.continuity.handoffs/v1"
#define CONTINUITY_HANDOFF_DOC_MAX 4096U
#define CONTINUITY_HANDOFF_MAX_RECORDS 16U
#define CONTINUITY_HANDOFF_APP_LEN 65U
#define CONTINUITY_HANDOFF_URI_LEN 1025U
#define CONTINUITY_HANDOFF_TITLE_LEN 129U
#define CONTINUITY_HANDOFF_TTL_MIN_SEC 30U
#define CONTINUITY_HANDOFF_TTL_MAX_SEC 3600U
#define CONTINUITY_HANDOFF_TTL_DEFAULT_SEC 300U

typedef struct {
    char id[40];
    char peer[CONTINUITY_PEER_ID_LEN];
    char app_id[CONTINUITY_HANDOFF_APP_LEN];
    char uri[CONTINUITY_HANDOFF_URI_LEN];
    char title[CONTINUITY_HANDOFF_TITLE_LEN];
    uint64_t created_at;
    uint64_t expires_at;
    uint32_t ttl_seconds;
    bool origin_proven;
    char trust[16];
} continuity_handoff_item;

bool continuity_handoff_token_valid(const char *token);
bool continuity_handoff_app_valid(const char *app_id);
bool continuity_handoff_uri_valid(const char *uri);
int continuity_handoff_build_live_json(const char *app_id, const char *uri, const char *title,
                                       uint32_t ttl_seconds, uint64_t now_epoch,
                                       char *out, size_t cap);
bool continuity_handoff_has_live_ttl(const char *doc, size_t len);
int continuity_handoff_record(const char *state_dir, const char *peer_id,
                              const char *doc, size_t len,
                              bool origin_proven, const char *trust,
                              uint64_t now_epoch,
                              continuity_handoff_item *out_item,
                              char *reason, size_t reason_cap);
int continuity_handoff_print_list(const char *state_dir, uint64_t now_epoch, output_format format);
int continuity_handoff_find_item(const char *state_dir, const char *id,
                                 continuity_handoff_item *out_item);
int continuity_handoff_accept_item(const char *state_dir, const char *id, uint64_t now_epoch,
                                   continuity_handoff_item *out_item,
                                   char *reason, size_t reason_cap);
int continuity_handoff_dismiss_item(const char *state_dir, const char *id,
                                    char *reason, size_t reason_cap);

/* ---- Rate-Limited Peer Attention / Find-Ring (find-ring/v1) ---- */
#define CONTINUITY_RING_MIME "application/x-synapse-ring+v1"
#define SYNAPSE_RING_WIRE_SCHEMA "synapse.continuity.ring-request/v1"
#define SYNAPSE_RING_STATUS_SCHEMA "synapse.continuity.ring-status/v1"
#define SYNAPSE_RING_LIST_SCHEMA "synapse.continuity.rings/v1"
#define CONTINUITY_RING_DOC_MAX 1024U
#define CONTINUITY_RING_MAX_EVENTS 16U
#define CONTINUITY_RING_NOTE_LEN 128U
#define CONTINUITY_RING_COOLDOWN_SEC 10U
#define CONTINUITY_RING_ARM_MIN_SEC 60U
#define CONTINUITY_RING_ARM_MAX_SEC 86400U
#define CONTINUITY_RING_ARM_DEFAULT_SEC 3600U

typedef struct {
    char id[40];
    char peer[CONTINUITY_PEER_ID_LEN];
    char note[CONTINUITY_RING_NOTE_LEN];
    uint64_t received_at;
    uint64_t alerted_at;
    uint32_t notify_id;
    bool origin_proven;
    char trust[16];
} continuity_ring_event;

bool continuity_ring_token_valid(const char *token);
int continuity_ring_arm(const char *state_dir, uint32_t duration_seconds,
                        bool require_verified, uint64_t now_epoch);
int continuity_ring_disarm(const char *state_dir);
bool continuity_ring_is_armed(const char *state_dir, uint64_t now_epoch);
int continuity_ring_print_status(const char *state_dir, uint64_t now_epoch, output_format format);
int continuity_ring_request_write(const char *note, uint64_t requested_at, char *out, size_t cap);
int continuity_ring_record(const char *state_dir, const char *peer_id,
                           const char *doc, size_t len,
                           bool origin_proven, const char *trust,
                           uint64_t now_epoch,
                           continuity_ring_event *out_event,
                           char *reason, size_t reason_cap);
int continuity_ring_print_list(const char *state_dir, output_format format);
int continuity_ring_mark_alerted(const char *state_dir, const char *id,
                                 uint64_t now_epoch, uint32_t notify_id,
                                 continuity_ring_event *out_event,
                                 char *reason, size_t reason_cap);
int continuity_ring_find_event(const char *state_dir, const char *id,
                               continuity_ring_event *out_event);

/* ---- File Transfer Basename & SHA-256 Metadata Helpers ---- */
#define CONTINUITY_FILE_NAME_LEN 256U
#define CONTINUITY_SHA256_HEX_LEN 65U

bool continuity_file_name_valid(const char *name);
int continuity_file_basename_sanitize(const char *path, char *out, size_t cap);
bool continuity_sha256_hex_valid(const char *hex);
int continuity_fd_sha256_hex(int fd, uint64_t expected_len, char out_hex[CONTINUITY_SHA256_HEX_LEN]);
int continuity_path_sha256_hex(const char *path, uint64_t *bytes_out, char out_hex[CONTINUITY_SHA256_HEX_LEN]);

#endif
