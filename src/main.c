// SPDX-License-Identifier: MIT
#include "continuity_internal.h"

#include <synapse/core.h>

#include <stdlib.h>
#include <string.h>

static const char *route_arg(int argc, char **argv, int start, const char *key) {
    for (int i = start; i + 1 < argc; i++)
        if (strcmp(argv[i], key) == 0) return argv[i + 1];
    return NULL;
}

static bool route_flag(int argc, char **argv, int start, const char *key) {
    for (int i = start; i < argc; i++)
        if (strcmp(argv[i], key) == 0) return true;
    return false;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        printf("synapse-continuity %s\n", SYNAPSE_CONTINUITY_VERSION);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) {
        if (continuity_selftest() != 0) {
            fputs("synapse-continuity: self-test failed\n", stderr);
            return 2;
        }
        puts("{\"schema\":\"synapse.continuity.selftest/v1\",\"framing\":\"pass\",\"memfd\":\"pass\"}");
        return 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "help") == 0)) {
        continuity_usage(stdout);
        return 0;
    }
    if (argc < 2) {
        continuity_usage(stderr);
        return 2;
    }

    if (strcmp(argv[1], "daemon") == 0) {
        if (argc < 3) {
            fputs("synapse-continuity: daemon requires a command\n", stderr);
            return 2;
        }
        char path[SYNAPSE_PATH_MAX];
        if (continuity_socket_path(path, sizeof(path)) != 0) {
            fputs("synapse-continuity: cannot resolve daemon socket\n", stderr);
            return 2;
        }
        char response[1U * 1024U * 1024U];
        if (continuity_client_request(path, argv[2], response, sizeof(response)) != 0) {
            fputs("synapse-continuity: daemon unavailable\n", stderr);
            return 2;
        }
        fputs(response, stdout);
        return 0;
    }

    if (strcmp(argv[1], "route") == 0) {
        if (argc < 3) {
            fputs("synapse-continuity: route requires a subcommand\n", stderr);
            return 2;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) == 0) {
            continuity_route_set_state_path(state_path);
        } else {
            continuity_route_set_state_path(NULL);
        }
        if (strcmp(argv[2], "list") == 0) return continuity_print_routes_model(OUTPUT_JSON);
        if (strcmp(argv[2], "scenario") == 0) {
            continuity_route_report report;
            if (continuity_route_scenario(&report) != 0) {
                fputs("synapse-continuity: route scenario failed\n", stderr);
                return 2;
            }
            return continuity_print_route_scenario(&report, OUTPUT_JSON);
        }
        if (strcmp(argv[2], "plan") == 0) {
            const char *peer = route_arg(argc, argv, 3, "--peer");
            const char *capability = route_arg(argc, argv, 3, "--capability");
            const char *adapter = route_arg(argc, argv, 3, "--adapter");
            const char *direction = route_arg(argc, argv, 3, "--direction");
            bool origin = route_flag(argc, argv, 3, "--origin-proven");
            if (!peer || !capability || !adapter || !direction) {
                fputs("synapse-continuity: route plan requires --peer --capability --adapter --direction\n", stderr);
                return 2;
            }
            continuity_plan plan;
            if (continuity_route_plan(peer, capability, adapter, direction, origin, &plan) != 0) {
                fputs("synapse-continuity: invalid route plan\n", stderr);
                return 2;
            }
            return continuity_print_plan(&plan, OUTPUT_JSON);
        }
        if (strcmp(argv[2], "apply") == 0) {
            const char *plan_id = route_arg(argc, argv, 3, "--plan");
            const char *revision = route_arg(argc, argv, 3, "--revision");
            if (!plan_id || !revision) {
                fputs("synapse-continuity: route apply requires --plan --revision\n", stderr);
                return 2;
            }
            continuity_plan plan;
            if (continuity_route_apply(plan_id, (uint64_t)strtoull(revision, NULL, 10), &plan) != 0) {
                fputs("synapse-continuity: route apply failed (conflict, stale revision or missing plan)\n", stderr);
                return 2;
            }
            return continuity_print_plan(&plan, OUTPUT_JSON);
        }
        if (strcmp(argv[2], "rollback") == 0) {
            const char *plan_id = route_arg(argc, argv, 3, "--plan");
            if (!plan_id) {
                fputs("synapse-continuity: route rollback requires --plan\n", stderr);
                return 2;
            }
            if (continuity_route_rollback(plan_id) != 0) {
                fputs("synapse-continuity: route rollback failed\n", stderr);
                return 2;
            }
            puts("{\"schema\":\"synapse.continuity.rollback/v1\",\"ok\":true}");
            return 0;
        }
        fputs("synapse-continuity: unknown route subcommand\n", stderr);
        return 2;
    }

    output_format format;
    if (continuity_parse_format(argc, argv, 2, &format) != 0) {
        fputs("synapse-continuity: invalid arguments or output format\n", stderr);
        continuity_usage(stderr);
        return 2;
    }

    if (strcmp(argv[1], "status") == 0 || strcmp(argv[1], "providers") == 0) {
        continuity_inventory inventory;
        continuity_inventory_probe(&inventory);
        return strcmp(argv[1], "status") == 0 ? continuity_print_status(&inventory, format)
                                                : continuity_print_providers(&inventory, format);
    }
    if (strcmp(argv[1], "capabilities") == 0) return continuity_print_capabilities(format);
    if (strcmp(argv[1], "peers") == 0) {
        continuity_peer_discovery peers;
        (void)continuity_peer_discover(&peers);
        char path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(path, sizeof(path)) == 0) {
            continuity_state state;
            if (continuity_state_load_or_init(&state, path) == 0) {
                (void)continuity_state_sync_peers(&state, &peers);
                (void)continuity_state_save(&state, path);
            }
        }
        return continuity_print_peers_discovery(&peers, format);
    }
    if (strcmp(argv[1], "routes") == 0) return continuity_print_routes(format);

    if (strcmp(argv[1], "clipboard") == 0) {
        continuity_clipboard_status status;
        if (continuity_clipboard_probe(&status) != 0) {
            fputs("synapse-continuity: clipboard probe failed\n", stderr);
            return 2;
        }
        return continuity_print_clipboard(&status, format);
    }

    if (strcmp(argv[1], "state") == 0) {
        char path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(path, sizeof(path)) != 0) {
            fputs("synapse-continuity: cannot resolve state path\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, path) != 0) {
            fputs("synapse-continuity: invalid canonical state\n", stderr);
            return 2;
        }
        return continuity_print_state(&state, format);
    }
    if (strcmp(argv[1], "loopback") == 0) {
        continuity_loopback_report report;
        if (continuity_loopback_run(&report) != 0) {
            fputs("synapse-continuity: loopback fixture failed\n", stderr);
            return 2;
        }
        return continuity_print_loopback(&report, format);
    }

    fputs("synapse-continuity: unknown read-only command\n", stderr);
    continuity_usage(stderr);
    return 2;
}
