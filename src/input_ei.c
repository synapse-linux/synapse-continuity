// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_ei.h"

#include <libei.h>
#include <linux/input-event-codes.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CONTINUITY_INPUT_EI_DEVICE_MAX 16U
#define CONTINUITY_INPUT_EI_EVENT_LIMIT 4096.0

struct continuity_input_ei_device {
    struct ei_device *device;
    uint32_t emulation_sequence;
    bool resumed;
    bool emulating;
    bool keys[KEY_MAX + 1U];
    bool buttons[KEY_MAX + 1U];
};

struct continuity_input_ei_sink {
    struct ei *context;
    struct continuity_input_ei_device devices[CONTINUITY_INPUT_EI_DEVICE_MAX];
    size_t device_count;
    size_t seat_count;
    bool connected;
    bool failed;
};

static void device_clear(struct continuity_input_ei_device *device) {
    if (!device) return;
    if (device->device) ei_device_unref(device->device);
    memset(device, 0, sizeof(*device));
}

static void devices_clear(continuity_input_ei_sink *sink) {
    if (!sink) return;
    for (size_t i = 0; i < sink->device_count; i++) device_clear(&sink->devices[i]);
    sink->device_count = 0;
}

static int device_index(const continuity_input_ei_sink *sink, struct ei_device *device) {
    if (!sink || !device) return -1;
    for (size_t i = 0; i < sink->device_count; i++)
        if (sink->devices[i].device == device) return (int)i;
    return -1;
}

static int device_for_capability(const continuity_input_ei_sink *sink,
                                 enum ei_device_capability capability) {
    if (!sink) return -1;
    int found = -1;
    for (size_t i = 0; i < sink->device_count; i++) {
        const struct continuity_input_ei_device *entry = &sink->devices[i];
        if (!entry->resumed || !ei_device_has_capability(entry->device, capability)) continue;
        if (found >= 0) return -2;
        found = (int)i;
    }
    return found;
}

static bool sink_ready_for(const continuity_input_ei_sink *sink,
                           enum ei_device_capability capability) {
    if (!sink || !sink->context || sink->failed || !sink->connected) return false;
    return device_for_capability(sink, capability) >= 0;
}

static void sink_handle_event(continuity_input_ei_sink *sink, struct ei_event *event) {
    enum ei_event_type type = ei_event_get_type(event);
    struct ei_device *device = ei_event_get_device(event);
    switch (type) {
    case EI_EVENT_CONNECT:
        sink->connected = true;
        break;
    case EI_EVENT_DISCONNECT:
        sink->connected = false;
        sink->failed = true;
        devices_clear(sink);
        break;
    case EI_EVENT_SEAT_ADDED: {
        struct ei_seat *seat = ei_event_get_seat(event);
        if (!seat) {
            sink->failed = true;
            break;
        }
        sink->seat_count++;
        if (sink->seat_count > 1U) {
            sink->failed = true;
            break;
        }
        ei_seat_bind_capabilities(seat,
                                  EI_DEVICE_CAP_KEYBOARD,
                                  EI_DEVICE_CAP_POINTER,
                                  EI_DEVICE_CAP_BUTTON,
                                  EI_DEVICE_CAP_SCROLL,
                                  NULL);
        break;
    }
    case EI_EVENT_DEVICE_ADDED: {
        if (!device) {
            sink->failed = true;
            break;
        }
        bool supported = ei_device_has_capability(device, EI_DEVICE_CAP_KEYBOARD) ||
                         ei_device_has_capability(device, EI_DEVICE_CAP_POINTER) ||
                         ei_device_has_capability(device, EI_DEVICE_CAP_BUTTON) ||
                         ei_device_has_capability(device, EI_DEVICE_CAP_SCROLL);
        if (!supported) {
            ei_device_close(device);
            break;
        }
        if (sink->device_count >= CONTINUITY_INPUT_EI_DEVICE_MAX) {
            ei_device_close(device);
            sink->failed = true;
            break;
        }
        struct continuity_input_ei_device *entry = &sink->devices[sink->device_count++];
        memset(entry, 0, sizeof(*entry));
        entry->device = ei_device_ref(device);
        break;
    }
    case EI_EVENT_SEAT_REMOVED:
        if (sink->seat_count > 0U) sink->seat_count--;
        break;
    case EI_EVENT_DEVICE_REMOVED: {
        int index = device_index(sink, device);
        if (index < 0) break;
        device_clear(&sink->devices[index]);
        size_t last = sink->device_count - 1U;
        if ((size_t)index != last) {
            sink->devices[index] = sink->devices[last];
            memset(&sink->devices[last], 0, sizeof(sink->devices[last]));
        }
        sink->device_count--;
        break;
    }
    case EI_EVENT_DEVICE_PAUSED: {
        int index = device_index(sink, device);
        if (index >= 0) {
            sink->devices[index].resumed = false;
            sink->devices[index].emulating = false;
            memset(sink->devices[index].keys, 0, sizeof(sink->devices[index].keys));
            memset(sink->devices[index].buttons, 0, sizeof(sink->devices[index].buttons));
        }
        break;
    }
    case EI_EVENT_DEVICE_RESUMED: {
        int index = device_index(sink, device);
        if (index < 0) {
            sink->failed = true;
            break;
        }
        struct continuity_input_ei_device *entry = &sink->devices[index];
        if (entry->emulation_sequence == UINT32_MAX) {
            sink->failed = true;
            break;
        }
        memset(entry->keys, 0, sizeof(entry->keys));
        memset(entry->buttons, 0, sizeof(entry->buttons));
        entry->resumed = true;
        entry->emulating = false;
        break;
    }
    default:
        /* The sender does not consume input events from EIS. Unknown and
         * receiver-only events remain owned by libei and are discarded. */
        break;
    }
}

