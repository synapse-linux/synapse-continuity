// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_INPUT_PORTAL_H
#define SYNAPSE_CONTINUITY_INPUT_PORTAL_H

#include <stdint.h>

typedef struct continuity_input_portal_session continuity_input_portal_session;

typedef enum {
    CONTINUITY_INPUT_PORTAL_OK = 0,
    CONTINUITY_INPUT_PORTAL_ARGUMENT,
    CONTINUITY_INPUT_PORTAL_NO_SESSION_BUS,
    CONTINUITY_INPUT_PORTAL_UNAVAILABLE,
    CONTINUITY_INPUT_PORTAL_UNSUPPORTED,
    CONTINUITY_INPUT_PORTAL_DENIED,
    CONTINUITY_INPUT_PORTAL_TIMEOUT,
    CONTINUITY_INPUT_PORTAL_PROTOCOL,
    CONTINUITY_INPUT_PORTAL_FAILURE
} continuity_input_portal_result;

/* Start a non-persistent XDG RemoteDesktop session, ask the user to approve
 * keyboard+pointer input, and connect to its EIS endpoint. No input is sent by
 * this function. Consent is owned by the desktop portal. */
continuity_input_portal_session *continuity_input_portal_open(
    continuity_input_portal_result *result);

/* Transfers ownership of the portal EIS descriptor to the caller exactly
 * once. The returned descriptor is ready for ei_setup_backend_fd(). */
int continuity_input_portal_take_eis_fd(continuity_input_portal_session *session);

/* Closes the portal session and releases its D-Bus connection. */
void continuity_input_portal_close(continuity_input_portal_session *session);

#endif
