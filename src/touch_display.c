// SPDX-License-Identifier: MIT
// TD0: Cross-platform touch auxiliary display state and input/power policy core.
// Enforces independent per-display power management, touch-only default input,
// explicit time-bounded opt-in leases for pointer/keyboard, and atomic 0600 storage.

#define _GNU_SOURCE

#include "touch_display.h"
#include "continuity_internal.h"

#include <synapse/core.h>

#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TD_SCHEMA "synapse.continuity.touch-display/v1"
#define TD_FILE "touch-display.json"
#define MAX_TD_BYTES 65536U

static bool copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || !src || cap == 0U) return false;
    size_t len = strnlen(src, cap);
    if (len >= cap) return false;
    memcpy(dst, src, len + 1U);
    return true;
}

static bool valid_id(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, TOUCH_DISPLAY_ID_LEN);
    if (len == 0U || len >= TOUCH_DISPLAY_ID_LEN) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == ':';
        if (!ok) return false;
    }
    return true;
}

static bool valid_label(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, TOUCH_DISPLAY_LABEL_LEN);
    if (len >= TOUCH_DISPLAY_LABEL_LEN) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20U || c == 0x7FU) return false;
    }
    return true;
}

void continuity_touch_display_init(continuity_touch_display *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->power_state = TOUCH_POWER_ACTIVE;
    out->brightness = 80U;
    out->idle_dim_sec = 120U;
    out->idle_sleep_sec = 300U;
    out->wake_on_touch = true;
    out->touch_enabled = true;
    out->pointer_enabled = false;
    out->keyboard_enabled = false;
    out->lease_expires_at = 0U;
}

const char *continuity_touch_power_name(touch_display_power_state state) {
    switch (state) {
    case TOUCH_POWER_ACTIVE: return "active";
    case TOUCH_POWER_DIMMED: return "dimmed";
    case TOUCH_POWER_BLANK:  return "blank";
    case TOUCH_POWER_SLEEP:  return "sleep";
    default:                 return "sleep";
    }
}

bool continuity_touch_power_parse(const char *name, touch_display_power_state *out) {
    if (!name || !out) return false;
    if (strcmp(name, "active") == 0) { *out = TOUCH_POWER_ACTIVE; return true; }
    if (strcmp(name, "dimmed") == 0) { *out = TOUCH_POWER_DIMMED; return true; }
    if (strcmp(name, "blank") == 0)  { *out = TOUCH_POWER_BLANK;  return true; }
    if (strcmp(name, "sleep") == 0)  { *out = TOUCH_POWER_SLEEP;  return true; }
    return false;
}

static void expire_lease_if_needed(continuity_touch_display *cfg, uint64_t now_epoch) {
    if ((cfg->pointer_enabled || cfg->keyboard_enabled) &&
        (cfg->lease_expires_at == 0U || now_epoch >= cfg->lease_expires_at)) {
        cfg->pointer_enabled = false;
        cfg->keyboard_enabled = false;
        cfg->lease_expires_at = 0U;
    }
}