continuity_input_ei_sink *continuity_input_ei_sink_new(
    int portal_fd, continuity_input_ei_result *result) {
    if (result) *result = CONTINUITY_INPUT_EI_ARGUMENT;
    if (portal_fd < 0) return NULL;

    continuity_input_ei_sink *sink = calloc(1, sizeof(*sink));
    if (!sink) {
        close(portal_fd);
        if (result) *result = CONTINUITY_INPUT_EI_FAILURE;
        return NULL;
    }
    sink->context = ei_new_sender(NULL);
    if (!sink->context) {
        close(portal_fd);
        free(sink);
        if (result) *result = CONTINUITY_INPUT_EI_FAILURE;
        return NULL;
    }
    ei_configure_name(sink->context, "Synapse Continuity");
    int rc = ei_setup_backend_fd(sink->context, portal_fd);
    if (rc < 0) {
        sink->failed = true;
        ei_unref(sink->context);
        free(sink);
        if (result) *result = CONTINUITY_INPUT_EI_FAILURE;
        return NULL;
    }
    if (result) *result = CONTINUITY_INPUT_EI_OK;
    return sink;
}

static void sink_neutralize(continuity_input_ei_sink *sink) {
    /* A protocol/backend failure can set failed while the EIS connection and
     * virtual devices are still usable. Try to release held input unless the
     * portal connection itself is gone. */
    if (!sink || !sink->context || !sink->connected) return;
    bool sent = false;
    for (size_t i = 0; i < sink->device_count; i++) {
        struct continuity_input_ei_device *entry = &sink->devices[i];
        if (!entry->resumed) {
            memset(entry->keys, 0, sizeof(entry->keys));
            memset(entry->buttons, 0, sizeof(entry->buttons));
            continue;
        }
        bool device_sent = false;
        if (ei_device_has_capability(entry->device, EI_DEVICE_CAP_KEYBOARD)) {
            for (uint32_t code = 1; code <= KEY_MAX; code++) {
                if (!entry->keys[code]) continue;
                ei_device_keyboard_key(entry->device, code, false);
                entry->keys[code] = false;
                device_sent = true;
            }
        }
        if (ei_device_has_capability(entry->device, EI_DEVICE_CAP_BUTTON)) {
            for (uint32_t code = BTN_MISC; code <= KEY_MAX; code++) {
                if (!entry->buttons[code]) continue;
                ei_device_button_button(entry->device, code, false);
                entry->buttons[code] = false;
                device_sent = true;
            }
        }
        if (device_sent) {
            ei_device_frame(entry->device, ei_now(sink->context));
            sent = true;
        }
        if (entry->emulating) {
            ei_device_stop_emulating(entry->device);
            sent = true;
        }
        entry->emulating = false;
    }
    if (sent) ei_dispatch(sink->context);
}

void continuity_input_ei_sink_free(continuity_input_ei_sink *sink) {
    if (!sink) return;
    sink_neutralize(sink);
    devices_clear(sink);
    if (sink->context) ei_unref(sink->context);
    free(sink);
}

