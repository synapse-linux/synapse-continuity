// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include <systemd/sd-bus.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MPRIS_NAME "org.mpris.MediaPlayer2.synapse_test"
#define MALFORMED_PLAYER_NAME "org.mpris.MediaPlayer2.synapse_malformed"
#define MISSING_OPTIONAL_PLAYER_NAME "org.mpris.MediaPlayer2.synapse_missing"
#define UNAVAILABLE_PLAYER_NAME "org.mpris.MediaPlayer2.synapse_unavailable"
#define MPRIS_PATH "/org/mpris/MediaPlayer2"
#define ROOT_IFACE "org.mpris.MediaPlayer2"
#define PLAYER_IFACE "org.mpris.MediaPlayer2.Player"

typedef struct {
    sd_bus *bus;
    sd_bus_slot *root_slot;
    sd_bus_slot *player_slot;
    char calls_path[4096];
    uint32_t calls[7];
    bool reject_pause;
    bool allow_next;
    bool allow_control;
    bool release_owner_on_command;
    uint32_t can_pause_reads;
    unsigned pause_delay_ms;
} fixture_state;

static bool destination_is(sd_bus *bus, const char *name) {
    sd_bus_message *call = sd_bus_get_current_message(bus);
    const char *destination = call ? sd_bus_message_get_destination(call) : NULL;
    return destination && strcmp(destination, name) == 0;
}

static int get_desktop_entry(sd_bus *bus, const char *path, const char *interface, const char *property,
                             sd_bus_message *reply, void *userdata, sd_bus_error *ret_error) {
    (void)path;
    (void)interface;
    (void)property;
    (void)userdata;
    (void)ret_error;
    if (destination_is(bus, MISSING_OPTIONAL_PLAYER_NAME)) return -EACCES;
    return sd_bus_message_append(reply, "s", "synapse-test-player");
}

static int get_playback_status(sd_bus *bus, const char *path, const char *interface, const char *property,
                               sd_bus_message *reply, void *userdata, sd_bus_error *ret_error) {
    (void)path;
    (void)interface;
    (void)property;
    (void)userdata;
    (void)ret_error;
    if (destination_is(bus, UNAVAILABLE_PLAYER_NAME)) return -EACCES;
    if (destination_is(bus, MALFORMED_PLAYER_NAME)) return sd_bus_message_append(reply, "b", 1);
    return sd_bus_message_append(reply, "s", "Playing");
}

static void write_call_counts(const fixture_state *state) {
    if (!state || !state->calls_path[0]) return;
    FILE *file = fopen(state->calls_path, "w");
    if (!file) return;
    (void)fprintf(file, "Play=%u\nPause=%u\nStop=%u\nNext=%u\nPrevious=%u\nSeek=%u\nSetPosition=%u\n",
                  state->calls[0], state->calls[1], state->calls[2], state->calls[3],
                  state->calls[4], state->calls[5], state->calls[6]);
    (void)fclose(file);
}

static int append_string_variant(sd_bus_message *reply, const char *key, const char *value) {
    int rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_DICT_ENTRY, "sv");
    if (rc < 0) return rc;
    rc = sd_bus_message_append(reply, "s", key);
    if (rc < 0) return rc;
    rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_VARIANT, "s");
    if (rc < 0) return rc;
    rc = sd_bus_message_append(reply, "s", value);
    if (rc < 0) return rc;
    rc = sd_bus_message_close_container(reply);
    if (rc < 0) return rc;
    return sd_bus_message_close_container(reply);
}

static int append_object_variant(sd_bus_message *reply, const char *key, const char *value) {
    int rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_DICT_ENTRY, "sv");
    if (rc < 0) return rc;
    rc = sd_bus_message_append(reply, "s", key);
    if (rc < 0) return rc;
    rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_VARIANT, "o");
    if (rc < 0) return rc;
    rc = sd_bus_message_append(reply, "o", value);
    if (rc < 0) return rc;
    rc = sd_bus_message_close_container(reply);
    if (rc < 0) return rc;
    return sd_bus_message_close_container(reply);
}

static int append_int64_variant(sd_bus_message *reply, const char *key, int64_t value) {
    int rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_DICT_ENTRY, "sv");
    if (rc < 0) return rc;
    rc = sd_bus_message_append(reply, "s", key);
    if (rc < 0) return rc;
    rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_VARIANT, "x");
    if (rc < 0) return rc;
    rc = sd_bus_message_append(reply, "x", value);
    if (rc < 0) return rc;
    rc = sd_bus_message_close_container(reply);
    if (rc < 0) return rc;
    return sd_bus_message_close_container(reply);
}

static int append_string_array_variant(sd_bus_message *reply, const char *key, const char *const values[], size_t count) {
    int rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_DICT_ENTRY, "sv");
    if (rc < 0) return rc;
    rc = sd_bus_message_append(reply, "s", key);
    if (rc < 0) return rc;
    rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_VARIANT, "as");
    if (rc < 0) return rc;
    rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_ARRAY, "s");
    if (rc < 0) return rc;
    for (size_t i = 0; i < count; i++) {
        rc = sd_bus_message_append(reply, "s", values[i]);
        if (rc < 0) return rc;
    }
    rc = sd_bus_message_close_container(reply);
    if (rc < 0) return rc;
    rc = sd_bus_message_close_container(reply);
    if (rc < 0) return rc;
    return sd_bus_message_close_container(reply);
}

