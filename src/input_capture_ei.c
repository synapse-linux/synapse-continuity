// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "input_capture_ei.h"

#include <libei.h>
#include <linux/input-event-codes.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define INPUT_CAPTURE_DEVICE_MAX 16U
#define INPUT_CAPTURE_QUEUE_CAPACITY 512U
#define INPUT_CAPTURE_EVENT_LIMIT 4096.0
#define INPUT_CAPTURE_REQUIRED (EI_DEVICE_CAP_KEYBOARD | EI_DEVICE_CAP_POINTER | EI_DEVICE_CAP_BUTTON)

struct input_capture_device {
    struct ei_device *device;
    uint32_t id;
    uint32_t sequence;
    uint32_t capabilities;
    bool resumed;
    bool active;
    bool keys[KEY_MAX + 1U];
    bool buttons[KEY_MAX + 1U];
};

struct continuity_input_ei_capture {
    struct ei *context;
    struct input_capture_device devices[INPUT_CAPTURE_DEVICE_MAX];
    size_t device_count;
    size_t seat_count;
    uint32_t next_device_id;
    continuity_input_capture_event events[INPUT_CAPTURE_QUEUE_CAPACITY];
    size_t event_head;
    size_t event_count;
    bool connected;
    bool failed;
};

static uint32_t device_capabilities(struct ei_device *device) {
    uint32_t capabilities = 0;
    if (ei_device_has_capability(device, EI_DEVICE_CAP_KEYBOARD))
        capabilities |= EI_DEVICE_CAP_KEYBOARD;
    if (ei_device_has_capability(device, EI_DEVICE_CAP_POINTER))
        capabilities |= EI_DEVICE_CAP_POINTER;
    if (ei_device_has_capability(device, EI_DEVICE_CAP_BUTTON))
        capabilities |= EI_DEVICE_CAP_BUTTON;
    if (ei_device_has_capability(device, EI_DEVICE_CAP_SCROLL))
        capabilities |= EI_DEVICE_CAP_SCROLL;
    return capabilities;
}

static void device_clear(struct input_capture_device *device) {
    if (!device) return;
    if (device->device) ei_device_unref(device->device);
    memset(device, 0, sizeof(*device));
}

static int device_index(const continuity_input_ei_capture *capture,
                        struct ei_device *device) {
    if (!capture || !device) return -1;
    for (size_t i = 0; i < capture->device_count; i++)
        if (capture->devices[i].device == device) return (int)i;
    return -1;
}

static bool queue_push(continuity_input_ei_capture *capture,
                       const continuity_input_capture_event *event) {
    if (!capture || !event || capture->event_count >= INPUT_CAPTURE_QUEUE_CAPACITY) {
        if (capture) {
            capture->failed = true;
            capture->event_head = 0;
            capture->event_count = 0;
        }
        return false;
    }
    size_t tail = (capture->event_head + capture->event_count) %
                  INPUT_CAPTURE_QUEUE_CAPACITY;
    capture->events[tail] = *event;
    capture->event_count++;
    return true;
}

static bool queue_lifecycle(continuity_input_ei_capture *capture,
                            const struct input_capture_device *device,
                            continuity_input_capture_event_type type,
                            uint64_t time_us) {
    continuity_input_capture_event event;
    memset(&event, 0, sizeof(event));
    event.type = type;
    event.device_id = device->id;
    event.sequence = device->sequence;
    event.capabilities = device->capabilities;
    event.time_us = time_us;
    return queue_push(capture, &event);
}

static bool capture_has_capability(const continuity_input_ei_capture *capture,
                                   uint32_t capability) {
    if (!capture || !capture->connected || capture->failed) return false;
    for (size_t i = 0; i < capture->device_count; i++) {
        const struct input_capture_device *device = &capture->devices[i];
        if (device->resumed && (device->capabilities & capability) == capability)
            return true;
    }
    return false;
}