int continuity_input_ei_sink_fd(const continuity_input_ei_sink *sink) {
    if (!sink || !sink->context || sink->failed) return -1;
    return ei_get_fd(sink->context);
}

bool continuity_input_ei_sink_connected(const continuity_input_ei_sink *sink) {
    return sink && sink->connected && !sink->failed;
}

bool continuity_input_ei_sink_ready(const continuity_input_ei_sink *sink) {
    return sink_ready_for(sink, EI_DEVICE_CAP_KEYBOARD) &&
           sink_ready_for(sink, EI_DEVICE_CAP_POINTER) &&
           sink_ready_for(sink, EI_DEVICE_CAP_BUTTON);
}

continuity_input_ei_result continuity_input_ei_sink_dispatch(
    continuity_input_ei_sink *sink) {
    if (!sink || !sink->context) return CONTINUITY_INPUT_EI_ARGUMENT;
    if (sink->failed) return CONTINUITY_INPUT_EI_FAILURE;
    ei_dispatch(sink->context);
    for (;;) {
        struct ei_event *event = ei_get_event(sink->context);
        if (!event) break;
        sink_handle_event(sink, event);
        ei_event_unref(event);
        if (sink->failed) break;
    }
    if (sink->failed) return CONTINUITY_INPUT_EI_FAILURE;
    if (!sink->connected) return CONTINUITY_INPUT_EI_NOT_CONNECTED;
    return CONTINUITY_INPUT_EI_OK;
}

static continuity_input_ei_result validate_event(const continuity_input_ei_event *event,
                                                  enum ei_device_capability *capability) {
    if (!event || !capability) return CONTINUITY_INPUT_EI_ARGUMENT;
    switch (event->type) {
    case CONTINUITY_INPUT_EI_POINTER_MOTION:
        if (!isfinite(event->data.motion.dx) || !isfinite(event->data.motion.dy) ||
            fabs(event->data.motion.dx) > CONTINUITY_INPUT_EI_EVENT_LIMIT ||
            fabs(event->data.motion.dy) > CONTINUITY_INPUT_EI_EVENT_LIMIT ||
            (event->data.motion.dx == 0.0 && event->data.motion.dy == 0.0))
            return CONTINUITY_INPUT_EI_INVALID_EVENT;
        *capability = EI_DEVICE_CAP_POINTER;
        return CONTINUITY_INPUT_EI_OK;
    case CONTINUITY_INPUT_EI_KEY:
        if (event->data.key.code == KEY_RESERVED || event->data.key.code > KEY_MAX)
            return CONTINUITY_INPUT_EI_INVALID_EVENT;
        *capability = EI_DEVICE_CAP_KEYBOARD;
        return CONTINUITY_INPUT_EI_OK;
    case CONTINUITY_INPUT_EI_BUTTON:
        if (event->data.button.code < BTN_MISC || event->data.button.code > KEY_MAX)
            return CONTINUITY_INPUT_EI_INVALID_EVENT;
        *capability = EI_DEVICE_CAP_BUTTON;
        return CONTINUITY_INPUT_EI_OK;
    case CONTINUITY_INPUT_EI_SCROLL_DELTA:
        if (!isfinite(event->data.scroll.dx) || !isfinite(event->data.scroll.dy) ||
            fabs(event->data.scroll.dx) > CONTINUITY_INPUT_EI_EVENT_LIMIT ||
            fabs(event->data.scroll.dy) > CONTINUITY_INPUT_EI_EVENT_LIMIT ||
            (event->data.scroll.dx == 0.0 && event->data.scroll.dy == 0.0))
            return CONTINUITY_INPUT_EI_INVALID_EVENT;
        *capability = EI_DEVICE_CAP_SCROLL;
        return CONTINUITY_INPUT_EI_OK;
    case CONTINUITY_INPUT_EI_SCROLL_DISCRETE:
        if (event->data.discrete.dx < -4096 || event->data.discrete.dx > 4096 ||
            event->data.discrete.dy < -4096 || event->data.discrete.dy > 4096 ||
            (event->data.discrete.dx == 0 && event->data.discrete.dy == 0))
            return CONTINUITY_INPUT_EI_INVALID_EVENT;
        *capability = EI_DEVICE_CAP_SCROLL;
        return CONTINUITY_INPUT_EI_OK;
    case CONTINUITY_INPUT_EI_SCROLL_STOP:
    case CONTINUITY_INPUT_EI_SCROLL_CANCEL:
        if (!event->data.scroll_control.x && !event->data.scroll_control.y)
            return CONTINUITY_INPUT_EI_INVALID_EVENT;
        *capability = EI_DEVICE_CAP_SCROLL;
        return CONTINUITY_INPUT_EI_OK;
    default:
        return CONTINUITY_INPUT_EI_INVALID_EVENT;
    }
}

