// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <synapse/core.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ROUTE_MAX_PLANS 16U
#define ROUTE_MAX_LEASES 32U
#define PLAN_TTL_SECONDS 300U

static continuity_plan g_plans[ROUTE_MAX_PLANS];
static size_t g_plan_count = 0;
static continuity_lease g_leases[ROUTE_MAX_LEASES];
static size_t g_lease_count = 0;
static uint64_t g_plan_counter = 0;

static char g_state_path[SYNAPSE_PATH_MAX];
static bool g_state_path_set = false;

void continuity_route_set_state_path(const char *path) {
    if (path && *path) {
        snprintf(g_state_path, sizeof(g_state_path), "%s", path);
        g_state_path_set = true;
    } else {
        g_state_path_set = false;
    }
}

static void seed_plan_counter(void) {
    uint64_t max_id = 0;
    for (size_t i = 0; i < g_plan_count; i++) {
        const char *id = g_plans[i].id;
        const char *s = strstr(id, "plan-");
        if (s) {
            uint64_t v = (uint64_t)strtoull(s + 5, NULL, 10);
            if (v > max_id) max_id = v;
        }
    }
    if (max_id > g_plan_counter) g_plan_counter = max_id;
}

static int load_state(void) {
    if (!g_state_path_set) return 0;
    continuity_state state;
    if (continuity_state_load_or_init(&state, g_state_path) != 0) return -1;
    g_lease_count = 0;
    for (size_t i = 0; i < state.lease_count && i < ROUTE_MAX_LEASES; i++) g_leases[i] = state.leases[i];
    g_lease_count = state.lease_count;
    g_plan_count = 0;
    for (size_t i = 0; i < state.plan_count && i < ROUTE_MAX_PLANS; i++) g_plans[i] = state.plans[i];
    g_plan_count = state.plan_count;
    seed_plan_counter();
    return 0;
}

static int save_state(void) {
    if (!g_state_path_set) return 0;
    continuity_state state;
    if (continuity_state_load_or_init(&state, g_state_path) != 0) return -1;
    state.lease_count = g_lease_count;
    for (size_t i = 0; i < g_lease_count; i++) state.leases[i] = g_leases[i];
    state.plan_count = g_plan_count;
    for (size_t i = 0; i < g_plan_count; i++) state.plans[i] = g_plans[i];
    /* Every accepted change must advance the document revision; otherwise a
     * concurrent writer could overwrite it without any stale-revision signal. */
    if (continuity_state_bump_revision(&state) != 0) return -1;
    return continuity_state_save(&state, g_state_path);
}

static bool valid_direction(const char *direction) {
    return direction && (strcmp(direction, "push") == 0 || strcmp(direction, "pull") == 0);
}

static bool lease_conflict(const char *peer, const char *capability, const char *adapter, const char *direction) {
    for (size_t i = 0; i < g_lease_count; i++) {
        if (strcmp(g_leases[i].peer_id, peer) == 0 && strcmp(g_leases[i].capability, capability) == 0 &&
            strcmp(g_leases[i].direction, direction) == 0 && strcmp(g_leases[i].adapter, adapter) != 0) {
            return true;
        }
    }
    return false;
}

static continuity_plan *find_plan(const char *plan_id) {
    for (size_t i = 0; i < g_plan_count; i++)
        if (strcmp(g_plans[i].id, plan_id) == 0) return &g_plans[i];
    return NULL;
}