static void handle_device_input(continuity_input_ei_capture *capture,
                                struct input_capture_device *device,
                                struct ei_event *source) {
    continuity_input_capture_event queued;
    memset(&queued, 0, sizeof(queued));
    queued.type = CONTINUITY_INPUT_CAPTURE_INPUT;
    queued.device_id = device->id;
    queued.sequence = device->sequence;
    queued.capabilities = device->capabilities;
    queued.time_us = ei_event_get_time(source);
    enum ei_event_type type = ei_event_get_type(source);

    switch (type) {
    case EI_EVENT_POINTER_MOTION:
        queued.input.type = CONTINUITY_INPUT_EI_POINTER_MOTION;
        queued.input.data.motion.dx = ei_event_pointer_get_dx(source);
        queued.input.data.motion.dy = ei_event_pointer_get_dy(source);
        if (!(device->capabilities & EI_DEVICE_CAP_POINTER) ||
            !isfinite(queued.input.data.motion.dx) || !isfinite(queued.input.data.motion.dy) ||
            fabs(queued.input.data.motion.dx) > INPUT_CAPTURE_EVENT_LIMIT ||
            fabs(queued.input.data.motion.dy) > INPUT_CAPTURE_EVENT_LIMIT ||
            (queued.input.data.motion.dx == 0.0 && queued.input.data.motion.dy == 0.0)) {
            capture->failed = true;
            return;
        }
        break;
    case EI_EVENT_KEYBOARD_KEY: {
        uint32_t code = ei_event_keyboard_get_key(source);
        bool pressed = ei_event_keyboard_get_key_is_press(source);
        if (code == KEY_RESERVED || code > KEY_MAX ||
            device->keys[code] == pressed ||
            !(device->capabilities & EI_DEVICE_CAP_KEYBOARD)) {
            capture->failed = true;
            return;
        }
        queued.input.type = CONTINUITY_INPUT_EI_KEY;
        queued.input.data.key.code = code;
        queued.input.data.key.pressed = pressed;
        device->keys[code] = pressed;
        break;
    }
    case EI_EVENT_BUTTON_BUTTON: {
        uint32_t code = ei_event_button_get_button(source);
        bool pressed = ei_event_button_get_is_press(source);
        if (code < BTN_MISC || code > KEY_MAX ||
            device->buttons[code] == pressed ||
            !(device->capabilities & EI_DEVICE_CAP_BUTTON)) {
            capture->failed = true;
            return;
        }
        queued.input.type = CONTINUITY_INPUT_EI_BUTTON;
        queued.input.data.button.code = code;
        queued.input.data.button.pressed = pressed;
        device->buttons[code] = pressed;
        break;
    }
    case EI_EVENT_SCROLL_DELTA:
        queued.input.type = CONTINUITY_INPUT_EI_SCROLL_DELTA;
        queued.input.data.scroll.dx = ei_event_scroll_get_dx(source);
        queued.input.data.scroll.dy = ei_event_scroll_get_dy(source);
        if (!isfinite(queued.input.data.scroll.dx) || !isfinite(queued.input.data.scroll.dy) ||
            fabs(queued.input.data.scroll.dx) > INPUT_CAPTURE_EVENT_LIMIT ||
            fabs(queued.input.data.scroll.dy) > INPUT_CAPTURE_EVENT_LIMIT ||
            (queued.input.data.scroll.dx == 0.0 && queued.input.data.scroll.dy == 0.0) ||
            !(device->capabilities & EI_DEVICE_CAP_SCROLL)) {
            capture->failed = true;
            return;
        }
        break;
    case EI_EVENT_SCROLL_DISCRETE:
        queued.input.type = CONTINUITY_INPUT_EI_SCROLL_DISCRETE;
        queued.input.data.discrete.dx = ei_event_scroll_get_discrete_dx(source);
        queued.input.data.discrete.dy = ei_event_scroll_get_discrete_dy(source);
        if (queued.input.data.discrete.dx < -4096 || queued.input.data.discrete.dx > 4096 ||
            queued.input.data.discrete.dy < -4096 || queued.input.data.discrete.dy > 4096 ||
            (queued.input.data.discrete.dx == 0 && queued.input.data.discrete.dy == 0) ||
            !(device->capabilities & EI_DEVICE_CAP_SCROLL)) {
            capture->failed = true;
            return;
        }
        break;
    case EI_EVENT_SCROLL_STOP:
        queued.input.type = CONTINUITY_INPUT_EI_SCROLL_STOP;
        queued.input.data.scroll_control.x = ei_event_scroll_get_stop_x(source);
        queued.input.data.scroll_control.y = ei_event_scroll_get_stop_y(source);
        if ((!queued.input.data.scroll_control.x && !queued.input.data.scroll_control.y) ||
            !(device->capabilities & EI_DEVICE_CAP_SCROLL)) {
            capture->failed = true;
            return;
        }
        break;
    case EI_EVENT_SCROLL_CANCEL:
        queued.input.type = CONTINUITY_INPUT_EI_SCROLL_CANCEL;
        queued.input.data.scroll_control.x = ei_event_scroll_get_stop_x(source);
        queued.input.data.scroll_control.y = ei_event_scroll_get_stop_y(source);
        if ((!queued.input.data.scroll_control.x && !queued.input.data.scroll_control.y) ||
            !(device->capabilities & EI_DEVICE_CAP_SCROLL)) {
            capture->failed = true;
            return;
        }
        break;
    default:
        capture->failed = true;
        return;
    }
    (void)queue_push(capture, &queued);
}