static int ensure_dir_0700(const char *dir) {
    char tmp[SYNAPSE_PATH_MAX];
    if (!copy_str(tmp, sizeof(tmp), dir)) return -1;
    size_t len = strlen(tmp);
    while (len > 1U && tmp[len - 1U] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;
    (void)chmod(tmp, 0700);
    return 0;
}

int continuity_touch_display_load(const char *state_dir, continuity_touch_display *out) {
    if (!state_dir || !out) return -1;
    continuity_touch_display_init(out);

    char path[SYNAPSE_PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s", state_dir, TD_FILE);
    if (n <= 0 || (size_t)n >= sizeof(path)) return -1;

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ENOENT) return 0;
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uint64_t)st.st_size > MAX_TD_BYTES) {
        close(fd);
        return -1;
    }
    size_t sz = (size_t)st.st_size;
    char *raw = malloc(sz + 1U);
    if (!raw) {
        close(fd);
        return -1;
    }
    size_t got = 0U;
    while (got < sz) {
        ssize_t r = read(fd, raw + got, sz - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(raw);
            close(fd);
            return -1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    raw[got] = '\0';

    struct json_tokener *tok = json_tokener_new();
    json_object *doc = tok ? json_tokener_parse_ex(tok, raw, (int)got) : NULL;
    enum json_tokener_error jerr = tok ? json_tokener_get_error(tok) : json_tokener_error_parse_null;
    if (tok) json_tokener_free(tok);
    free(raw);

    if (!doc || jerr != json_tokener_success || !json_object_is_type(doc, json_type_object)) {
        if (doc) json_object_put(doc);
        return -1;
    }

    json_object *schema = NULL, *conf = NULL, *disp = NULL, *pwr = NULL, *inp = NULL;
    if (!json_object_object_get_ex(doc, "schema", &schema) ||
        !json_object_is_type(schema, json_type_string) ||
        strcmp(json_object_get_string(schema), TD_SCHEMA) != 0 ||
        !json_object_object_get_ex(doc, "configured", &conf) ||
        !json_object_is_type(conf, json_type_boolean) ||
        !json_object_object_get_ex(doc, "display", &disp) ||
        !json_object_is_type(disp, json_type_object) ||
        !json_object_object_get_ex(doc, "power", &pwr) ||
        !json_object_is_type(pwr, json_type_object) ||
        !json_object_object_get_ex(doc, "inputPolicy", &inp) ||
        !json_object_is_type(inp, json_type_object)) {
        json_object_put(doc);
        return -1;
    }

    out->configured = json_object_get_boolean(conf) != 0;

    json_object *o = NULL;
    if (json_object_object_get_ex(disp, "id", &o) && json_object_is_type(o, json_type_string))
        copy_str(out->id, sizeof(out->id), json_object_get_string(o));
    if (json_object_object_get_ex(disp, "label", &o) && json_object_is_type(o, json_type_string))
        copy_str(out->label, sizeof(out->label), json_object_get_string(o));
    if (json_object_object_get_ex(disp, "touchDeviceId", &o) && json_object_is_type(o, json_type_string))
        copy_str(out->touch_device_id, sizeof(out->touch_device_id), json_object_get_string(o));
    if (json_object_object_get_ex(disp, "width", &o) && json_object_is_type(o, json_type_int))
        out->width = (unsigned)json_object_get_int(o);
    if (json_object_object_get_ex(disp, "height", &o) && json_object_is_type(o, json_type_int))
        out->height = (unsigned)json_object_get_int(o);
    if (json_object_object_get_ex(disp, "refreshHz", &o) && json_object_is_type(o, json_type_int))
        out->refresh_hz = (unsigned)json_object_get_int(o);

    if (json_object_object_get_ex(pwr, "state", &o) && json_object_is_type(o, json_type_string)) {
        if (!continuity_touch_power_parse(json_object_get_string(o), &out->power_state)) {
            json_object_put(doc);
            return -1;
        }
    }
    if (json_object_object_get_ex(pwr, "brightness", &o) && json_object_is_type(o, json_type_int)) {
        int b = json_object_get_int(o);
        if (b >= 0 && b <= 100) out->brightness = (unsigned)b;
    }
    if (json_object_object_get_ex(pwr, "idleDimSec", &o) && json_object_is_type(o, json_type_int))
        out->idle_dim_sec = (unsigned)json_object_get_int(o);
    if (json_object_object_get_ex(pwr, "idleSleepSec", &o) && json_object_is_type(o, json_type_int))
        out->idle_sleep_sec = (unsigned)json_object_get_int(o);
    if (json_object_object_get_ex(pwr, "wakeOnTouch", &o) && json_object_is_type(o, json_type_boolean))
        out->wake_on_touch = json_object_get_boolean(o) != 0;

    if (json_object_object_get_ex(inp, "touchEnabled", &o) && json_object_is_type(o, json_type_boolean))
        out->touch_enabled = json_object_get_boolean(o) != 0;
    if (json_object_object_get_ex(inp, "pointerEnabled", &o) && json_object_is_type(o, json_type_boolean))
        out->pointer_enabled = json_object_get_boolean(o) != 0;
    if (json_object_object_get_ex(inp, "keyboardEnabled", &o) && json_object_is_type(o, json_type_boolean))
        out->keyboard_enabled = json_object_get_boolean(o) != 0;
    if (json_object_object_get_ex(inp, "leaseExpiresAt", &o) && json_object_is_type(o, json_type_int))
        out->lease_expires_at = (uint64_t)json_object_get_int64(o);

    json_object_put(doc);
    expire_lease_if_needed(out, (uint64_t)time(NULL));
    return 0;
}

static json_object *build_json(const continuity_touch_display *cfg) {
    json_object *root = json_object_new_object();
    json_object_object_add(root, "schema", json_object_new_string(TD_SCHEMA));
    json_object_object_add(root, "configured", json_object_new_boolean(cfg->configured));

    json_object *disp = json_object_new_object();
    json_object_object_add(disp, "id", json_object_new_string(cfg->id));
    json_object_object_add(disp, "label", json_object_new_string(cfg->label));
    json_object_object_add(disp, "touchDeviceId", json_object_new_string(cfg->touch_device_id));
    json_object_object_add(disp, "width", json_object_new_int((int)cfg->width));
    json_object_object_add(disp, "height", json_object_new_int((int)cfg->height));
    json_object_object_add(disp, "refreshHz", json_object_new_int((int)cfg->refresh_hz));
    json_object_object_add(root, "display", disp);

    json_object *pwr = json_object_new_object();
    json_object_object_add(pwr, "state", json_object_new_string(continuity_touch_power_name(cfg->power_state)));
    json_object_object_add(pwr, "independentFromPrimary", json_object_new_boolean(true));
    json_object_object_add(pwr, "brightness", json_object_new_int((int)cfg->brightness));
    json_object_object_add(pwr, "idleDimSec", json_object_new_int((int)cfg->idle_dim_sec));
    json_object_object_add(pwr, "idleSleepSec", json_object_new_int((int)cfg->idle_sleep_sec));
    json_object_object_add(pwr, "wakeOnTouch", json_object_new_boolean(cfg->wake_on_touch));
    json_object_object_add(root, "power", pwr);

    json_object *inp = json_object_new_object();
    json_object_object_add(inp, "touchEnabled", json_object_new_boolean(cfg->touch_enabled));
    json_object_object_add(inp, "pointerEnabled", json_object_new_boolean(cfg->pointer_enabled));
    json_object_object_add(inp, "keyboardEnabled", json_object_new_boolean(cfg->keyboard_enabled));
    json_object_object_add(inp, "leaseExpiresAt", json_object_new_int64((int64_t)cfg->lease_expires_at));
    json_object_object_add(root, "inputPolicy", inp);
    return root;
}

int continuity_touch_display_save(const char *state_dir, const continuity_touch_display *cfg) {
    if (!state_dir || !cfg) return -1;
    if (ensure_dir_0700(state_dir) != 0) return -1;

    char path[SYNAPSE_PATH_MAX], tmp_path[SYNAPSE_PATH_MAX];
    int n1 = snprintf(path, sizeof(path), "%s/%s", state_dir, TD_FILE);
    int n2 = snprintf(tmp_path, sizeof(tmp_path), "%s/%s.tmp.%ld", state_dir, TD_FILE, (long)getpid());
    if (n1 <= 0 || (size_t)n1 >= sizeof(path) || n2 <= 0 || (size_t)n2 >= sizeof(tmp_path))
        return -1;

    json_object *doc = build_json(cfg);
    const char *text = json_object_to_json_string_ext(
        doc, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (!text) {
        json_object_put(doc);
        return -1;
    }

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        json_object_put(doc);
        return -1;
    }
    size_t len = strlen(text), written = 0U;
    while (written < len) {
        ssize_t w = write(fd, text + written, len - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_path);
            json_object_put(doc);
            return -1;
        }
        written += (size_t)w;
    }
    json_object_put(doc);
    if (fsync(fd) != 0 || close(fd) != 0 || rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return -1;
    }
    return 0;
}

