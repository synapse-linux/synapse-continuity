// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <avahi-client/client.h>
#include <avahi-client/publish.h>
#include <avahi-common/error.h>
#include <avahi-common/simple-watch.h>
#include <avahi-common/timeval.h>

#define NADVERTISE_SERVICE_TYPE "_synapse-continuity._tcp"

/* Which stage of an advertisement failed last, so a broker can report why a
 * peer is not discoverable instead of printing a bare false. */
static char g_adv_reason[64] = "none";

static void adv_reason(const char *reason) {
    snprintf(g_adv_reason, sizeof(g_adv_reason), "%s", reason);
}

static void adv_reason_avahi(AvahiClient *client) {
    int err = client ? avahi_client_errno(client) : 0;
    /* avahi_strerror() yields a human sentence; keep the stable code and a
     * short prefix so the reason stays a machine identifier. */
    const char *text = client ? avahi_strerror(err) : "no-client";
    snprintf(g_adv_reason, sizeof(g_adv_reason), "avahi-err-%d-%.40s", err < 0 ? -err : err, text ? text : "unknown");
}

const char *continuity_native_advertise_last_reason(void) {
    return g_adv_reason;
}
#define NADVERTISE_DEFAULT_WINDOW_SEC 4
#define NADVERTISE_STARTUP_WAIT_MS 2000
#define NADVERTISE_POLL_STEP_MS 100
#define NADVERTISE_MIN_WINDOW_SEC 1
#define NADVERTISE_MAX_WINDOW_SEC 60
/* A withdrawn or failed publication is re-established on a bounded interval.
 * Retrying faster than this would turn a name conflict into a busy loop, and
 * retrying never at all was the gap this closes: a committed group that the
 * server later withdrew used to leave a broker reporting advertised:true while
 * nothing was reachable on the network interface. */
#define NADVERTISE_REPUBLISH_INTERVAL_SEC 3

typedef struct {
    bool committed;
    bool failed;
    /* The live handle carries what it takes to re-establish the publication.
     * The one-shot window probe leaves these empty and never republishes. */
    AvahiSimplePoll *sp;
    AvahiClient *client;
    AvahiEntryGroup *group;
    uint16_t port;
    char identity[CONTINUITY_PEER_ID_LEN];
    bool client_dead;
    bool need_republish;
    bool have_attempt;
    uint32_t attempts;
    struct timespec next_attempt;
    char reason[64];
} adv_ctx;

static void adv_ctx_reason(adv_ctx *ctx, const char *reason) {
    if (!ctx) return;
    snprintf(ctx->reason, sizeof(ctx->reason), "%s", reason ? reason : "none");
}

static void adv_ctx_reason_avahi(AvahiClient *client, adv_ctx *ctx) {
    int err = client ? avahi_client_errno(client) : 0;
    const char *text = client ? avahi_strerror(err) : "no-client";
    /* Keep the stable code plus a short prefix so the reason stays a machine
     * identifier rather than a sentence. */
    char buf[64];
    snprintf(buf, sizeof(buf), "avahi-err-%d-%.40s", err < 0 ? -err : err, text ? text : "unknown");
    adv_ctx_reason(ctx, buf);
}

static void group_cb(AvahiEntryGroup *g, AvahiEntryGroupState state, void *userdata) {
    (void)g;
    adv_ctx *ctx = (adv_ctx *)userdata;
    if (state == AVAHI_ENTRY_GROUP_ESTABLISHED) {
        ctx->committed = true;
        ctx->failed = false;
        ctx->need_republish = false;
        adv_ctx_reason(ctx, "advertised");
    } else if (state == AVAHI_ENTRY_GROUP_FAILURE) {
        /* A failure is not a note on a previous success: the publication is
         * gone, so the reported state must go with it. */
        ctx->failed = true;
        ctx->committed = false;
        ctx->need_republish = true;
        adv_ctx_reason(ctx, "group-failed");
    } else if (state == AVAHI_ENTRY_GROUP_COLLISION) {
        /* The entries have been withdrawn by a name conflict. This is not a
         * note on a previous success: the publication is gone, so the reported
         * state must go with it and the group must be rebuilt. */
        ctx->committed = false;
        ctx->need_republish = true;
        adv_ctx_reason(ctx, "entry-collision");
    } else if (state == AVAHI_ENTRY_GROUP_REGISTERING && ctx->committed) {
        /* A live group that is re-registering after an avahi-daemon event has
         * not proved the publication yet. Treat it as unpublished until the
         * established callback says otherwise. */
        ctx->committed = false;
        ctx->need_republish = true;
        adv_ctx_reason(ctx, "re-registering");
    }
}

