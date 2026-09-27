// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <synapse/core.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

/* Copy a value into a report field. Truncation is deliberate: a kernel release
 * string longer than the field is still the same kernel, and the field bound
 * is what keeps the report bounded. snprintf would report this as a possible
 * truncation of the format string, so the copy is explicit instead. */
static void copy_field(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t len = strnlen(src, cap);
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* Read one small file into a bounded buffer. A device report reads several
 * sysfs and procfs files; none of them may grow the report, so the read is
 * capped and the buffer is always terminated. A file that cannot be read is an
 * absent field, never a guess. */
static int read_bounded(const char *path, char *out, size_t cap) {
    if (!path || !out || cap == 0) return -1;
    out[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t total = 0;
    while ((size_t)total < cap - 1) {
        ssize_t n = read(fd, out + total, cap - 1 - (size_t)total);
        if (n <= 0) break;
        total += n;
    }
    close(fd);
    if (total <= 0) return -1;
    out[total] = '\0';
    /* A trailing newline is the file format, not part of the value. */
    while (total > 0 && (out[total - 1] == '\n' || out[total - 1] == '\r' ||
                         out[total - 1] == '\0')) {
        out[--total] = '\0';
    }
    return 0;
}

/* Take one key from a key=value document such as /etc/os-release. The value is
 * unquoted and truncated to the destination bound. */
static int take_key(const char *text, const char *key, char *out, size_t cap) {
    if (!text || !key || !out || cap == 0) return -1;
    char pattern[64];
    if (snprintf(pattern, sizeof(pattern), "%s=", key) >= (int)sizeof(pattern)) return -1;
    const char *found = strstr(text, pattern);
    if (!found) return -1;
    const char *value = found + strlen(pattern);
    const char *end = value;
    while (*end && *end != '\n' && *end != '\r') end++;
    size_t len = (size_t)(end - value);
    if (len == 0) return -1;
    if (len > 2 && value[0] == '"' && end[-1] == '"') {
        len -= 2;
        value++;
    }
    if (len >= cap) len = cap - 1;
    memcpy(out, value, len);
    out[len] = '\0';
    return 0;
}

/* Take one numeric field from a document such as /proc/meminfo. */
static int take_number(const char *text, const char *key, uint64_t *out) {
    if (!text || !key || !out) return -1;
    char pattern[64];
    if (snprintf(pattern, sizeof(pattern), "%s:", key) >= (int)sizeof(pattern)) return -1;
    const char *found = strstr(text, pattern);
    if (!found) return -1;
    *out = strtoull(found + strlen(pattern), NULL, 10);
    return 0;
}

/* Locate the power supply entry that is a battery, then read its capacity and
 * charge state, and the mains entry if there is one. The class is enumerated
 * instead of guessing a device name, because a laptop, a desktop and a virtual
 * machine do not agree on one. */
static void probe_power(int *battery_percent, char *status_out, size_t status_cap,
                        int *ac_online) {
    *battery_percent = -1;
    *ac_online = -1;
    if (status_out && status_cap) status_out[0] = '\0';
    const char *base = "/sys/class/power_supply";
    DIR *dir = opendir(base);
    if (!dir) return;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char path[SYNAPSE_PATH_MAX];
        char kind[CONTINUITY_BATTERY_STATUS_LEN];
        if (snprintf(path, sizeof(path), "%s/%s/type", base, entry->d_name) >= (int)sizeof(path))
            continue;
        if (read_bounded(path, kind, sizeof(kind)) != 0) continue;
        if (strcmp(kind, "Battery") == 0) {
            char cap_path[SYNAPSE_PATH_MAX];
            char raw[32];
            raw[0] = '\0';
            if (snprintf(cap_path, sizeof(cap_path), "%s/%s/capacity", base, entry->d_name) <
                    (int)sizeof(cap_path) &&
                read_bounded(cap_path, raw, sizeof(raw)) == 0)
                *battery_percent = (int)strtol(raw, NULL, 10);
            char state_path[SYNAPSE_PATH_MAX];
            if (snprintf(state_path, sizeof(state_path), "%s/%s/status", base, entry->d_name) <
                (int)sizeof(state_path))
                read_bounded(state_path, status_out, status_cap);
        } else if (strcmp(kind, "Mains") == 0) {
            char online_path[SYNAPSE_PATH_MAX];
            /* Terminated before any attempt to read: the path name can exceed
             * the buffer, in which case no read happens at all and an
             * uninitialised buffer would be tested as if it held a value. */
            char raw[32];
            raw[0] = '\0';
            if (snprintf(online_path, sizeof(online_path), "%s/%s/online", base, entry->d_name) <
                (int)sizeof(online_path))
                read_bounded(online_path, raw, sizeof(raw));
            if (raw[0])
                *ac_online = (strcmp(raw, "0") == 0) ? 0 : 1;
            else {
                char state_path[SYNAPSE_PATH_MAX];
                raw[0] = '\0';
                if (snprintf(state_path, sizeof(state_path), "%s/%s/status", base, entry->d_name) <
                    (int)sizeof(state_path))
                    read_bounded(state_path, raw, sizeof(raw));
                if (raw[0]) *ac_online = (strcmp(raw, "off-line") == 0) ? 0 : 1;
            }
        }
    }
    closedir(dir);
}

int continuity_device_probe(continuity_device *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->battery_percent = -1;
    out->ac_online = -1;
    out->reported_at = (uint64_t)time(NULL);

    if (gethostname(out->hostname, sizeof(out->hostname)) != 0)
        snprintf(out->hostname, sizeof(out->hostname), "%s", "unknown");

    /* The release document lives in /usr/lib/os-release on a merged-usr
     * system and in /etc/os-release otherwise; the first readable one wins. */
    char release[4096];
    if (read_bounded("/usr/lib/os-release", release, sizeof(release)) != 0)
        read_bounded("/etc/os-release", release, sizeof(release));
    if (release[0]) {
        take_key(release, "PRETTY_NAME", out->os, sizeof(out->os));
        take_key(release, "VERSION_ID", out->os_version, sizeof(out->os_version));
    }

    struct utsname uts;
    if (uname(&uts) == 0) {
        copy_field(out->kernel, sizeof(out->kernel), uts.release);
        copy_field(out->arch, sizeof(out->arch), uts.machine);
    }

    char uptime[64];
    if (read_bounded("/proc/uptime", uptime, sizeof(uptime)) == 0)
        out->uptime_seconds = (uint64_t)strtoull(uptime, NULL, 10);

    char meminfo[1024];
    if (read_bounded("/proc/meminfo", meminfo, sizeof(meminfo)) == 0) {
        take_number(meminfo, "MemTotal", &out->mem_total_kb);
        take_number(meminfo, "MemAvailable", &out->mem_available_kb);
    }

    probe_power(&out->battery_percent, out->battery_status, sizeof(out->battery_status),
                &out->ac_online);

    /* A report always carries the identity of the machine it describes, so a
     * receiver can key it without trusting a hostname. */
    if (continuity_machine_identity(out->peer, sizeof(out->peer)) != 0)
        snprintf(out->peer, sizeof(out->peer), "%s", "peer-unknown");

    /* Self-reported and never attested: the native transport is
     * unauthenticated until pairing lands, so a machine cannot earn trust by
     * declaring fields about itself. */
    out->origin_proven = false;
    snprintf(out->trust, sizeof(out->trust), "%s", "unattested");
    return 0;
}

/* Serialise a report as the wire document that travels under
 * application/x-synapse-device+v1. A value that was not observed is omitted
 * rather than replaced by a placeholder, so the receiver never stores a
 * fabricated field. */
int continuity_device_report_write(const continuity_device *device, char *out, size_t cap) {
    if (!device || !out || cap == 0) return -1;
    out[0] = '\0';
    char *mem = NULL;
    size_t mem_len = 0;
    FILE *body = open_memstream(&mem, &mem_len);
    if (!body) return -1;
    fputc('{', body);
    synapse_json_string(body, "schema");
    fputc(':', body);
    synapse_json_string(body, SYNAPSE_DEVICE_SCHEMA);
    fputc(',', body);
    synapse_json_string(body, "peer");
    fputc(':', body);
    synapse_json_string(body, device->peer);
    fputc(',', body);
    synapse_json_string(body, "hostname");
    fputc(':', body);
    synapse_json_string(body, device->hostname);
    if (device->os[0]) {
        fputc(',', body);
        synapse_json_string(body, "os");
        fputc(':', body);
        synapse_json_string(body, device->os);
    }
    if (device->os_version[0]) {
        fputc(',', body);
        synapse_json_string(body, "osVersion");
        fputc(':', body);
        synapse_json_string(body, device->os_version);
    }
    if (device->kernel[0]) {
        fputc(',', body);
        synapse_json_string(body, "kernel");
        fputc(':', body);
        synapse_json_string(body, device->kernel);
    }
    if (device->arch[0]) {
        fputc(',', body);
        synapse_json_string(body, "arch");
        fputc(':', body);
        synapse_json_string(body, device->arch);
    }
    if (device->battery_percent >= 0)
        fprintf(body, ",\"batteryPercent\":%d", device->battery_percent);
    if (device->battery_status[0]) {
        fputc(',', body);
        synapse_json_string(body, "batteryStatus");
        fputc(':', body);
        synapse_json_string(body, device->battery_status);
    }
    if (device->ac_online >= 0)
        fprintf(body, ",\"acOnline\":%s", device->ac_online ? "true" : "false");
    fprintf(body, ",\"uptimeSeconds\":%llu", (unsigned long long)device->uptime_seconds);
    if (device->mem_total_kb)
        fprintf(body, ",\"memTotalKb\":%llu", (unsigned long long)device->mem_total_kb);
    if (device->mem_available_kb)
        fprintf(body, ",\"memAvailableKb\":%llu", (unsigned long long)device->mem_available_kb);
    fprintf(body, ",\"reportedAt\":%llu", (unsigned long long)device->reported_at);
    fputs(",\"originProven\":false,\"trust\":\"unattested\"}\n", body);
    if (fclose(body) != 0 || !mem) {
        free(mem);
        return -1;
    }
    int rc = 0;
    if (mem_len >= cap) rc = -1;
    else {
        memcpy(out, mem, mem_len);
        out[mem_len] = '\0';
    }
    free(mem);
    return rc;
}

/* Build a report from the document a peer sent. Only the fields a peer chose
 * to state are filled; an absent field stays absent instead of being guessed,
 * and every value stays untrusted display data. */
int continuity_device_report_parse(const char *doc, size_t len, continuity_device *out) {
    if (!doc || !out || len == 0) return -1;
    memset(out, 0, sizeof(*out));
    out->battery_percent = -1;
    out->ac_online = -1;
    const uint8_t *bytes = (const uint8_t *)doc;
    char schema[CONTINUITY_OS_LEN + 32];
    if (continuity_scan_string(bytes, len, "schema", schema, sizeof(schema)) != 0) return -1;
    if (strcmp(schema, SYNAPSE_DEVICE_SCHEMA) != 0) return -1;
    if (continuity_scan_string(bytes, len, "peer", out->peer, sizeof(out->peer)) != 0) return -1;
    /* The identifier inside a report is informational and stays subject to the
     * character-safety filter only. It is not authoritative: the receiver keys
     * the record by the identity the transport declared, so a report cannot
     * choose which peer it is stored under, and a rig that names a stand-in on
     * the handshake carries that same stand-in here. */
    if (!continuity_peer_id_valid(out->peer)) return -1;
    /* Optional fields: an absent key is tolerated, a malformed document is
     * not. The scanner returns -1 for both, so the key's presence decides. */
#define SCAN_OPTIONAL(key, field)                                                       \
    do {                                                                                \
        if (continuity_scan_string(bytes, len, key, field, sizeof(field)) != 0) {       \
            char probe[64];                                                             \
            if (snprintf(probe, sizeof(probe), "\"%s\":", key) < (int)sizeof(probe) &&  \
                strstr(doc, probe) == NULL)                                             \
                field[0] = '\0';                                                        \
            else return -1;                                                             \
        }                                                                               \
    } while (0)
    SCAN_OPTIONAL("hostname", out->hostname);
    SCAN_OPTIONAL("os", out->os);
    SCAN_OPTIONAL("osVersion", out->os_version);
    SCAN_OPTIONAL("kernel", out->kernel);
    SCAN_OPTIONAL("arch", out->arch);
    SCAN_OPTIONAL("batteryStatus", out->battery_status);
#undef SCAN_OPTIONAL
    {
        /* The writer emits these unquoted, so they need the literal scanner
         * rather than the string one: the string scanner requires a quote and
         * would skip every number in the document without any error raised. */
        char raw[32];
        if (continuity_scan_number(bytes, len, "batteryPercent", raw, sizeof(raw)) == 0)
            out->battery_percent = (strcmp(raw, "null") == 0) ? -1 : (int)strtol(raw, NULL, 10);
        if (continuity_scan_number(bytes, len, "acOnline", raw, sizeof(raw)) == 0) {
            if (strcmp(raw, "true") == 0) out->ac_online = 1;
            else if (strcmp(raw, "false") == 0) out->ac_online = 0;
            else out->ac_online = -1;
        }
        if (continuity_scan_number(bytes, len, "uptimeSeconds", raw, sizeof(raw)) == 0)
            out->uptime_seconds = (uint64_t)strtoull(raw, NULL, 10);
        if (continuity_scan_number(bytes, len, "memTotalKb", raw, sizeof(raw)) == 0)
            out->mem_total_kb = (uint64_t)strtoull(raw, NULL, 10);
        if (continuity_scan_number(bytes, len, "memAvailableKb", raw, sizeof(raw)) == 0)
            out->mem_available_kb = (uint64_t)strtoull(raw, NULL, 10);
        if (continuity_scan_number(bytes, len, "reportedAt", raw, sizeof(raw)) == 0)
            out->reported_at = (uint64_t)strtoull(raw, NULL, 10);
    }
    /* Origin honesty comes from the transport, never from the document: a peer
     * cannot attest itself by writing fields into its own report. */
    out->origin_proven = false;
    snprintf(out->trust, sizeof(out->trust), "%s", "unattested");
    return 0;
}