static void handle_event(continuity_input_ei_capture *capture,
                         struct ei_event *event) {
    enum ei_event_type type = ei_event_get_type(event);
    struct ei_device *source = ei_event_get_device(event);
    switch (type) {
    case EI_EVENT_CONNECT:
        capture->connected = true;
        break;
    case EI_EVENT_DISCONNECT:
        capture->connected = false;
        for (size_t i = 0; i < capture->device_count; i++) {
            struct input_capture_device *device = &capture->devices[i];
            if (device->active)
                (void)queue_lifecycle(capture, device, CONTINUITY_INPUT_CAPTURE_STOPPED,
                                      ei_now(capture->context));
            device->active = false;
        }
        capture->failed = true;
        break;
    case EI_EVENT_SEAT_ADDED:
        if (!ei_event_get_seat(event)) {
            capture->failed = true;
            break;
        }
        capture->seat_count++;
        if (capture->seat_count > 1U) {
            capture->failed = true;
            break;
        }
        ei_seat_bind_capabilities(ei_event_get_seat(event),
                                  EI_DEVICE_CAP_KEYBOARD,
                                  EI_DEVICE_CAP_POINTER,
                                  EI_DEVICE_CAP_BUTTON,
                                  EI_DEVICE_CAP_SCROLL,
                                  NULL);
        break;
    case EI_EVENT_SEAT_REMOVED:
        if (capture->seat_count > 0U) capture->seat_count--;
        break;
    case EI_EVENT_DEVICE_ADDED: {
        if (!source) {
            capture->failed = true;
            break;
        }
        if (capture->device_count >= INPUT_CAPTURE_DEVICE_MAX ||
            capture->next_device_id == 0U) {
            capture->failed = true;
            break;
        }
        uint32_t capabilities = device_capabilities(source);
        if ((capabilities & INPUT_CAPTURE_REQUIRED) == 0U) {
            ei_device_close(source);
            break;
        }
        struct input_capture_device *device = &capture->devices[capture->device_count++];
        memset(device, 0, sizeof(*device));
        device->device = ei_device_ref(source);
        device->id = capture->next_device_id++;
        device->capabilities = capabilities;
        break;
    }
    case EI_EVENT_DEVICE_REMOVED: {
        int index = device_index(capture, source);
        if (index < 0) break;
        struct input_capture_device *device = &capture->devices[index];
        if (device->active)
            (void)queue_lifecycle(capture, device, CONTINUITY_INPUT_CAPTURE_STOPPED,
                                  ei_now(capture->context));
        device_clear(device);
        size_t last = capture->device_count - 1U;
        if ((size_t)index != last) {
            capture->devices[index] = capture->devices[last];
            memset(&capture->devices[last], 0, sizeof(capture->devices[last]));
        }
        capture->device_count--;
        break;
    }
    case EI_EVENT_DEVICE_PAUSED: {
        int index = device_index(capture, source);
        if (index < 0) break;
        struct input_capture_device *device = &capture->devices[index];
        if (device->active)
            (void)queue_lifecycle(capture, device, CONTINUITY_INPUT_CAPTURE_STOPPED,
                                  ei_now(capture->context));
        device->active = false;
        device->resumed = false;
        memset(device->keys, 0, sizeof(device->keys));
        memset(device->buttons, 0, sizeof(device->buttons));
        break;
    }
    case EI_EVENT_DEVICE_RESUMED: {
        int index = device_index(capture, source);
        if (index < 0) {
            capture->failed = true;
            break;
        }
        struct input_capture_device *device = &capture->devices[index];
        device->resumed = true;
        device->active = false;
        memset(device->keys, 0, sizeof(device->keys));
        memset(device->buttons, 0, sizeof(device->buttons));
        break;
    }
    case EI_EVENT_DEVICE_START_EMULATING: {
        int index = device_index(capture, source);
        if (index < 0 || !capture->devices[index].resumed ||
            capture->devices[index].active) {
            capture->failed = true;
            break;
        }
        struct input_capture_device *device = &capture->devices[index];
        device->sequence = ei_event_emulating_get_sequence(event);
        device->active = true;
        memset(device->keys, 0, sizeof(device->keys));
        memset(device->buttons, 0, sizeof(device->buttons));
        (void)queue_lifecycle(capture, device, CONTINUITY_INPUT_CAPTURE_STARTED,
                              ei_now(capture->context));
        break;
    }
    case EI_EVENT_DEVICE_STOP_EMULATING: {
        int index = device_index(capture, source);
        if (index < 0 || !capture->devices[index].active) {
            capture->failed = true;
            break;
        }
        struct input_capture_device *device = &capture->devices[index];
        (void)queue_lifecycle(capture, device, CONTINUITY_INPUT_CAPTURE_STOPPED,
                              ei_now(capture->context));
        device->active = false;
        memset(device->keys, 0, sizeof(device->keys));
        memset(device->buttons, 0, sizeof(device->buttons));
        break;
    }
    case EI_EVENT_POINTER_MOTION:
    case EI_EVENT_KEYBOARD_KEY:
    case EI_EVENT_BUTTON_BUTTON:
    case EI_EVENT_SCROLL_DELTA:
    case EI_EVENT_SCROLL_DISCRETE:
    case EI_EVENT_SCROLL_STOP:
    case EI_EVENT_SCROLL_CANCEL: {
        int index = device_index(capture, source);
        if (index < 0 || !capture->devices[index].active) {
            capture->failed = true;
            break;
        }
        handle_device_input(capture, &capture->devices[index], event);
        break;
    }
    case EI_EVENT_FRAME:
    case EI_EVENT_KEYBOARD_MODIFIERS:
#ifdef SYNAPSE_HAVE_LIBEI_PONG_SYNC
    case EI_EVENT_PONG:
    case EI_EVENT_SYNC:
#endif
        break;
    default:
        /* Touch, absolute pointer, text input and unknown future event types
         * are outside this versioned keyboard/relative-pointer contract. */
        capture->failed = true;
        break;
    }
}

