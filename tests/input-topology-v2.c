// SPDX-License-Identifier: MIT
// M08 unit tests for universal keyboard & pointer 2D topology, DPI scaling,
// modifier/emergency-return tracker, suspend/resume lifecycle, and DnD handoff.
#include "input_topology_v2.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void mk_dir(const char *p) {
    mkdir(p, 0700);
}

int main(void) {
    const char *dir = "/tmp/synapse-m08-topo-unit";
    mk_dir(dir);
    remove("/tmp/synapse-m08-topo-unit/input-topology-v2.json");

    /* 1. Default local host + atomic save/reload */
    synapse_input_topology topo;
    assert(synapse_input_topo_load(dir, &topo) == 0);
    assert(topo.device_count == 1U);
    assert(topo.devices[0].is_local);
    assert(strcmp(topo.emergency_hotkey, "Ctrl+Alt+Shift+Escape") == 0);

    /* 2. Place peer on right edge with cross-DPI scale */
    char reason[64] = "";
    assert(synapse_input_topo_place_relative(dir, "win11-studio", "Windows 11 Studio",
                                             SYNAPSE_TOPO_EDGE_RIGHT, 2560, 1440, 1.0,
                                             "it", 1700000000U, reason, sizeof(reason)) == 0);
    assert(synapse_input_topo_load(dir, &topo) == 0);
    assert(topo.device_count == 2U);
    assert(topo.devices[1].x == 1920);

    /* Reject overlapping geometry */
    synapse_topo_device overlap;
    memset(&overlap, 0, sizeof(overlap));
    snprintf(overlap.peer_id, sizeof(overlap.peer_id), "bad-peer");
    overlap.x = 100; overlap.y = 100; overlap.width = 1920; overlap.height = 1080;
    overlap.dpi_scale = 1.0;
    assert(synapse_input_topo_set_device(dir, &overlap, 1700000001U, reason, sizeof(reason)) != 0);
    assert(strcmp(reason, "geometry-overlap") == 0);

    /* Reject invalid DPI */
    overlap.x = 5000; overlap.dpi_scale = 9.0;
    assert(synapse_input_topo_set_device(dir, &overlap, 1700000001U, reason, sizeof(reason)) != 0);
    assert(strcmp(reason, "invalid-dpi-scale") == 0);

    /* 3. Cross-DPI edge crossing resolution & delta scaling */
    topo.devices[0].dpi_scale = 1.6;
    synapse_topo_crossing_result res;
    assert(synapse_input_topo_resolve_crossing(&topo, "local", SYNAPSE_TOPO_EDGE_RIGHT, 540.0, &res) == 0);
    assert(res.matched);
    assert(strcmp(res.target_peer, "win11-studio") == 0);
    assert(fabs(res.target_x - 0.0) < 0.01);
    assert(res.target_y > 0.0 && res.target_y < 1440.0);

    double dx = 0.0, dy = 0.0;
    synapse_input_topo_scale_delta(16.0, -8.0, 1.6, 1.0, &dx, &dy);
    assert(fabs(dx - 10.0) < 0.01);
    assert(fabs(dy - (-5.0)) < 0.01);

    /* 4. Modifier tracker + emergency return chord + release all */
    synapse_input_mod_tracker mt;
    synapse_input_mod_init(&mt, SYNAPSE_INPUT_TOPO_DEFAULT_HOTKEY);
    assert(!synapse_input_mod_key_event(&mt, 29, true, SYNAPSE_INPUT_MOD_CTRL));
    assert(!synapse_input_mod_key_event(&mt, 56, true, SYNAPSE_INPUT_MOD_ALT));
    assert(!synapse_input_mod_key_event(&mt, 42, true, SYNAPSE_INPUT_MOD_SHIFT));
    assert(synapse_input_mod_key_event(&mt, SYNAPSE_INPUT_KEY_ESC, true, 0U));
    uint32_t rel[16];
    size_t rel_n = 0U;
    synapse_input_mod_release_all(&mt, rel, 16U, &rel_n);
    assert(rel_n == 4U);
    assert(mt.held_count == 0U && mt.mod_mask == 0U);

    /* 5. Suspend/resume & disconnect lifecycle (never auto-recapture) */
    synapse_input_lifecycle lc;
    synapse_input_lifecycle_init(&lc);
    assert(synapse_input_lifecycle_step(&lc, SYNAPSE_INPUT_EV_EDGE_ENTER, "win11-studio", true)
           == SYNAPSE_INPUT_LC_REMOTE_ACTIVE);
    assert(synapse_input_lifecycle_step(&lc, SYNAPSE_INPUT_EV_SUSPEND, NULL, false)
           == SYNAPSE_INPUT_LC_SUSPENDED);
    assert(lc.must_release_all);
    assert(synapse_input_lifecycle_step(&lc, SYNAPSE_INPUT_EV_RESUME, NULL, true)
           == SYNAPSE_INPUT_LC_LOCAL);

    /* Disconnect -> grant denied on reconnect -> lands safely in LOCAL */
    assert(synapse_input_lifecycle_step(&lc, SYNAPSE_INPUT_EV_EDGE_ENTER, "win11-studio", true)
           == SYNAPSE_INPUT_LC_REMOTE_ACTIVE);
    assert(synapse_input_lifecycle_step(&lc, SYNAPSE_INPUT_EV_DISCONNECT, NULL, false)
           == SYNAPSE_INPUT_LC_RECONNECTING);
    assert(lc.must_release_all);
    assert(synapse_input_lifecycle_step(&lc, SYNAPSE_INPUT_EV_RECONNECT_GRANTED, "win11-studio", false)
           == SYNAPSE_INPUT_LC_LOCAL);
    assert(lc.must_release_all);

    /* 6. Edge drag-and-drop JSON handoff validation */
    FILE *mem = fopen("/tmp/synapse-m08-dnd.json", "wb");
    assert(mem != NULL);
    assert(synapse_input_topo_write_crossing_json(mem, &res, "/home/paperboy/report.pdf") == 0);
    fclose(mem);
    mem = fopen("/tmp/synapse-m08-dnd.json", "wb");
    assert(synapse_input_topo_write_crossing_json(mem, &res, "relative/bad.txt") != 0);
    fclose(mem);
    remove("/tmp/synapse-m08-dnd.json");

    /* 7. Refuse removing local host, allow removing peer */
    assert(synapse_input_topo_remove_device(dir, "local") != 0);
    assert(synapse_input_topo_remove_device(dir, "win11-studio") == 0);
    assert(synapse_input_topo_load(dir, &topo) == 0);
    assert(topo.device_count == 1U);

    puts("input-topology-v2-unit=PASS");
    return 0;
}