static int get_metadata(sd_bus *bus, const char *path, const char *interface, const char *property,
                        sd_bus_message *reply, void *userdata, sd_bus_error *ret_error) {
    (void)path;
    (void)interface;
    (void)property;
    (void)userdata;
    (void)ret_error;
    if (destination_is(bus, MISSING_OPTIONAL_PLAYER_NAME)) return -EACCES;
    const char *artists[] = {"Fixture Artist", "Second\033[31m Artist", "Artist 03", "Artist 04", "Artist 05",
                             "Artist 06", "Artist 07", "Artist 08", "Artist 09", "Artist 10"};
    char title[601];
    const char *title_prefix = "Fixture \"Track\"";
    const char boundary_character[] = "\xE2\x82\xAC";
    size_t prefix_length = strlen(title_prefix);
    memcpy(title, title_prefix, prefix_length);
    memset(title + prefix_length, 'x', 510U - prefix_length);
    memcpy(title + 510U, boundary_character, sizeof(boundary_character) - 1U);
    memset(title + 510U + sizeof(boundary_character) - 1U, 'x',
           600U - 510U - (sizeof(boundary_character) - 1U));
    title[600] = '\0';
    int rc = sd_bus_message_open_container(reply, SD_BUS_TYPE_ARRAY, "{sv}");
    if (rc < 0) return rc;
    rc = append_string_variant(reply, "xesam:title", title);
    if (rc < 0) return rc;
    rc = append_object_variant(reply, "mpris:trackid", "/org/mpris/MediaPlayer2/TrackList/fixture");
    if (rc < 0) return rc;
    rc = append_int64_variant(reply, "mpris:length", INT64_C(3600000000));
    if (rc < 0) return rc;
    rc = append_string_array_variant(reply, "xesam:artist", artists, sizeof(artists) / sizeof(artists[0]));
    if (rc < 0) return rc;
    return sd_bus_message_close_container(reply);
}

static int get_boolean(sd_bus *bus, const char *path, const char *interface, const char *property,
                       sd_bus_message *reply, void *userdata, sd_bus_error *ret_error) {
    (void)path;
    (void)interface;
    fixture_state *state = userdata;
    (void)ret_error;
    if (destination_is(bus, MISSING_OPTIONAL_PLAYER_NAME)) return -EACCES;
    if (state && state->release_owner_on_command && strcmp(property, "CanPause") == 0 &&
        ++state->can_pause_reads >= 2U) {
        state->release_owner_on_command = false;
        (void)sd_bus_release_name_async(state->bus, NULL, MPRIS_NAME, NULL, NULL);
    }
    bool value = strcmp(property, "CanGoNext") != 0 || (state && state->allow_next);
    if (strcmp(property, "CanControl") == 0 && state && !state->allow_control) value = false;
    return sd_bus_message_append(reply, "b", value);
}