static int route_plan_core(const char *peer, const char *capability, const char *adapter, const char *direction,
                            bool origin_proven, continuity_plan *out) {
    if (!out) return -1;
    if (!peer || !*peer || !capability || !*capability || !adapter || !*adapter || !valid_direction(direction)) return -1;
    if (g_plan_count >= ROUTE_MAX_PLANS) return -1;

    continuity_plan *plan = &g_plans[g_plan_count++];
    snprintf(plan->id, sizeof(plan->id), "plan-%llu", (unsigned long long)(++g_plan_counter));
    snprintf(plan->peer, sizeof(plan->peer), "%s", peer);
    snprintf(plan->capability, sizeof(plan->capability), "%s", capability);
    snprintf(plan->adapter, sizeof(plan->adapter), "%s", adapter);
    snprintf(plan->direction, sizeof(plan->direction), "%s", direction);
    plan->origin_proven = origin_proven;
    plan->revision = 0;
    plan->applied = false;
    plan->expires_at = (uint64_t)time(NULL) + PLAN_TTL_SECONDS;
    *out = *plan;
    return 0;
}

static int route_apply_core(const char *plan_id, uint64_t revision, continuity_plan *out) {
    continuity_plan *plan = find_plan(plan_id);
    if (!plan) return -1;
    if (plan->expires_at != 0 && (uint64_t)time(NULL) >= plan->expires_at) return -1; /* expired */
    if (plan->revision != revision) return -1;      /* stale revision fail closed */
    if (plan->applied) return -1;                    /* already applied */
    if (lease_conflict(plan->peer, plan->capability, plan->adapter, plan->direction)) return -1; /* conflict */
    if (g_lease_count >= ROUTE_MAX_LEASES) return -1;

    continuity_lease *lease = &g_leases[g_lease_count++];
    snprintf(lease->peer_id, sizeof(lease->peer_id), "%s", plan->peer);
    snprintf(lease->capability, sizeof(lease->capability), "%s", plan->capability);
    snprintf(lease->adapter, sizeof(lease->adapter), "%s", plan->adapter);
    snprintf(lease->direction, sizeof(lease->direction), "%s", plan->direction);
    lease->origin_proven = plan->origin_proven;
    lease->revision = plan->revision + 1;
    plan->applied = true;
    plan->revision = lease->revision;
    if (out) *out = *plan;
    return 0;
}

static int route_rollback_core(const char *plan_id) {
    continuity_plan *plan = find_plan(plan_id);
    if (!plan) return -1;
    size_t index = (size_t)(plan - g_plans);
    if (plan->applied) {
        for (size_t i = 0; i < g_lease_count; i++) {
            if (strcmp(g_leases[i].peer_id, plan->peer) == 0 && strcmp(g_leases[i].capability, plan->capability) == 0 &&
                strcmp(g_leases[i].adapter, plan->adapter) == 0 && strcmp(g_leases[i].direction, plan->direction) == 0) {
                memmove(&g_leases[i], &g_leases[i + 1], (g_lease_count - i - 1) * sizeof(continuity_lease));
                g_lease_count--;
                break;
            }
        }
        plan->applied = false;
    }
    memmove(&g_plans[index], &g_plans[index + 1], (g_plan_count - index - 1) * sizeof(continuity_plan));
    g_plan_count--;
    return 0;
}

int continuity_route_plan(const char *peer, const char *capability, const char *adapter, const char *direction,
                          bool origin_proven, continuity_plan *out) {
    if (load_state() != 0) return -1;
    int result = route_plan_core(peer, capability, adapter, direction, origin_proven, out);
    if (result == 0 && save_state() != 0) return -1;
    return result;
}

int continuity_route_apply(const char *plan_id, uint64_t revision, continuity_plan *out) {
    if (load_state() != 0) return -1;
    int result = route_apply_core(plan_id, revision, out);
    if (result == 0 && save_state() != 0) return -1;
    return result;
}

int continuity_route_rollback(const char *plan_id) {
    if (load_state() != 0) return -1;
    int result = route_rollback_core(plan_id);
    if (result == 0 && save_state() != 0) return -1;
    return result;
}