continuity_input_ei_capture *continuity_input_ei_capture_new(
    int portal_fd, continuity_input_capture_result *result) {
    if (result) *result = CONTINUITY_INPUT_CAPTURE_ARGUMENT;
    if (portal_fd < 0) return NULL;
    continuity_input_ei_capture *capture = calloc(1, sizeof(*capture));
    if (!capture) {
        close(portal_fd);
        if (result) *result = CONTINUITY_INPUT_CAPTURE_FAILURE;
        return NULL;
    }
    capture->next_device_id = 1U;
    capture->context = ei_new_receiver(NULL);
    if (!capture->context) {
        close(portal_fd);
        free(capture);
        if (result) *result = CONTINUITY_INPUT_CAPTURE_FAILURE;
        return NULL;
    }
    ei_configure_name(capture->context, "Synapse Continuity");
    if (ei_setup_backend_fd(capture->context, portal_fd) < 0) {
        ei_unref(capture->context);
        free(capture);
        if (result) *result = CONTINUITY_INPUT_CAPTURE_FAILURE;
        return NULL;
    }
    if (result) *result = CONTINUITY_INPUT_CAPTURE_OK;
    return capture;
}

void continuity_input_ei_capture_free(continuity_input_ei_capture *capture) {
    if (!capture) return;
    for (size_t i = 0; i < capture->device_count; i++)
        device_clear(&capture->devices[i]);
    if (capture->context) ei_unref(capture->context);
    free(capture);
}