/* The client callback is where an avahi-daemon restart and a name conflict
 * become visible. avahi requires the entry group to be released in these
 * states and re-created once the client is running again, so the publication
 * can survive the event instead of being reported as permanently committed. */
static void client_cb(AvahiClient *client, AvahiClientState state, void *userdata) {
    adv_ctx *ctx = (adv_ctx *)userdata;
    switch (state) {
    case AVAHI_CLIENT_S_COLLISION:
    case AVAHI_CLIENT_S_REGISTERING:
        if (ctx->group) {
            avahi_entry_group_free(ctx->group);
            ctx->group = NULL;
        }
        ctx->committed = false;
        ctx->need_republish = true;
        adv_ctx_reason(ctx, (state == AVAHI_CLIENT_S_COLLISION) ? "name-collision" : "re-registering");
        break;
    case AVAHI_CLIENT_S_RUNNING:
        if (!ctx->group) ctx->need_republish = true;
        break;
    case AVAHI_CLIENT_FAILURE:
        ctx->client_dead = true;
        ctx->committed = false;
        ctx->failed = true;
        ctx->need_republish = true;
        adv_ctx_reason_avahi(client, ctx);
        break;
    default:
        break;
    }
}

static int publish_group(AvahiEntryGroup *group, uint16_t port, const char *identity) {
    /* The TXT record carries the stable Synapse peer identity. A hostname is
     * display data and is never used as identity, so a peer stays the same peer
     * across mDNS name conflicts, renames and reboots. */
    char id_txt[CONTINUITY_PEER_ID_LEN + 8];
    char version_txt[32];
    snprintf(id_txt, sizeof(id_txt), "%s%s", CONTINUITY_TXT_ID, identity);
    snprintf(version_txt, sizeof(version_txt), "%s%u", CONTINUITY_TXT_VERSION, CONTINUITY_IPC_VERSION);
    return avahi_entry_group_add_service(group, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC, 0,
                                         "synapse-continuity", NADVERTISE_SERVICE_TYPE, NULL, NULL, port,
                                         "synapse=1", id_txt, version_txt, NULL);
}

int continuity_native_advertise_window(continuity_native_advertise_report *out, uint16_t port, int seconds) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (port == 0) {
        snprintf(out->reason, sizeof(out->reason), "%s", "no-port");
        return 0;
    }
    if (seconds < NADVERTISE_MIN_WINDOW_SEC || seconds > NADVERTISE_MAX_WINDOW_SEC) seconds = NADVERTISE_DEFAULT_WINDOW_SEC;
    snprintf(out->reason, sizeof(out->reason), "%s", "disabled");

    char identity[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(identity, sizeof(identity)) != 0) {
        snprintf(out->reason, sizeof(out->reason), "%s", "no-identity");
        return 0;
    }

    adv_ctx ctx = {false, false, NULL, NULL, NULL, 0, {0}, false, false, false, 0, {0}, {0}};
    AvahiSimplePoll *sp = avahi_simple_poll_new();
    if (!sp) return 0;
    AvahiClient *client = avahi_client_new(avahi_simple_poll_get(sp), 0, NULL, NULL, NULL);
    if (!client) {
        avahi_simple_poll_free(sp);
        return 0;
    }
    /* The window call is synchronous and frees the group before returning, so
     * the callback context may live on the stack here. */
    AvahiEntryGroup *group = avahi_entry_group_new(client, group_cb, &ctx);
    if (!group) {
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        return 0;
    }
    if (publish_group(group, port, identity) < 0 || avahi_entry_group_commit(group) < 0) {
        snprintf(out->reason, sizeof(out->reason), "%s", "commit-failed");
        avahi_entry_group_free(group);
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        return 0;
    }

    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += seconds;
    for (;;) {
        (void)avahi_simple_poll_iterate(sp, 100);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > deadline.tv_sec) break;
        if (ctx.committed || ctx.failed) break;
    }

    out->committed = ctx.committed;
    out->port = port;
    snprintf(out->reason, sizeof(out->reason), "%s", ctx.committed ? "advertised" : "timeout");

    avahi_entry_group_free(group);
    avahi_client_free(client);
    avahi_simple_poll_free(sp);
    return 0;
}

int continuity_native_advertise_port(continuity_native_advertise_report *out, uint16_t port) {
    return continuity_native_advertise_window(out, port, NADVERTISE_DEFAULT_WINDOW_SEC);
}

int continuity_native_advertise(continuity_native_advertise_report *out) {
    if (!out) return -1;
    return continuity_native_advertise_port(out, 0);
}

