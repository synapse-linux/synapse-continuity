// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <systemd/sd-bus.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DBUS_SERVICE "org.freedesktop.DBus"
#define DBUS_PATH "/org/freedesktop/DBus"
#define DBUS_IFACE "org.freedesktop.DBus"
#define PROPERTIES_IFACE "org.freedesktop.DBus.Properties"
#define MPRIS_PREFIX "org.mpris.MediaPlayer2."
#define MPRIS_ROOT_IFACE "org.mpris.MediaPlayer2"
#define MPRIS_PLAYER_IFACE "org.mpris.MediaPlayer2.Player"
#define MPRIS_PATH "/org/mpris/MediaPlayer2"
#define MEDIA_CALL_TIMEOUT_USEC UINT64_C(150000)
#define MEDIA_TOTAL_TIMEOUT_USEC UINT64_C(5000000)

typedef struct {
    char name[CONTINUITY_MEDIA_SERVICE_LEN];
} media_service_name;

static uint64_t monotonic_usec(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return (uint64_t)now.tv_sec * UINT64_C(1000000) + (uint64_t)now.tv_nsec / UINT64_C(1000);
}

static bool deadline_expired(uint64_t deadline) {
    uint64_t now = monotonic_usec();
    return now == 0 || now >= deadline;
}

static void set_reason(continuity_media_inventory *inventory, const char *reason) {
    if (!inventory || !reason) return;
    (void)snprintf(inventory->reason, sizeof(inventory->reason), "%s", reason);
}

static bool service_name_valid(const char *name) {
    if (!name || strncmp(name, MPRIS_PREFIX, sizeof(MPRIS_PREFIX) - 1U) != 0) return false;
    size_t length = strnlen(name, CONTINUITY_MEDIA_SERVICE_LEN);
    if (length >= CONTINUITY_MEDIA_SERVICE_LEN || length <= sizeof(MPRIS_PREFIX) - 1U) return false;
    const char *suffix = name + sizeof(MPRIS_PREFIX) - 1U;
    size_t suffix_length = length - (sizeof(MPRIS_PREFIX) - 1U);
    bool at_component_start = true;
    for (size_t i = 0; i < suffix_length; i++) {
        unsigned char ch = (unsigned char)suffix[i];
        if (ch == '.') {
            if (at_component_start || i + 1U == suffix_length) return false;
            at_component_start = true;
            continue;
        }
        bool alpha = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
        bool digit = ch >= '0' && ch <= '9';
        if ((at_component_start && (alpha || ch == '_')) ||
            (!at_component_start && (alpha || digit || ch == '_' || ch == '-'))) {
            at_component_start = false;
            continue;
        }
        return false;
    }
    return !at_component_start;
}

static int name_compare(const void *left, const void *right) {
    const media_service_name *a = left;
    const media_service_name *b = right;
    return strcmp(a->name, b->name);
}

static bool copy_display_string(char *destination, size_t capacity, const char *source) {
    if (!destination || capacity == 0 || !source) return false;
    size_t length = strnlen(source, capacity);
    if (length >= capacity) {
        size_t copied = capacity - 1U;
        /* D-Bus strings are valid UTF-8. Do not cut a multi-byte code point
         * between its lead and continuation bytes, which would break JSON
         * and make the text renderer receive malformed UTF-8. */
        size_t lead = copied;
        while (lead > 0 && ((unsigned char)source[lead] & 0xc0U) == 0x80U) lead--;
        if (lead < copied) copied = lead;
        memcpy(destination, source, copied);
        destination[copied] = '\0';
        return true;
    }
    memcpy(destination, source, length + 1U);
    return false;
}

static int read_string_property(sd_bus *bus, const char *service, const char *interface,
                                const char *property, char *output, size_t output_capacity,
                                bool *truncated) {
    sd_bus_error error = SD_BUS_ERROR_NULL;
    char *value = NULL;
    int rc = sd_bus_get_property_string(bus, service, MPRIS_PATH, interface, property, &error, &value);
    if (rc >= 0 && value) {
        if (copy_display_string(output, output_capacity, value) && truncated) *truncated = true;
    }
    free(value);
    sd_bus_error_free(&error);
    return rc;
}

static int read_boolean_property(sd_bus *bus, const char *service, const char *property, int *output) {
    sd_bus_error error = SD_BUS_ERROR_NULL;
    int value = 0;
    int rc = sd_bus_get_property_trivial(bus, service, MPRIS_PATH, MPRIS_PLAYER_IFACE, property,
                                         &error, SD_BUS_TYPE_BOOLEAN, &value);
    if (rc >= 0) *output = value ? 1 : 0;
    sd_bus_error_free(&error);
    return rc;
}