int continuity_input_ei_capture_fd(const continuity_input_ei_capture *capture) {
    if (!capture || !capture->context || capture->failed) return -1;
    return ei_get_fd(capture->context);
}

bool continuity_input_ei_capture_connected(const continuity_input_ei_capture *capture) {
    return capture && capture->connected && !capture->failed;
}

bool continuity_input_ei_capture_ready(const continuity_input_ei_capture *capture) {
    return capture_has_capability(capture, EI_DEVICE_CAP_KEYBOARD) &&
           capture_has_capability(capture, EI_DEVICE_CAP_POINTER) &&
           capture_has_capability(capture, EI_DEVICE_CAP_BUTTON);
}

bool continuity_input_ei_capture_active(const continuity_input_ei_capture *capture) {
    if (!capture || capture->failed || !capture->connected) return false;
    for (size_t i = 0; i < capture->device_count; i++)
        if (capture->devices[i].active) return true;
    return false;
}

bool continuity_input_ei_capture_active_sequence_matches(
    const continuity_input_ei_capture *capture, uint32_t sequence) {
    if (!capture || capture->failed || !capture->connected) return false;
    bool active = false;
    for (size_t i = 0; i < capture->device_count; i++) {
        if (!capture->devices[i].active) continue;
        if (capture->devices[i].sequence != sequence) return false;
        active = true;
    }
    return active;
}

continuity_input_capture_result continuity_input_ei_capture_dispatch(
    continuity_input_ei_capture *capture) {
    if (!capture || !capture->context) return CONTINUITY_INPUT_CAPTURE_ARGUMENT;
    if (capture->failed) return CONTINUITY_INPUT_CAPTURE_FAILURE;
    ei_dispatch(capture->context);
    for (;;) {
        struct ei_event *event = ei_get_event(capture->context);
        if (!event) break;
        handle_event(capture, event);
        ei_event_unref(event);
        if (capture->failed) break;
    }
    if (capture->failed) return CONTINUITY_INPUT_CAPTURE_FAILURE;
    if (!capture->connected) return CONTINUITY_INPUT_CAPTURE_NOT_CONNECTED;
    if (!continuity_input_ei_capture_ready(capture))
        return CONTINUITY_INPUT_CAPTURE_NOT_READY;
    return CONTINUITY_INPUT_CAPTURE_OK;
}

bool continuity_input_ei_capture_pop(
    continuity_input_ei_capture *capture,
    continuity_input_capture_event *event) {
    if (!capture || !event || capture->event_count == 0U) return false;
    *event = capture->events[capture->event_head];
    memset(&capture->events[capture->event_head], 0,
           sizeof(capture->events[capture->event_head]));
    capture->event_head = (capture->event_head + 1U) % INPUT_CAPTURE_QUEUE_CAPACITY;
    capture->event_count--;
    return true;
}
