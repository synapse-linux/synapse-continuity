// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_TOUCH_DASHBOARD_H
#define SYNAPSE_CONTINUITY_TOUCH_DASHBOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TD_DASH_ID_LEN 65U
#define TD_DASH_TITLE_LEN 65U
#define TD_DASH_PATH_LEN 129U
#define TD_DASH_MAX_PROCS 16U
#define TD_DASH_MAX_SOURCES 16U
#define TD_DASH_MAX_WIDGETS 32U
#define TD_DASH_MAX_PROFILES 32U
#define TD_DASH_MAX_FILE_BYTES 65536U

typedef struct {
    char id[TD_DASH_ID_LEN];
    char kind[32];
    char relative_path[TD_DASH_PATH_LEN];
    unsigned refresh_ms;
} touch_dashboard_source;

typedef struct {
    char id[TD_DASH_ID_LEN];
    char kind[32];
    char title[TD_DASH_TITLE_LEN];
    unsigned col;
    unsigned row;
    unsigned col_span;
    unsigned row_span;
    char source_id[TD_DASH_ID_LEN];
    size_t item_count;
} touch_dashboard_widget;

typedef struct {
    char id[TD_DASH_ID_LEN];
    char title[TD_DASH_TITLE_LEN];
    char focus_policy[32];
    char process_names[TD_DASH_MAX_PROCS][TD_DASH_TITLE_LEN];
    size_t process_count;
    char window_title_contains[TD_DASH_TITLE_LEN];
    unsigned priority;
    unsigned grid_cols;
    unsigned grid_rows;
    touch_dashboard_source sources[TD_DASH_MAX_SOURCES];
    size_t source_count;
    touch_dashboard_widget widgets[TD_DASH_MAX_WIDGETS];
    size_t widget_count;
} touch_dashboard_profile;

typedef struct {
    touch_dashboard_profile items[TD_DASH_MAX_PROFILES];
    size_t count;
    bool manual_pin;
    char pinned_id[TD_DASH_ID_LEN];
} touch_dashboard_catalog;

/* Load and strictly validate a declarative dashboard profile JSON file.
 * Fails closed on unknown dataSource/widget kinds, path traversal, out-of-bounds grid
 * coordinates, dangling sourceId references, or non-"non-activating" focus policy. */
int continuity_touch_dashboard_load_file(const char *path,
                                         touch_dashboard_profile *out,
                                         char *err_buf, size_t err_cap);

/* Install a validated profile into <state_dir>/dashboards/<id>.json (atomic 0600). */
int continuity_touch_dashboard_install(const char *state_dir,
                                       const char *src_path,
                                       touch_dashboard_profile *out,
                                       char *err_buf, size_t err_cap);

int continuity_touch_dashboard_remove(const char *state_dir, const char *profile_id);

/* Load all installed profiles + manual pin state. */
int continuity_touch_dashboard_list(const char *state_dir, touch_dashboard_catalog *out);

/* Pin a specific profile manually or pass NULL/"" to restore app-aware auto-resolution. */
int continuity_touch_dashboard_set_active(const char *state_dir, const char *profile_id);

/* Resolve which companion dashboard profile should be shown for the active host app. */
int continuity_touch_dashboard_resolve(const char *state_dir,
                                       const char *process_name,
                                       const char *window_title,
                                       touch_dashboard_profile *out,
                                       bool *matched_out,
                                       char *reason_out, size_t reason_cap);

/* Read a sanctioned read-only json-file data source inside feed_root (no traversal, no symlinks). */
int continuity_touch_dashboard_read_feed(const char *state_dir,
                                         const char *profile_id,
                                         const char *source_id,
                                         const char *feed_root,
                                         char **json_out);

void continuity_touch_dashboard_print_profile(const touch_dashboard_profile *p, bool json_fmt);
void continuity_touch_dashboard_print_catalog(const touch_dashboard_catalog *cat, bool json_fmt);

#endif
