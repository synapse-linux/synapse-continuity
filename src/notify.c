// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <systemd/sd-bus.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Desktop notification delivery belongs to the session helper, never to the
 * broker: the broker owns state and policy and must not open a session bus.
 * This file is compiled into the CLI only, so the boundary is enforced by the
 * build rather than by a comment. */

#define NOTIFY_BUS "org.freedesktop.Notifications"
#define NOTIFY_PATH "/org/freedesktop/Notifications"
#define NOTIFY_IFACE "org.freedesktop.Notifications"
/* A notification is presented for a bounded time instead of lingering until
 * dismissed. The value is a presentation choice, not a protocol requirement. */
#define NOTIFY_EXPIRE_MS 10000
#define NOTIFY_TIMEOUT_USEC ((uint64_t)5 * 1000000ULL)

static void set_reason(char *reason, size_t cap, const char *text) {
    if (reason && cap) snprintf(reason, cap, "%s", text ? text : "notify-failed");
}

int continuity_notify_present(const char *app_name, const char *icon, const char *summary,
                              const char *body, uint32_t *id_out, char *reason, size_t reason_cap) {
    if (!summary || !body || !id_out) {
        set_reason(reason, reason_cap, "notify-arguments");
        return -1;
    }
    *id_out = 0;

    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) != 0) {
        set_reason(reason, reason_cap, "no-session-bus");
        return -1;
    }
    sd_bus_set_method_call_timeout(bus, NOTIFY_TIMEOUT_USEC);

    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    uint32_t notify_id = 0;
    int rc = sd_bus_call_method(bus, NOTIFY_BUS, NOTIFY_PATH, NOTIFY_IFACE, "Notify", &error, &reply,
                                "susssasa{sv}i",
                                app_name ? app_name : SYNAPSE_NOTIFY_APP,
                                (uint32_t)0,
                                icon ? icon : "",
                                summary,
                                body,
                                0, NULL,   /* actions: empty array */
                                0, NULL,   /* hints: empty dictionary */
                                NOTIFY_EXPIRE_MS);
    if (rc < 0) {
        const char *name = error.name ? error.name : "";
        if (strstr(name, "ServiceUnknown") != NULL)
            set_reason(reason, reason_cap, "notify-daemon-absent");
        else if (strstr(name, "Timeout") != NULL || strstr(name, "timed out") != NULL)
            set_reason(reason, reason_cap, "notify-timeout");
        else if (strstr(name, "AccessDenied") != NULL || strstr(name, "Permission") != NULL)
            set_reason(reason, reason_cap, "notify-denied");
        else
            set_reason(reason, reason_cap, "notify-refused");
        sd_bus_error_free(&error);
        if (reply) sd_bus_message_unref(reply);
        sd_bus_flush_close_unref(bus);
        return -1;
    }
    sd_bus_error_free(&error);

    /* The daemon answers with the identifier it assigned. A reply without one
     * is not a delivery: the presentation cannot be correlated afterwards. */
    if (sd_bus_message_read(reply, "u", &notify_id) < 0) {
        set_reason(reason, reason_cap, "notify-no-id");
        sd_bus_message_unref(reply);
        sd_bus_flush_close_unref(bus);
        return -1;
    }
    sd_bus_message_unref(reply);
    sd_bus_flush_close_unref(bus);
    *id_out = notify_id;
    return 0;
}

int continuity_notify_present_urgent(const char *app_name, const char *icon, const char *summary,
                                     const char *body, uint32_t *id_out, char *reason, size_t reason_cap) {
    if (!summary || !body || !id_out) {
        set_reason(reason, reason_cap, "notify-arguments");
        return -1;
    }
    *id_out = 0;

    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) != 0) {
        set_reason(reason, reason_cap, "no-session-bus");
        return -1;
    }
    sd_bus_set_method_call_timeout(bus, NOTIFY_TIMEOUT_USEC);

    sd_bus_message *call = NULL;
    int rc = sd_bus_message_new_method_call(bus, &call, NOTIFY_BUS, NOTIFY_PATH,
                                            NOTIFY_IFACE, "Notify");
    if (rc >= 0) rc = sd_bus_message_append(call, "susss",
                                            app_name ? app_name : SYNAPSE_NOTIFY_APP,
                                            (uint32_t)0,
                                            icon ? icon : "dialog-warning",
                                            summary,
                                            body);
    if (rc >= 0) rc = sd_bus_message_open_container(call, SD_BUS_TYPE_ARRAY, "s");
    if (rc >= 0) rc = sd_bus_message_close_container(call);
    if (rc >= 0) rc = sd_bus_message_open_container(call, SD_BUS_TYPE_ARRAY, "{sv}");
    if (rc >= 0) rc = sd_bus_message_open_container(call, SD_BUS_TYPE_DICT_ENTRY, "sv");
    if (rc >= 0) rc = sd_bus_message_append(call, "s", "urgency");
    if (rc >= 0) rc = sd_bus_message_open_container(call, SD_BUS_TYPE_VARIANT, "y");
    if (rc >= 0) rc = sd_bus_message_append(call, "y", (uint8_t)2U);
    if (rc >= 0) rc = sd_bus_message_close_container(call);
    if (rc >= 0) rc = sd_bus_message_close_container(call);
    if (rc >= 0) rc = sd_bus_message_close_container(call);
    if (rc >= 0) rc = sd_bus_message_append(call, "i", (int32_t)20000);
    if (rc < 0) {
        if (call) sd_bus_message_unref(call);
        sd_bus_flush_close_unref(bus);
        set_reason(reason, reason_cap, "notify-arguments");
        return -1;
    }

    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    rc = sd_bus_call(bus, call, NOTIFY_TIMEOUT_USEC, &error, &reply);
    sd_bus_message_unref(call);
    if (rc < 0) {
        const char *name = error.name ? error.name : "";
        if (strstr(name, "ServiceUnknown") != NULL)
            set_reason(reason, reason_cap, "notify-daemon-absent");
        else if (strstr(name, "Timeout") != NULL || strstr(name, "timed out") != NULL)
            set_reason(reason, reason_cap, "notify-timeout");
        else if (strstr(name, "AccessDenied") != NULL || strstr(name, "Permission") != NULL)
            set_reason(reason, reason_cap, "notify-denied");
        else
            set_reason(reason, reason_cap, "notify-refused");
        sd_bus_error_free(&error);
        if (reply) sd_bus_message_unref(reply);
        sd_bus_flush_close_unref(bus);
        return -1;
    }
    sd_bus_error_free(&error);
    uint32_t notify_id = 0;
    if (sd_bus_message_read(reply, "u", &notify_id) < 0) {
        set_reason(reason, reason_cap, "notify-no-id");
        sd_bus_message_unref(reply);
        sd_bus_flush_close_unref(bus);
        return -1;
    }
    sd_bus_message_unref(reply);
    sd_bus_flush_close_unref(bus);
    *id_out = notify_id;
    return 0;
}