int continuity_native_advertise_start(continuity_native_advertise_handle *h, uint16_t port) {
    if (!h) return -1;
    memset(h, 0, sizeof(*h));
    if (port == 0) return -1;

    char identity[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(identity, sizeof(identity)) != 0) { adv_reason("no-identity"); return -1; }

    adv_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) { adv_reason("no-memory"); return -1; }
    ctx->port = port;
    snprintf(ctx->identity, sizeof(ctx->identity), "%s", identity);
    adv_ctx_reason(ctx, "pending");
    AvahiSimplePoll *sp = avahi_simple_poll_new();
    if (!sp) { adv_reason("no-poll"); free(ctx); return -1; }
    ctx->sp = sp;
    AvahiClient *client = avahi_client_new(avahi_simple_poll_get(sp), 0, client_cb, ctx, NULL);
    if (!client) {
        adv_reason("no-client");
        avahi_simple_poll_free(sp);
        free(ctx);
        return -1;
    }
    ctx->client = client;
    AvahiEntryGroup *group = avahi_entry_group_new(client, group_cb, ctx);
    if (!group) {
        adv_reason("no-group");
        avahi_client_free(client);
        avahi_simple_poll_free(sp);
        free(ctx);
        return -1;
    }
    ctx->group = group;
    /* A publish or commit failure at startup is not a reason to give up on the
     * advertisement forever. The common cause is a local name collision - a
     * previous broker whose registration the server has not forgotten, or a
     * second broker on this machine - and that condition disappears on its
     * own. Tear down only the group, which is what the failed attempt
     * invalidated, and keep the client and the poll alive so the daemon loop
     * can retry on a bounded interval. The startup report still says
     * advertised:false with the reason, because it is not published yet. */
    bool startup_attempt_ok = true;
    if (publish_group(group, port, identity) < 0) {
        adv_reason_avahi(client);
        adv_ctx_reason_avahi(client, ctx);
        avahi_entry_group_free(group);
        ctx->group = NULL;
        ctx->need_republish = true;
        startup_attempt_ok = false;
    } else if (avahi_entry_group_commit(group) < 0) {
        adv_reason_avahi(client);
        adv_ctx_reason_avahi(client, ctx);
        avahi_entry_group_free(group);
        ctx->group = NULL;
        ctx->need_republish = true;
        startup_attempt_ok = false;
    }

    if (startup_attempt_ok) {
        /* The commit resolves asynchronously over the avahi client socket. Give
         * the startup report a bounded, honest chance to observe it, then keep
         * the handle alive so the daemon loop can follow later state changes
         * such as a group failure or an avahi-daemon restart. */
        for (int waited = 0; waited < NADVERTISE_STARTUP_WAIT_MS; waited += NADVERTISE_POLL_STEP_MS) {
            (void)avahi_simple_poll_iterate(sp, NADVERTISE_POLL_STEP_MS);
            if (ctx->committed || ctx->failed) break;
        }
    }

    h->sp = sp;
    h->client = client;
    h->group = ctx->group;
    h->ctx = ctx;
    h->committed = ctx->committed;
    if (!ctx->committed) {
        if (ctx->failed) adv_reason("group-failed");
        else adv_reason_avahi(client);
    }
    return 0;
}

/* Re-establish a publication the server withdrew or failed. The entry group is
 * rebuilt on the same client while the client is still usable, and the client
 * itself is rebuilt when avahi reported a failure, which is what an
 * avahi-daemon restart looks like from a client. A new group commits
 * asynchronously, so this only starts the attempt; the established callback is
 * what puts the state back. */
static void adv_reestablish(adv_ctx *ctx) {
    if (!ctx || !ctx->sp) return;

    if (ctx->client_dead || !ctx->client) {
        if (ctx->group) {
            avahi_entry_group_free(ctx->group);
            ctx->group = NULL;
        }
        if (ctx->client) {
            avahi_client_free(ctx->client);
            ctx->client = NULL;
        }
        int error = 0;
        ctx->client = avahi_client_new(avahi_simple_poll_get(ctx->sp), 0, client_cb, ctx, &error);
        ctx->client_dead = false;
        if (!ctx->client) {
            char buf[64];
            const char *text = avahi_strerror(error);
            snprintf(buf, sizeof(buf), "avahi-err-%d-%.40s", error < 0 ? -error : error,
                     text ? text : "unknown");
            adv_ctx_reason(ctx, buf);
            return;
        }
    }

    if (!ctx->group) {
        ctx->group = avahi_entry_group_new(ctx->client, group_cb, ctx);
        if (!ctx->group) {
            adv_ctx_reason(ctx, "no-group");
            return;
        }
    }
    if (publish_group(ctx->group, ctx->port, ctx->identity) < 0) {
        adv_ctx_reason_avahi(ctx->client, ctx);
        avahi_entry_group_free(ctx->group);
        ctx->group = NULL;
        return;
    }
    if (avahi_entry_group_commit(ctx->group) < 0) {
        adv_ctx_reason_avahi(ctx->client, ctx);
        avahi_entry_group_free(ctx->group);
        ctx->group = NULL;
        return;
    }
    adv_ctx_reason(ctx, "republishing");
}

