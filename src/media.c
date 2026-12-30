// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <systemd/sd-bus.h>

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <systemd/sd-id128.h>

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
#define MEDIA_PLAYER_ID_PREFIX "player-"
#define MEDIA_RELATIVE_SEEK_MAX_SECONDS INT64_C(3600)
#define MEDIA_ABSOLUTE_SEEK_MAX_SECONDS INT64_C(86400)
#define MPRIS_NO_TRACK_PATH "/org/mpris/MediaPlayer2/TrackList/NoTrack"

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

static int set_call_timeout_before_deadline(sd_bus *bus, uint64_t deadline) {
    uint64_t now = monotonic_usec();
    if (!bus || deadline == 0 || now == 0 || now >= deadline) return -ETIMEDOUT;
    uint64_t remaining = deadline - now;
    if (remaining > MEDIA_CALL_TIMEOUT_USEC) remaining = MEDIA_CALL_TIMEOUT_USEC;
    return sd_bus_set_method_call_timeout(bus, remaining);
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

static bool media_player_id_valid(const char *id) {
    if (!id || strncmp(id, MEDIA_PLAYER_ID_PREFIX, sizeof(MEDIA_PLAYER_ID_PREFIX) - 1U) != 0 ||
        strnlen(id, CONTINUITY_MEDIA_PLAYER_ID_LEN) != CONTINUITY_MEDIA_PLAYER_ID_LEN - 1U)
        return false;
    for (size_t i = sizeof(MEDIA_PLAYER_ID_PREFIX) - 1U; i < CONTINUITY_MEDIA_PLAYER_ID_LEN - 1U; i++) {
        unsigned char ch = (unsigned char)id[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
    }
    return true;
}

static void hash_text(uint64_t *hash, const char *text) {
    for (const unsigned char *cursor = (const unsigned char *)text; ; cursor++) {
        *hash ^= *cursor;
        *hash *= UINT64_C(1099511628211);
        if (*cursor == '\0') break;
    }
}

/* This is a stable local handle, not a credential or authenticated identity.
 * Including the D-Bus unique owner means a restarted player cannot inherit a
 * stale handle merely by requesting the same well-known service name. */
static void make_player_id(const char *host_id, const char *service, const char *owner,
                           char *output, size_t output_capacity) {
    uint64_t hash = UINT64_C(14695981039346656037);
    hash_text(&hash, "synapse.continuity.media-player/v1");
    hash_text(&hash, host_id);
    hash_text(&hash, service);
    hash_text(&hash, owner);
    (void)snprintf(output, output_capacity, MEDIA_PLAYER_ID_PREFIX "%016" PRIx64, hash);
}

static int get_name_owner(sd_bus *bus, const char *service, char *owner, size_t owner_capacity) {
    if (!bus || !service || !owner || owner_capacity == 0) return -EINVAL;
    owner[0] = '\0';
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int rc = sd_bus_call_method(bus, DBUS_SERVICE, DBUS_PATH, DBUS_IFACE, "GetNameOwner",
                                &error, &reply, "s", service);
    if (rc >= 0) {
        const char *value = NULL;
        rc = sd_bus_message_read(reply, "s", &value);
        if (rc > 0 && value && value[0] == ':' &&
            strnlen(value, owner_capacity) < owner_capacity) {
            memcpy(owner, value, strlen(value) + 1U);
            rc = 0;
        } else {
            rc = rc < 0 ? rc : -EBADMSG;
        }
    }
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    return rc;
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

static bool player_read_properties(sd_bus *bus, const char *host_id, const char *service,
                                   uint64_t deadline, continuity_media_player *player,
                                   bool *timed_out) {
    if (get_name_owner(bus, service, player->owner, sizeof(player->owner)) < 0) return false;
    make_player_id(host_id, service, player->owner, player->id, sizeof(player->id));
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
        {"CanSeek", offsetof(continuity_media_player, can_seek)},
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
        inventory->players[i].can_seek = -1;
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

    char host_id[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(host_id, sizeof(host_id)) != 0) {
        set_reason(inventory, "player-id-unavailable");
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
        candidate.can_seek = -1;
        if (player_read_properties(bus, host_id, names[i].name, deadline, &candidate, &timed_out))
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

static void media_command_reason(continuity_media_command_result *result, const char *reason) {
    if (result && reason)
        (void)snprintf(result->reason, sizeof(result->reason), "%s", reason);
}

static bool media_action_valid(const char *action) {
    return action && (strcmp(action, "play") == 0 || strcmp(action, "pause") == 0 ||
                      strcmp(action, "play-pause") == 0 ||
                      strcmp(action, "stop") == 0 || strcmp(action, "next") == 0 ||
                      strcmp(action, "previous") == 0 || strcmp(action, "seek-relative") == 0 ||
                      strcmp(action, "seek-to") == 0);
}

static int media_required_capability(sd_bus *bus, const char *owner, const char *property,
                                     int *value) {
    if (!value) return -EINVAL;
    *value = -1;
    return read_boolean_property(bus, owner, property, value);
}

static const char *media_action_capability(const char *action) {
    if (strcmp(action, "play") == 0) return "CanPlay";
    if (strcmp(action, "pause") == 0 || strcmp(action, "play-pause") == 0) return "CanPause";
    if (strcmp(action, "next") == 0) return "CanGoNext";
    if (strcmp(action, "previous") == 0) return "CanGoPrevious";
    if (strcmp(action, "seek-relative") == 0 || strcmp(action, "seek-to") == 0) return "CanSeek";
    return NULL;
}

static int media_resolve_player(sd_bus *bus, const char *host_id, const char *player_id,
                                uint64_t deadline, char *service, size_t service_capacity,
                                char *owner, size_t owner_capacity, const char **reason) {
    if (set_call_timeout_before_deadline(bus, deadline) < 0) {
        *reason = "player-search-timeout";
        return -1;
    }
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int rc = sd_bus_call_method(bus, DBUS_SERVICE, DBUS_PATH, DBUS_IFACE, "ListNames",
                                &error, &reply, "");
    sd_bus_error_free(&error);
    if (rc < 0) {
        sd_bus_message_unref(reply);
        *reason = rc == -ETIMEDOUT ? "player-search-timeout" : "enumeration-failed";
        return -1;
    }

    media_service_name names[CONTINUITY_MEDIA_MAX_DISCOVERED];
    size_t name_count = 0;
    bool overflow = false;
    rc = sd_bus_message_enter_container(reply, SD_BUS_TYPE_ARRAY, "s");
    if (rc <= 0) {
        sd_bus_message_unref(reply);
        *reason = "enumeration-failed";
        return -1;
    }
    const char *name = NULL;
    while ((rc = sd_bus_message_read(reply, "s", &name)) > 0) {
        if (!service_name_valid(name)) continue;
        if (name_count < CONTINUITY_MEDIA_MAX_DISCOVERED) {
            (void)snprintf(names[name_count++].name, sizeof(names[0].name), "%s", name);
        } else {
            overflow = true;
        }
    }
    if (rc >= 0) rc = sd_bus_message_exit_container(reply);
    sd_bus_message_unref(reply);
    if (rc < 0) {
        *reason = "enumeration-failed";
        return -1;
    }
    if (overflow) {
        *reason = "player-search-truncated";
        return -1;
    }
    qsort(names, name_count, sizeof(names[0]), name_compare);

    size_t searchable_count = name_count < CONTINUITY_MEDIA_MAX_PLAYERS
                                  ? name_count
                                  : CONTINUITY_MEDIA_MAX_PLAYERS;
    size_t matches = 0;
    char found_service[CONTINUITY_MEDIA_SERVICE_LEN] = {0};
    char found_owner[CONTINUITY_MEDIA_SERVICE_LEN] = {0};
    for (size_t i = 0; i < searchable_count; i++) {
        if (set_call_timeout_before_deadline(bus, deadline) < 0) {
            *reason = "player-search-timeout";
            return -1;
        }
        char candidate_owner[CONTINUITY_MEDIA_SERVICE_LEN];
        int owner_rc = get_name_owner(bus, names[i].name, candidate_owner, sizeof(candidate_owner));
        if (owner_rc == -ETIMEDOUT) {
            *reason = "player-search-timeout";
            return -1;
        }
        if (owner_rc < 0) continue;
        char candidate_id[CONTINUITY_MEDIA_PLAYER_ID_LEN];
        make_player_id(host_id, names[i].name, candidate_owner, candidate_id, sizeof(candidate_id));
        if (strcmp(candidate_id, player_id) != 0) continue;
        matches++;
        if (matches == 1U) {
            size_t service_length = strnlen(names[i].name, sizeof(names[i].name));
            size_t owner_length = strnlen(candidate_owner, sizeof(candidate_owner));
            memcpy(found_service, names[i].name, service_length + 1U);
            memcpy(found_owner, candidate_owner, owner_length + 1U);
        }
    }
    if (matches > 1U) {
        *reason = "player-ambiguous";
        return -1;
    }
    if (matches == 0U) {
        *reason = overflow || name_count > CONTINUITY_MEDIA_MAX_PLAYERS
                      ? "player-search-truncated"
                      : "player-unknown";
        return -1;
    }
    (void)snprintf(service, service_capacity, "%s", found_service);
    (void)snprintf(owner, owner_capacity, "%s", found_owner);
    return 0;
}

static bool valid_object_path(const char *path) {
    if (!path) return false;
    size_t length = strnlen(path, CONTINUITY_MEDIA_SERVICE_LEN);
    if (length == 0 || length >= CONTINUITY_MEDIA_SERVICE_LEN || path[0] != '/') return false;
    bool component_empty = true;
    for (size_t i = 1; i < length; i++) {
        unsigned char ch = (unsigned char)path[i];
        if (ch == '/') {
            if (component_empty) return false;
            component_empty = true;
            continue;
        }
        bool alpha = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
        bool digit = ch >= '0' && ch <= '9';
        if (!alpha && !digit && ch != '_') return false;
        component_empty = false;
    }
    return length == 1U || !component_empty;
}

static int media_owner_still_current(sd_bus *bus, const char *service, const char *owner,
                                     uint64_t deadline) {
    if (set_call_timeout_before_deadline(bus, deadline) < 0) return -ETIMEDOUT;
    char current_owner[CONTINUITY_MEDIA_SERVICE_LEN];
    int rc = get_name_owner(bus, service, current_owner, sizeof(current_owner));
    if (rc < 0) return rc;
    return strcmp(current_owner, owner) == 0 ? 0 : -ESTALE;
}

static int read_seek_metadata(sd_bus *bus, const char *owner, char *track_id,
                              size_t track_id_capacity, int64_t *duration_usec) {
    if (!bus || !owner || !track_id || track_id_capacity == 0 || !duration_usec) return -EINVAL;
    track_id[0] = '\0';
    *duration_usec = -1;
    bool saw_track_id = false;
    bool saw_duration = false;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int rc = sd_bus_get_property(bus, owner, MPRIS_PATH, MPRIS_PLAYER_IFACE,
                                 "Metadata", &error, &reply, "a{sv}");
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
        if (strcmp(key, "mpris:trackid") == 0 && strcmp(contents, "o") == 0) {
            const char *value = NULL;
            if (saw_track_id) {
                rc = -EBADMSG;
            } else {
                saw_track_id = true;
                rc = sd_bus_message_read(reply, "o", &value);
                if (rc > 0 && value && valid_object_path(value) &&
                    strnlen(value, track_id_capacity) < track_id_capacity)
                    memcpy(track_id, value, strlen(value) + 1U);
                else if (rc > 0)
                    rc = -EBADMSG;
            }
        } else if (strcmp(key, "mpris:length") == 0 && strcmp(contents, "x") == 0) {
            int64_t value = -1;
            if (saw_duration) {
                rc = -EBADMSG;
            } else {
                saw_duration = true;
                rc = sd_bus_message_read(reply, "x", &value);
                if (rc > 0) *duration_usec = value;
            }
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

static int call_media_method(sd_bus *bus, const char *owner, const char *action,
                             int64_t argument, const char *track_id) {
    const char *method = NULL;
    const char *signature = "";
    if (strcmp(action, "play") == 0) method = "Play";
    else if (strcmp(action, "pause") == 0) method = "Pause";
    else if (strcmp(action, "play-pause") == 0) method = "PlayPause";
    else if (strcmp(action, "stop") == 0) method = "Stop";
    else if (strcmp(action, "next") == 0) method = "Next";
    else if (strcmp(action, "previous") == 0) method = "Previous";
    else if (strcmp(action, "seek-relative") == 0) {
        method = "Seek";
        signature = "x";
    } else if (strcmp(action, "seek-to") == 0) {
        method = "SetPosition";
        signature = "ox";
    } else {
        return -EINVAL;
    }

    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int rc;
    if (strcmp(action, "seek-relative") == 0) {
        rc = sd_bus_call_method(bus, owner, MPRIS_PATH, MPRIS_PLAYER_IFACE, method,
                                &error, &reply, signature,
                                argument * INT64_C(1000000));
    } else if (strcmp(action, "seek-to") == 0) {
        rc = sd_bus_call_method(bus, owner, MPRIS_PATH, MPRIS_PLAYER_IFACE, method,
                                &error, &reply, signature, track_id,
                                argument * INT64_C(1000000));
    } else {
        rc = sd_bus_call_method(bus, owner, MPRIS_PATH, MPRIS_PLAYER_IFACE, method,
                                &error, &reply, signature);
    }
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    return rc;
}

int continuity_media_command(const char *player_id, const char *action, int64_t argument,
                             continuity_media_command_result *result) {
    if (!result) return -1;
    memset(result, 0, sizeof(*result));
    if (!media_player_id_valid(player_id) || !media_action_valid(action)) {
        media_command_reason(result, "invalid-request");
        return 0;
    }
    (void)snprintf(result->player_id, sizeof(result->player_id), "%s", player_id);
    (void)snprintf(result->action, sizeof(result->action), "%s", action);
    if ((strcmp(action, "seek-relative") == 0 &&
         (argument == 0 || argument < -MEDIA_RELATIVE_SEEK_MAX_SECONDS ||
          argument > MEDIA_RELATIVE_SEEK_MAX_SECONDS)) ||
        (strcmp(action, "seek-to") == 0 &&
         (argument < 0 || argument > MEDIA_ABSOLUTE_SEEK_MAX_SECONDS)) ||
        ((strcmp(action, "seek-relative") != 0 && strcmp(action, "seek-to") != 0) && argument != 0)) {
        media_command_reason(result, "seek-out-of-range");
        return 0;
    }

    sd_id128_t random_id;
    if (sd_id128_randomize(&random_id) < 0) {
        media_command_reason(result, "request-id-unavailable");
        return 0;
    }
    char random_text[SD_ID128_STRING_MAX];
    (void)sd_id128_to_string(random_id, random_text);
    (void)snprintf(result->request_id, sizeof(result->request_id), "req-%.32s", random_text);

    char host_id[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(host_id, sizeof(host_id)) != 0) {
        media_command_reason(result, "player-id-unavailable");
        return 0;
    }
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0) {
        media_command_reason(result, "session-bus-unavailable");
        return 0;
    }
    if (sd_bus_set_method_call_timeout(bus, MEDIA_CALL_TIMEOUT_USEC) < 0) {
        media_command_reason(result, "enumeration-failed");
        sd_bus_unref(bus);
        return 0;
    }
    uint64_t start = monotonic_usec();
    uint64_t deadline = start == 0 ? 0 : start + MEDIA_TOTAL_TIMEOUT_USEC;
    char service[CONTINUITY_MEDIA_SERVICE_LEN];
    char owner[CONTINUITY_MEDIA_SERVICE_LEN];
    const char *reason = NULL;
    if (deadline == 0 || media_resolve_player(bus, host_id, player_id, deadline,
                                              service, sizeof(service), owner,
                                              sizeof(owner), &reason) != 0) {
        media_command_reason(result, reason ? reason : "player-unknown");
        sd_bus_unref(bus);
        return 0;
    }

    if (set_call_timeout_before_deadline(bus, deadline) < 0) {
        media_command_reason(result, "player-timeout");
        sd_bus_unref(bus);
        return 0;
    }
    int can_control = -1;
    int capability_rc = media_required_capability(bus, owner, "CanControl", &can_control);
    if (capability_rc < 0) {
        media_command_reason(result, capability_rc == -ETIMEDOUT || deadline_expired(deadline)
                                            ? "player-timeout"
                                            : "capability-unavailable");
        sd_bus_unref(bus);
        return 0;
    }
    if (can_control == 0) {
        media_command_reason(result, "command-unsupported");
        sd_bus_unref(bus);
        return 0;
    }
    const char *required = media_action_capability(action);
    if (required) {
        if (set_call_timeout_before_deadline(bus, deadline) < 0) {
            media_command_reason(result, "player-timeout");
            sd_bus_unref(bus);
            return 0;
        }
        int supported = -1;
        capability_rc = media_required_capability(bus, owner, required, &supported);
        if (capability_rc < 0) {
            media_command_reason(result, capability_rc == -ETIMEDOUT || deadline_expired(deadline)
                                                ? "player-timeout"
                                                : "capability-unavailable");
            sd_bus_unref(bus);
            return 0;
        }
        if (supported == 0) {
            media_command_reason(result, "command-unsupported");
            sd_bus_unref(bus);
            return 0;
        }
    }

    char track_id[CONTINUITY_MEDIA_SERVICE_LEN] = {0};
    if (strcmp(action, "seek-to") == 0) {
        if (set_call_timeout_before_deadline(bus, deadline) < 0) {
            media_command_reason(result, "player-timeout");
            sd_bus_unref(bus);
            return 0;
        }
        int64_t duration_usec = -1;
        int metadata_rc = read_seek_metadata(bus, owner, track_id, sizeof(track_id), &duration_usec);
        if (metadata_rc < 0 ||
            !track_id[0] || strcmp(track_id, MPRIS_NO_TRACK_PATH) == 0 || duration_usec <= 0 ||
            duration_usec > MEDIA_ABSOLUTE_SEEK_MAX_SECONDS * INT64_C(1000000) ||
            argument * INT64_C(1000000) > duration_usec) {
            media_command_reason(result, metadata_rc == -ETIMEDOUT || deadline_expired(deadline)
                                                ? "player-timeout"
                                                : "track-unavailable");
            sd_bus_unref(bus);
            return 0;
        }
    }

    int owner_rc = media_owner_still_current(bus, service, owner, deadline);
    if (owner_rc < 0) {
        media_command_reason(result, owner_rc == -ETIMEDOUT || deadline_expired(deadline)
                                        ? "player-timeout"
                                        : "player-owner-changed");
        sd_bus_unref(bus);
        return 0;
    }
    if (set_call_timeout_before_deadline(bus, deadline) < 0) {
        media_command_reason(result, "player-timeout");
        sd_bus_unref(bus);
        return 0;
    }
    int method_rc = call_media_method(bus, owner, action, argument, track_id);
    if (method_rc < 0) {
        media_command_reason(result, method_rc == -ETIMEDOUT ? "player-timeout" : "player-rejected");
        sd_bus_unref(bus);
        return 0;
    }
    result->accepted = true;
    media_command_reason(result, "method-accepted");
    sd_bus_unref(bus);
    return 0;
}