static int read_artist_array(sd_bus_message *message, continuity_media_player *player) {
    int rc = sd_bus_message_enter_container(message, SD_BUS_TYPE_ARRAY, "s");
    if (rc <= 0) return rc < 0 ? rc : -EBADMSG;
    const char *artist = NULL;
    while ((rc = sd_bus_message_read(message, "s", &artist)) > 0) {
        if (player->artist_count < CONTINUITY_MEDIA_ARTIST_COUNT) {
            size_t index = player->artist_count++;
            if (copy_display_string(player->artists[index], sizeof(player->artists[index]), artist))
                player->metadata_truncated = true;
        } else {
            player->metadata_truncated = true;
        }
    }
    if (rc < 0) return rc;
    return sd_bus_message_exit_container(message);
}

static int read_metadata(sd_bus *bus, const char *service, continuity_media_player *player) {
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int rc = sd_bus_get_property(bus, service, MPRIS_PATH, MPRIS_PLAYER_IFACE, "Metadata",
                                 &error, &reply, "a{sv}");
    sd_bus_error_free(&error);
    if (rc < 0) {
        sd_bus_message_unref(reply);
        return rc;
    }
    rc = sd_bus_message_enter_container(reply, SD_BUS_TYPE_ARRAY, "{sv}");
    if (rc <= 0) {
        sd_bus_message_unref(reply);
        return rc < 0 ? rc : -EBADMSG;
    }
    while ((rc = sd_bus_message_enter_container(reply, SD_BUS_TYPE_DICT_ENTRY, "sv")) > 0) {
        const char *key = NULL;
        rc = sd_bus_message_read(reply, "s", &key);
        if (rc < 0) break;
        char type = 0;
        const char *contents = NULL;
        rc = sd_bus_message_peek_type(reply, &type, &contents);
        if (rc <= 0 || type != SD_BUS_TYPE_VARIANT || !contents) {
            rc = rc < 0 ? rc : -EBADMSG;
            break;
        }
        rc = sd_bus_message_enter_container(reply, SD_BUS_TYPE_VARIANT, contents);
        if (rc <= 0) {
            rc = rc < 0 ? rc : -EBADMSG;
            break;
        }
        if (strcmp(key, "xesam:title") == 0 && strcmp(contents, "s") == 0) {
            const char *title = NULL;
            rc = sd_bus_message_read(reply, "s", &title);
            if (rc > 0 && copy_display_string(player->title, sizeof(player->title), title))
                player->metadata_truncated = true;
        } else if (strcmp(key, "xesam:artist") == 0 && strcmp(contents, "as") == 0) {
            rc = read_artist_array(reply, player);
        } else {
            rc = sd_bus_message_skip(reply, contents);
        }
        if (rc < 0) break;
        rc = sd_bus_message_exit_container(reply);
        if (rc < 0) break;
        rc = sd_bus_message_exit_container(reply);
        if (rc < 0) break;
    }
    if (rc >= 0) rc = sd_bus_message_exit_container(reply);
    sd_bus_message_unref(reply);
    return rc;
}

static bool player_read_properties(sd_bus *bus, const char *service, uint64_t deadline,
                                   continuity_media_player *player, bool *timed_out) {
    (void)copy_display_string(player->service, sizeof(player->service), service);
    if (deadline_expired(deadline)) {
        *timed_out = true;
        return false;
    }
    if (read_string_property(bus, service, MPRIS_PLAYER_IFACE, "PlaybackStatus",
                             player->playback_status, sizeof(player->playback_status),
                             &player->metadata_truncated) < 0)
        return false;

    if (deadline_expired(deadline)) {
        *timed_out = true;
        return true;
    }
    (void)read_string_property(bus, service, MPRIS_ROOT_IFACE, "DesktopEntry",
                               player->desktop_entry, sizeof(player->desktop_entry),
                               &player->metadata_truncated);
    if (!deadline_expired(deadline))
        (void)read_metadata(bus, service, player);
    else
        *timed_out = true;

    static const struct {
        const char *name;
        size_t offset;
    } boolean_properties[] = {
        {"CanControl", offsetof(continuity_media_player, can_control)},
        {"CanPlay", offsetof(continuity_media_player, can_play)},
        {"CanPause", offsetof(continuity_media_player, can_pause)},
        {"CanGoNext", offsetof(continuity_media_player, can_go_next)},
        {"CanGoPrevious", offsetof(continuity_media_player, can_go_previous)},
    };
    for (size_t i = 0; i < sizeof(boolean_properties) / sizeof(boolean_properties[0]); i++) {
        if (deadline_expired(deadline)) {
            *timed_out = true;
            break;
        }
        int *value = (int *)((unsigned char *)player + boolean_properties[i].offset);
        (void)read_boolean_property(bus, service, boolean_properties[i].name, value);
    }
    return true;
}