int continuity_print_routes_model(output_format format) {
    if (g_state_path_set && load_state() != 0) return -1;
    if (format == OUTPUT_JSON) {
        fputs("{\"schema\":\"synapse.continuity.leases/v1\",\"leases\":[", stdout);
        for (size_t i = 0; i < g_lease_count; i++) {
            if (i) fputc(',', stdout);
            printf("{\"peer\":\"%s\",\"capability\":\"%s\",\"adapter\":\"%s\",\"direction\":\"%s\","
                   "\"originProven\":%s,\"revision\":%llu}",
                   g_leases[i].peer_id, g_leases[i].capability, g_leases[i].adapter, g_leases[i].direction,
                   g_leases[i].origin_proven ? "true" : "false", (unsigned long long)g_leases[i].revision);
        }
        fputs("]}\n", stdout);
        return 0;
    }
    printf("leases: %zu\n", g_lease_count);
    for (size_t i = 0; i < g_lease_count; i++)
        printf("  %s %s %s %s %s rev=%llu\n", g_leases[i].peer_id, g_leases[i].capability, g_leases[i].adapter,
               g_leases[i].direction, g_leases[i].origin_proven ? "proven" : "manual",
               (unsigned long long)g_leases[i].revision);
    return 0;
}

int continuity_print_plan(const continuity_plan *plan, output_format format) {
    if (!plan) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.plan/v1\",\"id\":\"%s\",\"peer\":\"%s\",\"capability\":\"%s\","
               "\"adapter\":\"%s\",\"direction\":\"%s\",\"originProven\":%s,\"revision\":%llu,\"applied\":%s}\n",
               plan->id, plan->peer, plan->capability, plan->adapter, plan->direction,
               plan->origin_proven ? "true" : "false", (unsigned long long)plan->revision,
               plan->applied ? "true" : "false");
        return 0;
    }
    printf("plan: %s\n", plan->id);
    printf("peer: %s\ncapability: %s\nadapter: %s\ndirection: %s\n", plan->peer, plan->capability, plan->adapter, plan->direction);
    printf("origin: %s\nrevision: %llu\napplied: %s\n", plan->origin_proven ? "proven" : "manual",
           (unsigned long long)plan->revision, plan->applied ? "yes" : "no");
    return 0;
}

int continuity_route_scenario(continuity_route_report *report) {
    if (!report) return -1;
    memset(report, 0, sizeof(*report));
    g_plan_count = 0;
    g_lease_count = 0;
    g_plan_counter = 0;

    continuity_plan plan;
    if (route_plan_core("loopback", "clipboard.text.push/v1", "clipboard-wayland", "push", true, &plan) != 0)
        return -1;
    report->applied = route_apply_core(plan.id, 0, &plan) == 0;

    continuity_plan conflict_plan;
    if (route_plan_core("loopback", "clipboard.text.push/v1", "kdeconnect", "push", true, &conflict_plan) != 0)
        return -1;
    report->conflict_denied = route_apply_core(conflict_plan.id, 0, &conflict_plan) != 0;

    report->stale_denied = route_apply_core(plan.id, 0, &plan) != 0; /* revision is now 1 */

    report->rollback_ok = route_rollback_core(plan.id) == 0;
    report->leases_after = g_lease_count;
    return 0;
}

int continuity_print_route_scenario(const continuity_route_report *report, output_format format) {
    if (!report) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.route-scenario/v1\","
               "\"applied\":%s,\"conflictDenied\":%s,\"staleDenied\":%s,\"rollbackOk\":%s,\"leasesAfter\":%llu}\n",
               report->applied ? "true" : "false", report->conflict_denied ? "true" : "false",
               report->stale_denied ? "true" : "false", report->rollback_ok ? "true" : "false",
               (unsigned long long)report->leases_after);
        return 0;
    }
    printf("applied: %s\n", report->applied ? "yes" : "no");
    printf("conflict denied: %s\n", report->conflict_denied ? "yes" : "no");
    printf("stale denied: %s\n", report->stale_denied ? "yes" : "no");
    printf("rollback: %s\n", report->rollback_ok ? "ok" : "failed");
    printf("leases after rollback: %llu\n", (unsigned long long)report->leases_after);
    return 0;
}