int continuity_touch_display_register(continuity_touch_display *cfg,
                                      const char *display_id,
                                      const char *label,
                                      const char *touch_device_id,
                                      unsigned width, unsigned height, unsigned refresh_hz) {
    if (!cfg || !valid_id(display_id) || !valid_label(label ? label : "") ||
        !valid_id(touch_device_id) || width == 0U || width > 16384U ||
        height == 0U || height > 16384U || refresh_hz == 0U || refresh_hz > 480U)
        return -1;

    continuity_touch_display_init(cfg);
    cfg->configured = true;
    copy_str(cfg->id, sizeof(cfg->id), display_id);
    copy_str(cfg->label, sizeof(cfg->label), label ? label : "");
    copy_str(cfg->touch_device_id, sizeof(cfg->touch_device_id), touch_device_id);
    cfg->width = width;
    cfg->height = height;
    cfg->refresh_hz = refresh_hz;
    /* Touch-only default is mandatory on registration. */
    cfg->touch_enabled = true;
    cfg->pointer_enabled = false;
    cfg->keyboard_enabled = false;
    cfg->lease_expires_at = 0U;
    return 0;
}

int continuity_touch_display_set_power(continuity_touch_display *cfg,
                                       touch_display_power_state state,
                                       int brightness,
                                       int idle_dim_sec,
                                       int idle_sleep_sec,
                                       int wake_on_touch) {
    if (!cfg || !cfg->configured) return -1;
    if (brightness >= 0) {
        if (brightness > 100) return -1;
        cfg->brightness = (unsigned)brightness;
    }
    if (idle_dim_sec >= 0) {
        if (idle_dim_sec > 86400) return -1;
        cfg->idle_dim_sec = (unsigned)idle_dim_sec;
    }
    if (idle_sleep_sec >= 0) {
        if (idle_sleep_sec > 86400) return -1;
        cfg->idle_sleep_sec = (unsigned)idle_sleep_sec;
    }
    if (wake_on_touch >= 0) cfg->wake_on_touch = (wake_on_touch != 0);

    cfg->power_state = state;
    /* Entering blank or sleep automatically drops pointer/keyboard leases. */
    if (state == TOUCH_POWER_BLANK || state == TOUCH_POWER_SLEEP) {
        cfg->pointer_enabled = false;
        cfg->keyboard_enabled = false;
        cfg->lease_expires_at = 0U;
    }
    return 0;
}

