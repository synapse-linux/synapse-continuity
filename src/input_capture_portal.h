// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_INPUT_CAPTURE_PORTAL_H
#define SYNAPSE_CONTINUITY_INPUT_CAPTURE_PORTAL_H

#include <stdbool.h>
#include <stdint.h>

typedef struct continuity_input_capture_portal continuity_input_capture_portal;

typedef enum {
    CONTINUITY_INPUT_CAPTURE_EDGE_LEFT = 0,
    CONTINUITY_INPUT_CAPTURE_EDGE_RIGHT,
    CONTINUITY_INPUT_CAPTURE_EDGE_TOP,
    CONTINUITY_INPUT_CAPTURE_EDGE_BOTTOM
} continuity_input_capture_edge;

typedef enum {
    CONTINUITY_INPUT_CAPTURE_PORTAL_OK = 0,
    CONTINUITY_INPUT_CAPTURE_PORTAL_ARGUMENT,
    CONTINUITY_INPUT_CAPTURE_PORTAL_NO_SESSION_BUS,
    CONTINUITY_INPUT_CAPTURE_PORTAL_UNAVAILABLE,
    CONTINUITY_INPUT_CAPTURE_PORTAL_UNSUPPORTED,
    CONTINUITY_INPUT_CAPTURE_PORTAL_DENIED,
    CONTINUITY_INPUT_CAPTURE_PORTAL_TIMEOUT,
    CONTINUITY_INPUT_CAPTURE_PORTAL_PROTOCOL,
    CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE
} continuity_input_capture_portal_result;

typedef enum {
    CONTINUITY_INPUT_CAPTURE_PORTAL_ACTIVATED = 0,
    CONTINUITY_INPUT_CAPTURE_PORTAL_DEACTIVATED,
    CONTINUITY_INPUT_CAPTURE_PORTAL_DISABLED,
    CONTINUITY_INPUT_CAPTURE_PORTAL_ZONES_CHANGED,
    CONTINUITY_INPUT_CAPTURE_PORTAL_CLOSED
} continuity_input_capture_portal_event_type;

typedef struct {
    continuity_input_capture_portal_event_type type;
    uint32_t activation_id;
    uint32_t barrier_id;
    uint32_t zone_set;
    bool has_activation_id;
    bool has_barrier_id;
    bool has_zone_set;
    bool has_cursor_position;
    double cursor_x;
    double cursor_y;
} continuity_input_capture_portal_event;

/* Opens a local-consent InputCapture session, selects one outer desktop edge as
 * its pointer barrier, connects EIS and enables future capture. V2 Start and
 * documented v1 CreateSession are supported; permission is never persisted. */
continuity_input_capture_portal *continuity_input_capture_portal_open(
    continuity_input_capture_edge edge,
    continuity_input_capture_portal_result *result);

/* The ConnectToEIS descriptor is transferred at most once. */
int continuity_input_capture_portal_take_eis_fd(
    continuity_input_capture_portal *portal);

/* Call when the portal bus fd is readable. */
continuity_input_capture_portal_result continuity_input_capture_portal_dispatch(
    continuity_input_capture_portal *portal);
int continuity_input_capture_portal_bus_fd(
    const continuity_input_capture_portal *portal);
int continuity_input_capture_portal_bus_events(
    const continuity_input_capture_portal *portal);
uint64_t continuity_input_capture_portal_bus_timeout(
    const continuity_input_capture_portal *portal);

bool continuity_input_capture_portal_enabled(
    const continuity_input_capture_portal *portal);
bool continuity_input_capture_portal_active(
    const continuity_input_capture_portal *portal);
/* Returns the current activation ID when the portal supplied one. */
bool continuity_input_capture_portal_activation_id(
    const continuity_input_capture_portal *portal, uint32_t *activation_id_out);
bool continuity_input_capture_portal_failed(
    const continuity_input_capture_portal *portal);

/* Re-reads zones, replaces the barrier, and re-enables capture. Required after
 * a ZonesChanged event; fails closed if no valid outer-edge zone is available. */
continuity_input_capture_portal_result continuity_input_capture_portal_refresh_zones(
    continuity_input_capture_portal *portal);
continuity_input_capture_portal_result continuity_input_capture_portal_disable(
    continuity_input_capture_portal *portal);
bool continuity_input_capture_portal_pop(
    continuity_input_capture_portal *portal,
    continuity_input_capture_portal_event *event);
void continuity_input_capture_portal_close(
    continuity_input_capture_portal *portal);

#endif
