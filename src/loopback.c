// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>

#define LOOPBACK_ECHO_US 5000000ULL /* 5 s echo window */
#define LOOPBACK_HOP_BUDGET 8U

static uint64_t g_key[2];
static bool g_key_init = false;
static bool g_paused = false;
static bool g_has_last = false;
static uint64_t g_last_hmac[2];
static uint64_t g_last_mono_us = 0;
static uint64_t g_accepted = 0;
static uint64_t g_suppressed = 0;
static uint64_t g_denied = 0;
static uint64_t g_pulls = 0;

static void key_init(void) {
    if (g_key_init) return;
    if (getrandom(g_key, sizeof(g_key), 0) != (ssize_t)sizeof(g_key)) {
        g_key[0] = 0x243F6A8885A308D3ULL;
        g_key[1] = 0x13198A2E03707344ULL;
    }
    g_key_init = true;
}

static uint64_t now_mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
}

static uint64_t keyed_hash(const void *bytes, size_t n, const char *mime) {
    uint64_t h = 14624797870486177703ULL ^ g_key[0];
    for (const unsigned char *p = (const unsigned char *)mime; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    const unsigned char *b = (const unsigned char *)bytes;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)b[i];
        h *= 1099511628211ULL;
        h ^= h >> 32;
    }
    h ^= g_key[1];
    return h;
}

static void event_reject(continuity_event *event, const char *reason) {
    event->denied = true;
    event->deny_reason = reason;
    g_denied++;
}

int continuity_loopback_send(const char *mime_class, const void *bytes, size_t n, bool explicit_user,
                             continuity_event *event) {
    if (!event) return -1;
    memset(event, 0, sizeof(*event));
    snprintf(event->peer_id, sizeof(event->peer_id), "%s", "loopback");
    event->explicit_user = explicit_user;

    if (!mime_class || !*mime_class || strnlen(mime_class, CONTINUITY_LOOPBACK_MIME_LEN) >= CONTINUITY_LOOPBACK_MIME_LEN) {
        event_reject(event, "invalid-mime");
        return 0;
    }
    if (strcmp(mime_class, "secret") == 0) {
        event_reject(event, "secret-denied");
        return 0;
    }
    if (n > CONTINUITY_LOOPBACK_BYTE_LIMIT) {
        event_reject(event, "oversized");
        return 0;
    }
    if (g_paused && !explicit_user) {
        event->denied = false;
        event->deny_reason = "paused";
        g_suppressed++;
        return 0;
    }

    snprintf(event->mime_class, sizeof(event->mime_class), "%s", mime_class);
    event->byte_count = (uint64_t)n;
    event->mono_us = now_mono_us();
    event->hop_budget = LOOPBACK_HOP_BUDGET;
    uint64_t h = keyed_hash(bytes, n, mime_class);
    event->hmac[0] = h;
    event->hmac[1] = h ^ g_key[1];

    if (!explicit_user && g_has_last && g_last_hmac[0] == event->hmac[0] && g_last_hmac[1] == event->hmac[1] &&
        (event->mono_us - g_last_mono_us) <= LOOPBACK_ECHO_US) {
        g_suppressed++;
        return 0; /* suppressed: no new event */
    }

    g_last_hmac[0] = event->hmac[0];
    g_last_hmac[1] = event->hmac[1];
    g_last_mono_us = event->mono_us;
    g_has_last = true;
    g_accepted++;
    return 0;
}

int continuity_loopback_pull(const char *mime_class, void *bytes, size_t cap, size_t *n) {
    (void)mime_class;
    (void)bytes;
    (void)cap;
    if (n) *n = 0;
    g_pulls++;
    return 0;
}

int continuity_loopback_pause(bool enabled) {
    g_paused = enabled;
    return 0;
}

int continuity_loopback_run(continuity_loopback_report *report) {
    if (!report) return -1;
    memset(report, 0, sizeof(*report));
    key_init();
    g_paused = false;
    g_has_last = false;
    g_accepted = 0;
    g_suppressed = 0;
    g_denied = 0;
    g_pulls = 0;

    const continuity_peer peer = {
        .peer_id = "loopback",
        .fingerprint = "test-fingerprint",
        .display = "Loopback",
    };
    const continuity_lease lease = {
        .peer_id = "loopback",
        .capability = "clipboard.text.push/v1",
        .direction = "push",
        .adapter = "clipboard-wayland",
        .origin_proven = true,
        .revision = 1,
    };
    const continuity_route route = {
        .peer_id = "loopback",
        .capability = "clipboard.text.push/v1",
        .direction = "push",
        .adapter = "clipboard-wayland",
    };

    const char hello[] = "hello";
    continuity_event event;
    continuity_loopback_send("text", hello, sizeof(hello) - 1, true, &event);      /* explicit -> accepted */
    continuity_loopback_send("text", hello, sizeof(hello) - 1, false, &event);     /* auto same -> suppressed */
    continuity_loopback_send("text", hello, sizeof(hello) - 1, true, &event);      /* explicit same -> accepted */
    continuity_loopback_send("secret", "pw", 2, false, &event);                    /* secret -> denied */
    continuity_loopback_send("text", "x", CONTINUITY_LOOPBACK_BYTE_LIMIT + 1, false, &event); /* oversized */
    continuity_loopback_pause(true);
    continuity_loopback_send("text", "world", 5, false, &event);                   /* paused auto -> suppressed */
    continuity_loopback_pull("text", NULL, 0, NULL);                               /* pull intent */

    report->accepted = g_accepted;
    report->suppressed = g_suppressed;
    report->denied = g_denied;
    report->pulls = g_pulls;
    report->paused = g_paused;
    snprintf(report->peer_id, sizeof(report->peer_id), "%s", peer.peer_id);
    snprintf(report->fingerprint, sizeof(report->fingerprint), "%s", peer.fingerprint);
    snprintf(report->capability, sizeof(report->capability), "%s", lease.capability);
    snprintf(report->adapter, sizeof(report->adapter), "%s", route.adapter);
    return 0;
}

int continuity_print_loopback(const continuity_loopback_report *report, output_format format) {
    if (!report) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.loopback/v1\","
               "\"peer\":{\"id\":\"%s\",\"fingerprint\":\"%s\"},"
               "\"capability\":\"%s\",\"adapter\":\"%s\","
               "\"accepted\":%llu,\"suppressed\":%llu,\"denied\":%llu,\"pulls\":%llu,\"paused\":%s}\n",
               report->peer_id, report->fingerprint, report->capability, report->adapter,
               (unsigned long long)report->accepted, (unsigned long long)report->suppressed,
               (unsigned long long)report->denied, (unsigned long long)report->pulls,
               report->paused ? "true" : "false");
        return 0;
    }

    printf("loopback peer: %s\n", report->peer_id);
    printf("fingerprint: %s\n", report->fingerprint);
    printf("capability: %s\n", report->capability);
    printf("adapter: %s\n", report->adapter);
    printf("accepted: %llu\n", (unsigned long long)report->accepted);
    printf("suppressed: %llu\n", (unsigned long long)report->suppressed);
    printf("denied: %llu\n", (unsigned long long)report->denied);
    printf("pulls: %llu\n", (unsigned long long)report->pulls);
    printf("paused: %s\n", report->paused ? "yes" : "no");
    return 0;
}