int continuity_touch_display_grant_input(continuity_touch_display *cfg,
                                         bool enable_pointer,
                                         bool enable_keyboard,
                                         unsigned ttl_sec,
                                         uint64_t now_epoch) {
    if (!cfg || !cfg->configured) return -1;
    if (!enable_pointer && !enable_keyboard) return -1;
    if (ttl_sec < TOUCH_DISPLAY_MIN_LEASE_SEC || ttl_sec > TOUCH_DISPLAY_MAX_LEASE_SEC)
        return -1;
    if (cfg->power_state == TOUCH_POWER_BLANK || cfg->power_state == TOUCH_POWER_SLEEP)
        return -1; /* Cannot grant pointer/keyboard to a sleeping display */

    cfg->pointer_enabled = enable_pointer;
    cfg->keyboard_enabled = enable_keyboard;
    cfg->lease_expires_at = now_epoch + (uint64_t)ttl_sec;
    return 0;
}

void continuity_touch_display_revoke_input(continuity_touch_display *cfg) {
    if (!cfg) return;
    cfg->pointer_enabled = false;
    cfg->keyboard_enabled = false;
    cfg->lease_expires_at = 0U;
}

bool continuity_touch_display_touch_wake(continuity_touch_display *cfg) {
    if (!cfg || !cfg->configured || !cfg->wake_on_touch) return false;
    if (cfg->power_state != TOUCH_POWER_ACTIVE) {
        cfg->power_state = TOUCH_POWER_ACTIVE;
        /* Touch wake NEVER enables pointer or keyboard implicitly. */
        return true;
    }
    return false;
}

bool continuity_touch_display_admit_event(continuity_touch_display *cfg,
                                          touch_input_kind kind,
                                          uint64_t now_epoch,
                                          const char **reason_out) {
    if (!cfg || !cfg->configured) {
        if (reason_out) *reason_out = "display-unconfigured";
        return false;
    }
    expire_lease_if_needed(cfg, now_epoch);

    if (kind == TOUCH_INPUT_TOUCH) {
        if (!cfg->touch_enabled) {
            if (reason_out) *reason_out = "touch-disabled";
            return false;
        }
        if (cfg->power_state != TOUCH_POWER_ACTIVE) {
            if (cfg->wake_on_touch) {
                cfg->power_state = TOUCH_POWER_ACTIVE;
                if (reason_out) *reason_out = "woke-on-touch";
                return true;
            }
            if (reason_out) *reason_out = "display-asleep";
            return false;
        }
        if (reason_out) *reason_out = "ok";
        return true;
    }

    if (cfg->power_state == TOUCH_POWER_BLANK || cfg->power_state == TOUCH_POWER_SLEEP) {
        if (reason_out) *reason_out = "display-asleep";
        return false;
    }
    if (kind == TOUCH_INPUT_POINTER) {
        if (!cfg->pointer_enabled) {
            if (reason_out) *reason_out = "pointer-lease-required";
            return false;
        }
        if (reason_out) *reason_out = "ok";
        return true;
    }
    if (kind == TOUCH_INPUT_KEYBOARD) {
        if (!cfg->keyboard_enabled) {
            if (reason_out) *reason_out = "keyboard-lease-required";
            return false;
        }
        if (reason_out) *reason_out = "ok";
        return true;
    }
    if (reason_out) *reason_out = "unknown-input";
    return false;
}

void continuity_touch_display_print(const continuity_touch_display *cfg, bool json_fmt) {
    if (!json_fmt) {
        printf("touch-display: configured=%s\n", cfg->configured ? "true" : "false");
        if (cfg->configured) {
            printf("  display: %s (%s) %ux%u@%uHz touch=%s\n",
                   cfg->id, cfg->label, cfg->width, cfg->height,
                   cfg->refresh_hz, cfg->touch_device_id);
        }
        printf("  power: state=%s brightness=%u%% idle_dim=%us idle_sleep=%us wake_on_touch=%s (independent=true)\n",
               continuity_touch_power_name(cfg->power_state), cfg->brightness,
               cfg->idle_dim_sec, cfg->idle_sleep_sec,
               cfg->wake_on_touch ? "true" : "false");
        printf("  input: touch=%s pointer=%s keyboard=%s lease_expires=%llu\n",
               cfg->touch_enabled ? "true" : "false",
               cfg->pointer_enabled ? "true" : "false",
               cfg->keyboard_enabled ? "true" : "false",
               (unsigned long long)cfg->lease_expires_at);
        return;
    }
    json_object *doc = build_json(cfg);
    const char *text = json_object_to_json_string_ext(
        doc, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (text) printf("%s\n", text);
    json_object_put(doc);
}