static continuity_input_ei_result sink_capabilities_ready(
    const continuity_input_ei_sink *sink) {
    const enum ei_device_capability required[] = {
        EI_DEVICE_CAP_KEYBOARD, EI_DEVICE_CAP_POINTER, EI_DEVICE_CAP_BUTTON
    };
    for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
        int index = device_for_capability(sink, required[i]);
        if (index == -2) return CONTINUITY_INPUT_EI_AMBIGUOUS_DEVICE;
        if (index < 0) return CONTINUITY_INPUT_EI_NOT_READY;
    }
    return CONTINUITY_INPUT_EI_OK;
}

static continuity_input_ei_result validate_transition(
    const continuity_input_ei_sink *sink, const continuity_input_ei_event *event,
    enum ei_device_capability capability) {
    int index = device_for_capability(sink, capability);
    if (index == -2) return CONTINUITY_INPUT_EI_AMBIGUOUS_DEVICE;
    if (index < 0) return CONTINUITY_INPUT_EI_NO_DEVICE;
    const struct continuity_input_ei_device *entry = &sink->devices[index];
    if (event->type == CONTINUITY_INPUT_EI_KEY) {
        if (entry->keys[event->data.key.code] == event->data.key.pressed)
            return CONTINUITY_INPUT_EI_INVALID_STATE;
    } else if (event->type == CONTINUITY_INPUT_EI_BUTTON) {
        if (entry->buttons[event->data.button.code] == event->data.button.pressed)
            return CONTINUITY_INPUT_EI_INVALID_STATE;
    }
    return CONTINUITY_INPUT_EI_OK;
}

static continuity_input_ei_result apply_event(continuity_input_ei_sink *sink,
                                               const continuity_input_ei_event *event,
                                               enum ei_device_capability capability) {
    int index = device_for_capability(sink, capability);
    if (index == -2) return CONTINUITY_INPUT_EI_AMBIGUOUS_DEVICE;
    if (index < 0) return CONTINUITY_INPUT_EI_NO_DEVICE;
    struct continuity_input_ei_device *entry = &sink->devices[index];
    struct ei_device *device = ei_device_ref(entry->device);
    if (!entry->emulating) {
        if (entry->emulation_sequence == UINT32_MAX) {
            ei_device_unref(device);
            return CONTINUITY_INPUT_EI_FAILURE;
        }
        entry->emulation_sequence++;
        ei_device_start_emulating(device, entry->emulation_sequence);
        entry->emulating = true;
    }
    switch (event->type) {
    case CONTINUITY_INPUT_EI_POINTER_MOTION:
        ei_device_pointer_motion(device, event->data.motion.dx, event->data.motion.dy);
        break;
    case CONTINUITY_INPUT_EI_KEY: {
        uint32_t code = event->data.key.code;
        if (entry->keys[code] == event->data.key.pressed) {
            ei_device_unref(device);
            return CONTINUITY_INPUT_EI_INVALID_STATE;
        }
        ei_device_keyboard_key(device, code, event->data.key.pressed);
        entry->keys[code] = event->data.key.pressed;
        break;
    }
    case CONTINUITY_INPUT_EI_BUTTON: {
        uint32_t code = event->data.button.code;
        if (entry->buttons[code] == event->data.button.pressed) {
            ei_device_unref(device);
            return CONTINUITY_INPUT_EI_INVALID_STATE;
        }
        ei_device_button_button(device, code, event->data.button.pressed);
        entry->buttons[code] = event->data.button.pressed;
        break;
    }
    case CONTINUITY_INPUT_EI_SCROLL_DELTA:
        ei_device_scroll_delta(device, event->data.scroll.dx, event->data.scroll.dy);
        break;
    case CONTINUITY_INPUT_EI_SCROLL_DISCRETE:
        ei_device_scroll_discrete(device, event->data.discrete.dx, event->data.discrete.dy);
        break;
    case CONTINUITY_INPUT_EI_SCROLL_STOP:
        ei_device_scroll_stop(device, event->data.scroll_control.x,
                              event->data.scroll_control.y);
        break;
    case CONTINUITY_INPUT_EI_SCROLL_CANCEL:
        ei_device_scroll_cancel(device, event->data.scroll_control.x,
                                event->data.scroll_control.y);
        break;
    default:
        ei_device_unref(device);
        return CONTINUITY_INPUT_EI_INVALID_EVENT;
    }
    ei_device_frame(device, ei_now(sink->context));
    ei_dispatch(sink->context);
    int current = device_index(sink, device);
    bool still_ready = current >= 0 && sink->devices[current].resumed &&
                       sink->devices[current].emulating;
    ei_device_unref(device);
    if (sink->failed || !sink->connected || !still_ready)
        return CONTINUITY_INPUT_EI_FAILURE;
    return CONTINUITY_INPUT_EI_OK;
}