static const sd_bus_vtable root_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("DesktopEntry", "s", get_desktop_entry, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

static int count_method_call(sd_bus_message *message, void *userdata, size_t index) {
    fixture_state *state = userdata;
    if (!state || index >= sizeof(state->calls) / sizeof(state->calls[0])) return -EINVAL;
    state->calls[index]++;
    write_call_counts(state);
    if (index == 1U && state->pause_delay_ms > 0U) {
        struct timespec delay = {
            .tv_sec = (time_t)(state->pause_delay_ms / 1000U),
            .tv_nsec = (long)(state->pause_delay_ms % 1000U) * 1000000L,
        };
        while (nanosleep(&delay, &delay) < 0 && errno == EINTR) {}
    }
    return sd_bus_reply_method_return(message, "");
}

static int method_play(sd_bus_message *message, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    return count_method_call(message, userdata, 0U);
}

static int method_pause(sd_bus_message *message, void *userdata, sd_bus_error *ret_error) {
    fixture_state *state = userdata;
    if (state && state->reject_pause) {
        state->calls[1]++;
        write_call_counts(state);
        return sd_bus_error_set_const(ret_error, "org.freedesktop.DBus.Error.AccessDenied", "fixture refusal");
    }
    (void)ret_error;
    return count_method_call(message, userdata, 1U);
}

static int method_stop(sd_bus_message *message, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    return count_method_call(message, userdata, 2U);
}

static int method_next(sd_bus_message *message, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    return count_method_call(message, userdata, 3U);
}

static int method_previous(sd_bus_message *message, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    return count_method_call(message, userdata, 4U);
}

static int method_seek(sd_bus_message *message, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    return count_method_call(message, userdata, 5U);
}

static int method_set_position(sd_bus_message *message, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    return count_method_call(message, userdata, 6U);
}

static const sd_bus_vtable player_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("PlaybackStatus", "s", get_playback_status, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Metadata", "a{sv}", get_metadata, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanControl", "b", get_boolean, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanPlay", "b", get_boolean, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanPause", "b", get_boolean, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanGoNext", "b", get_boolean, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanGoPrevious", "b", get_boolean, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanSeek", "b", get_boolean, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("Play", "", "", method_play, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Pause", "", "", method_pause, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Stop", "", "", method_stop, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Next", "", "", method_next, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Previous", "", "", method_previous, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Seek", "x", "", method_seek, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetPosition", "ox", "", method_set_position, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static void fixture_cleanup(fixture_state *state) {
    if (!state) return;
    state->player_slot = sd_bus_slot_unref(state->player_slot);
    state->root_slot = sd_bus_slot_unref(state->root_slot);
    state->bus = sd_bus_unref(state->bus);
}

static int request_fixture_names(sd_bus *bus, size_t many_count) {
    if (many_count > 0) {
        for (size_t i = 0; i < many_count; i++) {
            char name[64];
            int length = snprintf(name, sizeof(name), "org.mpris.MediaPlayer2.synapse_many_%03zu", i);
            if (length < 0 || (size_t)length >= sizeof(name)) return -EINVAL;
            int rc = sd_bus_request_name(bus, name, 0);
            if (rc < 0) return rc;
        }
        return 0;
    }

    const char *names[] = {
        MPRIS_NAME,
        MALFORMED_PLAYER_NAME,
        MISSING_OPTIONAL_PLAYER_NAME,
        UNAVAILABLE_PLAYER_NAME,
        "org.synapse.Continuity.NotAMprisPlayer",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        int rc = sd_bus_request_name(bus, names[i], 0);
        if (rc < 0) return rc;
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *ready_path = NULL;
    size_t many_count = 0;
    const char *calls_path = NULL;
    bool reject_pause = false;
    if (argc == 2 && argv[1] && *argv[1]) {
        ready_path = argv[1];
    } else if (argc == 4 && strcmp(argv[1], "--control") == 0) {
        calls_path = argv[2];
        ready_path = argv[3];
    } else if (argc == 5 && strcmp(argv[1], "--control") == 0 &&
               strcmp(argv[2], "--reject-pause") == 0) {
        reject_pause = true;
        calls_path = argv[3];
        ready_path = argv[4];
    } else if (argc == 4 &&
               (strcmp(argv[1], "--control-next") == 0 || strcmp(argv[1], "--no-control") == 0 ||
                strcmp(argv[1], "--stall-pause") == 0 || strcmp(argv[1], "--release-owner") == 0)) {
        calls_path = argv[2];
        ready_path = argv[3];
    } else if ((argc == 4 && strcmp(argv[1], "--many") == 0) ||
               (argc == 5 && strcmp(argv[1], "--many-control") == 0)) {
        errno = 0;
        char *end = NULL;
        unsigned long parsed = strtoul(argv[2], &end, 10);
        if (errno != 0 || end == argv[2] || !end || *end != '\0' || parsed == 0 || parsed > 300) return 2;
        many_count = (size_t)parsed;
        if (argc == 5) calls_path = argv[3];
        ready_path = argv[argc - 1];
    } else {
        return 2;
    }

    fixture_state state = {0};
    state.allow_control = true;
    if (calls_path) {
        if (snprintf(state.calls_path, sizeof(state.calls_path), "%s", calls_path) >=
            (int)sizeof(state.calls_path)) return 2;
        state.reject_pause = reject_pause;
        state.allow_next = strcmp(argv[1], "--control-next") == 0;
        state.allow_control = strcmp(argv[1], "--no-control") != 0;
        state.release_owner_on_command = strcmp(argv[1], "--release-owner") == 0;
        state.pause_delay_ms = strcmp(argv[1], "--stall-pause") == 0 ? 300U : 0U;
    }
    int rc = sd_bus_open_user(&state.bus);
    if (rc < 0) return 3;
    rc = sd_bus_add_object_vtable(state.bus, &state.root_slot, MPRIS_PATH, ROOT_IFACE, root_vtable, &state);
    if (rc < 0) {
        fixture_cleanup(&state);
        return 4;
    }
    rc = sd_bus_add_object_vtable(state.bus, &state.player_slot, MPRIS_PATH, PLAYER_IFACE, player_vtable, &state);
    if (rc < 0) {
        fixture_cleanup(&state);
        return 5;
    }
    rc = request_fixture_names(state.bus, many_count);
    if (rc < 0) {
        fixture_cleanup(&state);
        return 6;
    }

    write_call_counts(&state);
    FILE *ready = fopen(ready_path, "w");
    if (!ready) {
        fixture_cleanup(&state);
        return 9;
    }
    int write_rc = fputs("ready\n", ready);
    int close_rc = fclose(ready);
    if (write_rc == EOF || close_rc != 0) {
        fixture_cleanup(&state);
        return 10;
    }

    for (;;) {
        rc = sd_bus_process(state.bus, NULL);
        if (rc < 0) break;
        if (rc > 0) continue;
        rc = sd_bus_wait(state.bus, UINT64_MAX);
        if (rc < 0) break;
    }
    fixture_cleanup(&state);
    return rc < 0 ? 11 : 0;
}
