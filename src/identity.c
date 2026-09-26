// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <synapse/core.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <systemd/sd-daemon.h>
#include <systemd/sd-id128.h>

/* Peer identity must not be derived from transport display data. A hostname is
 * mutable, duplicated across machines and reassigned by mDNS conflict
 * resolution (the same host can appear as foo-2.local and foo-4.local), so an
 * identity built from it is neither stable nor collision-free.
 *
 * The machine identity is the local, kernel-independent stable ID. It is not a
 * verified fingerprint: it proves "this is the same machine", not "this peer is
 * trusted". Trust still requires explicit pairing and an attested fingerprint. */
#define SYNAPSE_PEER_ID_ENV "SYNAPSE_CONTINUITY_PEER_ID"

/* A peer identifier is untrusted wire and display data. It also becomes a
 * state key and a path component, so it is restricted to a conservative
 * identifier charset. The peer-prefixed form is what both ends emit. */
bool continuity_peer_id_valid(const char *id) {
    if (!id) return false;
    size_t len = strnlen(id, CONTINUITY_PEER_ID_LEN);
    if (len == 0 || len >= CONTINUITY_PEER_ID_LEN) return false;
    if (strncmp(id, "peer-", 5) != 0) return false;
    for (size_t i = 0; i < len; i++) {
        char ch = id[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) return false;
    }
    /* A trailing or doubled separator would make a path-like identifier. */
    if (id[len - 1] == '-') return false;
    return true;
}

/* A declared MIME type is display metadata, but it is written into the
 * canonical state and offered to a compositor. Structural characters are
 * rejected; parameters such as "text/plain;charset=utf-8" stay valid. */
bool continuity_mime_valid(const char *mime) {
    if (!mime) return false;
    size_t len = strnlen(mime, CONTINUITY_MIME_LEN);
    if (len == 0 || len >= CONTINUITY_MIME_LEN) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)mime[i];
        if (ch < 0x20 || ch == 0x7f) return false;
        if (ch == '"' || ch == '\'' || ch == '\\') return false;
        if (ch == '`' || ch == '$' || ch == '&' || ch == '|' || ch == '<' || ch == '>') return false;
    }
    return true;
}

int continuity_machine_identity(char *out, size_t cap) {
    if (!out || cap < CONTINUITY_PEER_ID_LEN) return -1;
    out[0] = '\0';

    /* Test rigs pin a stable label so a rig can be reproduced across hosts
     * and reboots. Only a conservative identifier charset is accepted, and the
     * value is still display-safe: it never becomes a path or a command. */
    const char *override = getenv(SYNAPSE_PEER_ID_ENV);
    if (override && override[0]) {
        size_t len = strnlen(override, CONTINUITY_PEER_ID_LEN);
        if (len == 0 || len >= CONTINUITY_PEER_ID_LEN) return -1;
        if (strncmp(override, "peer-", 5) != 0) return -1;
        for (size_t i = 0; i < len; i++) {
            char ch = override[i];
            if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) return -1;
        }
        snprintf(out, cap, "%s", override);
        return 0;
    }

    sd_id128_t id;
    if (sd_id128_get_machine(&id) == 0) {
        char hex[SD_ID128_STRING_MAX];
        snprintf(out, cap, "peer-%.16s", sd_id128_to_string(id, hex));
        return 0;
    }

    /* Fallback: read the stable machine identifier from the filesystem. The
     * boot ID is deliberately not used because it changes on every reboot. */
    size_t size = 0;
    char *text = synapse_read_file("/etc/machine-id", 128, &size);
    if (!text) text = synapse_read_file("/var/lib/dbus/machine-id", 128, &size);
    if (!text) return -1;
    char cleaned[128];
    size_t written = 0;
    for (size_t i = 0; i < size && written + 1 < sizeof(cleaned); i++) {
        char ch = text[i];
        if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'))
            cleaned[written++] = ch;
    }
    free(text);
    cleaned[written] = '\0';
    if (written < 16) return -1;
    snprintf(out, cap, "peer-%.16s", cleaned);
    return 0;
}