continuity_input_ei_result continuity_input_ei_sink_apply(
    continuity_input_ei_sink *sink, continuity_input_lease *lease,
    const char *peer_id,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE],
    uint64_t sequence, uint64_t now_ms,
    const continuity_input_ei_event *event,
    continuity_input_lease_result *policy_result) {
    if (policy_result) *policy_result = CONTINUITY_INPUT_RESULT_ARGUMENT;
    if (!sink || !lease || !peer_id || !session_id || !event || !policy_result)
        return CONTINUITY_INPUT_EI_ARGUMENT;
    *policy_result = CONTINUITY_INPUT_RESULT_OK;
    if (sink->failed || !sink->connected) return CONTINUITY_INPUT_EI_NOT_CONNECTED;

    enum ei_device_capability capability;
    continuity_input_ei_result result = validate_event(event, &capability);
    if (result != CONTINUITY_INPUT_EI_OK) return result;
    int device = device_for_capability(sink, capability);
    if (device == -2) return CONTINUITY_INPUT_EI_AMBIGUOUS_DEVICE;
    if (device < 0) return CONTINUITY_INPUT_EI_NOT_READY;
    result = sink_capabilities_ready(sink);
    if (result != CONTINUITY_INPUT_EI_OK) return result;
    result = validate_transition(sink, event, capability);
    if (result != CONTINUITY_INPUT_EI_OK) return result;

    continuity_input_lease_effect effect = {0};
    continuity_input_lease_result policy = continuity_input_lease_accept_frame(
        lease, peer_id, session_id, sequence, now_ms, &effect);
    *policy_result = policy;
    if (effect.clear_input) sink_neutralize(sink);
    if (policy != CONTINUITY_INPUT_RESULT_OK) return CONTINUITY_INPUT_EI_POLICY_REFUSED;

    result = apply_event(sink, event, capability);
    if (result != CONTINUITY_INPUT_EI_OK) {
        (void)continuity_input_lease_revoke_local(lease, &effect);
        sink_neutralize(sink);
        return result;
    }
    return CONTINUITY_INPUT_EI_OK;
}

continuity_input_lease_result continuity_input_ei_sink_tick(
    continuity_input_ei_sink *sink, continuity_input_lease *lease,
    uint64_t now_ms) {
    if (!sink || !lease) return CONTINUITY_INPUT_RESULT_ARGUMENT;
    continuity_input_lease_effect effect = {0};
    continuity_input_lease_result result = continuity_input_lease_tick(lease, now_ms, &effect);
    if (effect.clear_input) sink_neutralize(sink);
    return result;
}

continuity_input_lease_result continuity_input_ei_sink_stop_peer(
    continuity_input_ei_sink *sink, continuity_input_lease *lease,
    const char *peer_id,
    const uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE]) {
    if (!sink || !lease) return CONTINUITY_INPUT_RESULT_ARGUMENT;
    continuity_input_lease_effect effect = {0};
    continuity_input_lease_result result = continuity_input_lease_stop_peer(
        lease, peer_id, session_id, &effect);
    if (effect.clear_input) sink_neutralize(sink);
    return result;
}

continuity_input_lease_result continuity_input_ei_sink_revoke_local(
    continuity_input_ei_sink *sink, continuity_input_lease *lease) {
    if (!sink || !lease) return CONTINUITY_INPUT_RESULT_ARGUMENT;
    continuity_input_lease_effect effect = {0};
    continuity_input_lease_result result = continuity_input_lease_revoke_local(lease, &effect);
    if (effect.clear_input) sink_neutralize(sink);
    return result;
}
