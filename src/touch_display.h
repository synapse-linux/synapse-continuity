// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_TOUCH_DISPLAY_H
#define SYNAPSE_CONTINUITY_TOUCH_DISPLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TOUCH_DISPLAY_ID_LEN 65U
#define TOUCH_DISPLAY_LABEL_LEN 65U
#define TOUCH_DISPLAY_MIN_LEASE_SEC 15U
#define TOUCH_DISPLAY_MAX_LEASE_SEC 3600U

typedef enum {
    TOUCH_POWER_ACTIVE = 0,
    TOUCH_POWER_DIMMED = 1,
    TOUCH_POWER_BLANK = 2,
    TOUCH_POWER_SLEEP = 3
} touch_display_power_state;

typedef enum {
    TOUCH_INPUT_TOUCH = 0,
    TOUCH_INPUT_POINTER = 1,
    TOUCH_INPUT_KEYBOARD = 2
} touch_input_kind;

typedef struct {
    bool configured;
    char id[TOUCH_DISPLAY_ID_LEN];
    char label[TOUCH_DISPLAY_LABEL_LEN];
    char touch_device_id[TOUCH_DISPLAY_ID_LEN];
    unsigned width;
    unsigned height;
    unsigned refresh_hz;

    /* Independent screen & power policy (never coupled to primary host display) */
    touch_display_power_state power_state;
    unsigned brightness;      /* 0..100 */
    unsigned idle_dim_sec;    /* 0 = disabled */
    unsigned idle_sleep_sec;  /* 0 = disabled */
    bool wake_on_touch;

    /* Default touch-only; pointer & keyboard require explicit time-bounded lease */
    bool touch_enabled;
    bool pointer_enabled;
    bool keyboard_enabled;
    uint64_t lease_expires_at; /* UTC epoch seconds; 0 when no opt-in lease active */
} continuity_touch_display;

void continuity_touch_display_init(continuity_touch_display *out);
const char *continuity_touch_power_name(touch_display_power_state state);
bool continuity_touch_power_parse(const char *name, touch_display_power_state *out);

int continuity_touch_display_load(const char *state_dir, continuity_touch_display *out);
int continuity_touch_display_save(const char *state_dir, const continuity_touch_display *cfg);

/* Register/configure a dedicated physical touch auxiliary display (resets input to touch-only). */
int continuity_touch_display_register(continuity_touch_display *cfg,
                                      const char *display_id,
                                      const char *label,
                                      const char *touch_device_id,
                                      unsigned width, unsigned height, unsigned refresh_hz);

/* Independent power/screen control. Entering BLANK or SLEEP automatically revokes
 * opt-in pointer/keyboard leases so unattended surfaces drop back to touch-only. */
int continuity_touch_display_set_power(continuity_touch_display *cfg,
                                       touch_display_power_state state,
                                       int brightness,      /* -1 = keep */
                                       int idle_dim_sec,    /* -1 = keep */
                                       int idle_sleep_sec,  /* -1 = keep */
                                       int wake_on_touch);  /* -1 = keep */

/* Explicitly grant or revoke opt-in mouse/keyboard lease (touch stays enabled). */
int continuity_touch_display_grant_input(continuity_touch_display *cfg,
                                         bool enable_pointer,
                                         bool enable_keyboard,
                                         unsigned ttl_sec,
                                         uint64_t now_epoch);
void continuity_touch_display_revoke_input(continuity_touch_display *cfg);

/* Handle a local touch wake event without granting pointer or keyboard authority. */
bool continuity_touch_display_touch_wake(continuity_touch_display *cfg);

/* Fail-closed event admission gate enforced identically across Linux, Windows, and macOS. */
bool continuity_touch_display_admit_event(continuity_touch_display *cfg,
                                          touch_input_kind kind,
                                          uint64_t now_epoch,
                                          const char **reason_out);

/* Print status as JSON (synapse.continuity.touch-display/v1) or en_US text. */
void continuity_touch_display_print(const continuity_touch_display *cfg, bool json_fmt);

#endif