static bool adv_time_reached(const struct timespec *deadline, const struct timespec *now) {
    if (deadline->tv_sec == 0) return true;
    if (now->tv_sec < deadline->tv_sec) return false;
    if (now->tv_sec > deadline->tv_sec) return true;
    return now->tv_nsec >= deadline->tv_nsec;
}

static void adv_schedule_next(adv_ctx *ctx, const struct timespec *now) {
    ctx->next_attempt = *now;
    ctx->next_attempt.tv_sec += NADVERTISE_REPUBLISH_INTERVAL_SEC;
    ctx->have_attempt = true;
    ctx->attempts++;
}

bool continuity_native_advertise_handle_state(const continuity_native_advertise_handle *h,
                                             bool *committed_out, uint32_t *attempts_out,
                                             char *reason, size_t reason_cap) {
    if (!h || !h->ctx || !committed_out || !reason || reason_cap == 0) return false;
    const adv_ctx *ctx = (const adv_ctx *)h->ctx;
    *committed_out = ctx->committed && !ctx->failed;
    if (attempts_out) *attempts_out = ctx->attempts;
    snprintf(reason, reason_cap, "%s", ctx->reason[0] ? ctx->reason : "none");
    return true;
}

int continuity_native_advertise_iterate(continuity_native_advertise_handle *h) {
    if (!h || !h->sp) return -1;
    /* Serve the client connection without ever blocking the daemon loop. The
     * advertisement must observe group failures and an avahi-daemon restart,
     * which only happens while this socket is drained. */
    int rc = avahi_simple_poll_iterate((AvahiSimplePoll *)h->sp, 0);
    adv_ctx *ctx = (adv_ctx *)h->ctx;
    if (ctx) {
        if (!ctx->committed && ctx->port) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (!ctx->have_attempt || adv_time_reached(&ctx->next_attempt, &now)) {
                if (ctx->need_republish || ctx->failed || ctx->client_dead || !ctx->group) {
                    ctx->need_republish = false;
                    adv_reestablish(ctx);
                }
                adv_schedule_next(ctx, &now);
            }
        }
        /* Keep the reported state live: a later group failure or an
         * avahi-daemon restart must be visible to the daemon. */
        h->committed = ctx->committed && !ctx->failed;
    }
    return rc;
}


void continuity_native_advertise_stop(continuity_native_advertise_handle *h) {
    if (!h) return;
    /* The context holds the authoritative resources, because a re-establishment
     * replaces the client and the entry group while the handle is alive. Free
     * in callback-safe order: the group refers to the client, and the callback
     * keeps a pointer to the context until both are gone. */
    adv_ctx *ctx = (adv_ctx *)h->ctx;
    void *group = ctx ? (void *)ctx->group : h->group;
    void *client = ctx ? (void *)ctx->client : h->client;
    void *sp = ctx ? (void *)ctx->sp : h->sp;
    if (ctx) {
        ctx->group = NULL;
        ctx->client = NULL;
        ctx->sp = NULL;
    }
    if (group) avahi_entry_group_free((AvahiEntryGroup *)group);
    if (client) avahi_client_free((AvahiClient *)client);
    if (sp) avahi_simple_poll_free((AvahiSimplePoll *)sp);
    if (h->ctx) free(h->ctx);
    memset(h, 0, sizeof(*h));
}

int continuity_print_native_advertise(const continuity_native_advertise_report *out, output_format format) {
    if (!out) return -1;
    /* An advertisement that did not commit is a failed command, not a success
     * with a note. */
    int rc = out->committed ? 0 : 1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.advertise/v1\",\"committed\":%s,\"port\":%u,\"reason\":\"%s\"}\n",
               out->committed ? "true" : "false", (unsigned)out->port, out->reason);
        return rc;
    }
    printf("advertise: %s port=%u (%s)\n", out->committed ? "committed" : "not committed", (unsigned)out->port,
           out->reason);
    return rc;
}
