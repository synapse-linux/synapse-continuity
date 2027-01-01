// SPDX-License-Identifier: MIT
// M08: Portable C17 2D Universal Keyboard & Pointer Topology, DPI normalization,
// modifier/emergency-return tracker, suspend/resume lifecycle, and drag-and-drop
// handoff descriptor (referencing file-stream/v2).
#ifndef SYNAPSE_CONTINUITY_INPUT_TOPOLOGY_V2_H
#define SYNAPSE_CONTINUITY_INPUT_TOPOLOGY_V2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define SYNAPSE_INPUT_TOPO_SCHEMA_V2 "synapse.continuity.input-topology/v2"
#define SYNAPSE_INPUT_DND_SCHEMA_V1 "synapse.continuity.input-dnd-handoff/v1"
#define SYNAPSE_INPUT_TOPO_DEFAULT_HOTKEY "Ctrl+Alt+Shift+Escape"

#define SYNAPSE_INPUT_TOPO_MAX_DEVICES 8U
#define SYNAPSE_INPUT_TOPO_MAX_MONITORS 8U
#define SYNAPSE_INPUT_MAX_HELD_KEYS 32U

#define SYNAPSE_INPUT_MOD_CTRL  (1U << 0)
#define SYNAPSE_INPUT_MOD_ALT   (1U << 1)
#define SYNAPSE_INPUT_MOD_SHIFT (1U << 2)
#define SYNAPSE_INPUT_MOD_SUPER (1U << 3)
#define SYNAPSE_INPUT_KEY_ESC   0x1BU

typedef enum {
    SYNAPSE_TOPO_EDGE_LEFT = 0,
    SYNAPSE_TOPO_EDGE_RIGHT = 1,
    SYNAPSE_TOPO_EDGE_TOP = 2,
    SYNAPSE_TOPO_EDGE_BOTTOM = 3
} synapse_topo_edge;

typedef enum {
    SYNAPSE_INPUT_LC_LOCAL = 0,
    SYNAPSE_INPUT_LC_REMOTE_ACTIVE = 1,
    SYNAPSE_INPUT_LC_SUSPENDED = 2,
    SYNAPSE_INPUT_LC_RECONNECTING = 3
} synapse_input_lifecycle_state;

typedef enum {
    SYNAPSE_INPUT_EV_EDGE_ENTER = 0,
    SYNAPSE_INPUT_EV_EMERGENCY_CHORD = 1,
    SYNAPSE_INPUT_EV_SUSPEND = 2,
    SYNAPSE_INPUT_EV_RESUME = 3,
    SYNAPSE_INPUT_EV_DISCONNECT = 4,
    SYNAPSE_INPUT_EV_RECONNECT_GRANTED = 5,
    SYNAPSE_INPUT_EV_REVOKE = 6,
    SYNAPSE_INPUT_EV_LEASE_EXPIRED = 7
} synapse_input_lifecycle_event;

typedef struct {
    char name[32];
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    double dpi_scale;
} synapse_topo_monitor;

typedef struct {
    char peer_id[64];
    char label[64];
    char keyboard_layout[32];
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    double dpi_scale;
    bool is_local;
    size_t monitor_count;
    synapse_topo_monitor monitors[SYNAPSE_INPUT_TOPO_MAX_MONITORS];
} synapse_topo_device;

typedef struct {
    char emergency_hotkey[64];
    uint64_t updated_at;
    size_t device_count;
    synapse_topo_device devices[SYNAPSE_INPUT_TOPO_MAX_DEVICES];
} synapse_input_topology;

typedef struct {
    bool matched;
    char target_peer[64];
    double target_x;
    double target_y;
    double src_dpi;
    double dst_dpi;
    char reason[64];
} synapse_topo_crossing_result;

typedef struct {
    uint32_t held_keys[SYNAPSE_INPUT_MAX_HELD_KEYS];
    size_t held_count;
    uint32_t mod_mask;
    char emergency_chord[64];
} synapse_input_mod_tracker;

typedef struct {
    synapse_input_lifecycle_state state;
    char active_peer[64];
    uint64_t emergency_returns;
    bool must_release_all;
} synapse_input_lifecycle;

const char *synapse_topo_edge_name(synapse_topo_edge edge);
bool synapse_topo_edge_parse(const char *s, synapse_topo_edge *out);

int synapse_input_topo_load(const char *state_dir, synapse_input_topology *out_topo);
int synapse_input_topo_save(const char *state_dir, const synapse_input_topology *topo);

int synapse_input_topo_set_device(const char *state_dir,
                                  const synapse_topo_device *dev,
                                  uint64_t now_epoch,
                                  char *reason_out,
                                  size_t reason_cap);

int synapse_input_topo_place_relative(const char *state_dir,
                                      const char *peer_id,
                                      const char *label,
                                      synapse_topo_edge edge,
                                      int32_t width,
                                      int32_t height,
                                      double dpi_scale,
                                      const char *layout,
                                      uint64_t now_epoch,
                                      char *reason_out,
                                      size_t reason_cap);

int synapse_input_topo_remove_device(const char *state_dir, const char *peer_id);

int synapse_input_topo_set_hotkey(const char *state_dir,
                                  const char *chord,
                                  uint64_t now_epoch);

int synapse_input_topo_resolve_crossing(const synapse_input_topology *topo,
                                        const char *from_peer,
                                        synapse_topo_edge edge,
                                        double pos_along_edge,
                                        synapse_topo_crossing_result *out_res);

void synapse_input_topo_scale_delta(double dx,
                                    double dy,
                                    double src_dpi,
                                    double dst_dpi,
                                    double *out_dx,
                                    double *out_dy);

void synapse_input_mod_init(synapse_input_mod_tracker *tracker, const char *emergency_chord);
bool synapse_input_mod_key_event(synapse_input_mod_tracker *tracker,
                                 uint32_t keycode,
                                 bool pressed,
                                 uint32_t mod_bit);
void synapse_input_mod_release_all(synapse_input_mod_tracker *tracker,
                                   uint32_t *out_keys,
                                   size_t cap,
                                   size_t *out_count);

void synapse_input_lifecycle_init(synapse_input_lifecycle *lc);
synapse_input_lifecycle_state synapse_input_lifecycle_step(synapse_input_lifecycle *lc,
                                                           synapse_input_lifecycle_event ev,
                                                           const char *peer_id,
                                                           bool grant_ok);

int synapse_input_topo_write_json(FILE *out, const synapse_input_topology *topo);
int synapse_input_topo_write_crossing_json(FILE *out,
                                           const synapse_topo_crossing_result *res,
                                           const char *drag_file_path);

#endif