int continuity_media_probe(continuity_media_inventory *inventory) {
    if (!inventory) return -1;
    memset(inventory, 0, sizeof(*inventory));
    for (size_t i = 0; i < CONTINUITY_MEDIA_MAX_PLAYERS; i++) {
        inventory->players[i].can_control = -1;
        inventory->players[i].can_play = -1;
        inventory->players[i].can_pause = -1;
        inventory->players[i].can_go_next = -1;
        inventory->players[i].can_go_previous = -1;
    }

    sd_bus *bus = NULL;
    int rc = sd_bus_open_user(&bus);
    if (rc < 0) {
        set_reason(inventory, "session-bus-unavailable");
        return 0;
    }
    rc = sd_bus_set_method_call_timeout(bus, MEDIA_CALL_TIMEOUT_USEC);
    if (rc < 0) {
        set_reason(inventory, "enumeration-failed");
        sd_bus_unref(bus);
        return 0;
    }

    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    rc = sd_bus_call_method(bus, DBUS_SERVICE, DBUS_PATH, DBUS_IFACE, "ListNames",
                            &error, &reply, "");
    sd_bus_error_free(&error);
    if (rc < 0) {
        set_reason(inventory, "enumeration-failed");
        sd_bus_message_unref(reply);
        sd_bus_unref(bus);
        return 0;
    }

    media_service_name names[CONTINUITY_MEDIA_MAX_DISCOVERED];
    size_t name_count = 0;
    int read_rc = sd_bus_message_enter_container(reply, SD_BUS_TYPE_ARRAY, "s");
    if (read_rc <= 0) {
        set_reason(inventory, "enumeration-failed");
        sd_bus_message_unref(reply);
        sd_bus_unref(bus);
        return 0;
    }
    const char *name = NULL;
    while ((read_rc = sd_bus_message_read(reply, "s", &name)) > 0) {
        if (!service_name_valid(name)) continue;
        if (name_count < CONTINUITY_MEDIA_MAX_DISCOVERED) {
            (void)snprintf(names[name_count].name, sizeof(names[name_count].name), "%s", name);
            name_count++;
        } else {
            inventory->truncated = true;
            inventory->omitted++;
        }
    }
    if (read_rc >= 0) read_rc = sd_bus_message_exit_container(reply);
    sd_bus_message_unref(reply);
    if (read_rc < 0) {
        set_reason(inventory, "enumeration-failed");
        sd_bus_unref(bus);
        return 0;
    }
    qsort(names, name_count, sizeof(names[0]), name_compare);

    uint64_t start = monotonic_usec();
    uint64_t deadline = start == 0 ? 0 : start + MEDIA_TOTAL_TIMEOUT_USEC;
    bool timed_out = false;
    for (size_t i = 0; i < name_count; i++) {
        if (inventory->count >= CONTINUITY_MEDIA_MAX_PLAYERS) {
            inventory->truncated = true;
            inventory->omitted += name_count - i;
            break;
        }
        if (deadline == 0 || deadline_expired(deadline)) {
            inventory->truncated = true;
            inventory->omitted += name_count - i;
            break;
        }
        continuity_media_player candidate;
        memset(&candidate, 0, sizeof(candidate));
        candidate.can_control = -1;
        candidate.can_play = -1;
        candidate.can_pause = -1;
        candidate.can_go_next = -1;
        candidate.can_go_previous = -1;
        if (player_read_properties(bus, names[i].name, deadline, &candidate, &timed_out))
            inventory->players[inventory->count++] = candidate;
        else
            inventory->skipped++;
        if (timed_out) {
            inventory->truncated = true;
            inventory->omitted += name_count - i - 1U;
            break;
        }
    }

    inventory->available = true;
    if (inventory->count > 0) set_reason(inventory, "players-found");
    else if (inventory->skipped > 0 || name_count > 0 || inventory->truncated)
        set_reason(inventory, "players-unavailable");
    else set_reason(inventory, "no-players");
    sd_bus_unref(bus);
    return 0;
}
