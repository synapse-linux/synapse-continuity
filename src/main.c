// SPDX-License-Identifier: MIT
#include "continuity_internal.h"

#include <synapse/core.h>

#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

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

    if (strcmp(argv[1], "clipboard") == 0 && argc >= 3 && strcmp(argv[2], "loopback") == 0) {
        continuity_clipboard_loopback_report report;
        if (continuity_clipboard_loopback(&report) != 0) {
            fputs("synapse-continuity: clipboard loopback failed\n", stderr);
            return 2;
        }
        return continuity_print_clipboard_loopback(&report, OUTPUT_JSON);
    }
    if (strcmp(argv[1], "advertise") == 0) {
        continuity_native_advertise_report report;
        (void)continuity_native_advertise(&report);
        return continuity_print_native_advertise(&report, OUTPUT_JSON);
    }
    if (strcmp(argv[1], "transfer") == 0 && argc >= 3 && strcmp(argv[2], "pending") == 0) {
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: transfer pending failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: transfer pending failed\n", stderr);
            return 2;
        }
        printf("{\"schema\":\"synapse.continuity.transfers/v1\",\"count\":%zu,\"transfers\":[", state.transfer_count);
        for (size_t i = 0; i < state.transfer_count; i++) {
            if (i) fputc(',', stdout);
            printf("{\"id\":\"%s\",\"peer\":\"%s\",\"bytes\":%llu,\"path\":\"%s\"}",
                   state.transfers[i].id, state.transfers[i].peer,
                   (unsigned long long)state.transfers[i].bytes, state.transfers[i].path);
        }
        printf("]}\n");
        return 0;
    }
    if (strcmp(argv[1], "transfer") == 0 && argc >= 4 && strcmp(argv[2], "accept") == 0) {
        const char *token = argv[3];
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: transfer accept failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: transfer accept failed\n", stderr);
            return 2;
        }
        continuity_transfer trx;
        if (continuity_state_find_transfer(&state, token, &trx) != 0) {
            fprintf(stderr, "synapse-continuity: unknown transfer %s\n", token);
            return 2;
        }
        fprintf(stderr, "synapse-continuity: accept %llu-byte transfer %s from %s? [y/N]: ",
                (unsigned long long)trx.bytes, token, trx.peer);
        char answer[8];
        if (fgets(answer, sizeof(answer), stdin) == NULL) {
            fputs("synapse-continuity: consent unavailable\n", stderr);
            return 2;
        }
        if (answer[0] != 'y' && answer[0] != 'Y') {
            fputs("synapse-continuity: declined\n", stderr);
            return 2;
        }
        int pfd = -1;
        uint64_t len = 0;
        if (continuity_clipboard_load_file(trx.path, &pfd, &len) != 0) {
            fputs("synapse-continuity: transfer accept load failed\n", stderr);
            return 2;
        }
        continuity_clipboard_status status;
        if (continuity_clipboard_write(trx.mime, pfd, len, &status) != 0) {
            close(pfd);
            fputs("synapse-continuity: transfer accept apply failed\n", stderr);
            return 2;
        }
        close(pfd);
        if (continuity_state_remove_transfer(&state, token) != 0) {
            fputs("synapse-continuity: transfer accept remove failed\n", stderr);
            return 2;
        }
        if (continuity_state_save(&state, state_path) != 0) {
            fputs("synapse-continuity: transfer accept save failed\n", stderr);
            return 2;
        }
        unlink(trx.path);
        printf("{\"schema\":\"synapse.continuity.transfer-accept/v1\",\"id\":\"%s\",\"applied\":true}\n", token);
        return 0;
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "loopback") == 0) {
        continuity_native_transport_loopback_report report;
        if (continuity_native_transport_loopback(&report) != 0) {
            fputs("synapse-continuity: ntransport loopback failed\n", stderr);
            return 2;
        }
        return continuity_print_native_transport_loopback(&report, OUTPUT_JSON);
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "tcploopback") == 0) {
        continuity_native_transport_loopback_report report;
        if (continuity_native_transport_tcp_loopback(&report) != 0) {
            fputs("synapse-continuity: ntransport tcploopback failed\n", stderr);
            return 2;
        }
        return continuity_print_native_transport_tcp_loopback(&report, OUTPUT_JSON);
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "peerloop") == 0) {
        continuity_native_peer_loopback_report report;
        if (continuity_native_peer_loopback(&report) != 0) {
            fputs("synapse-continuity: ntransport peerloop failed\n", stderr);
            return 2;
        }
        return continuity_print_native_peer_loopback(&report, OUTPUT_JSON);
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 5 && strcmp(argv[2], "serve") == 0 && strcmp(argv[3], "--out") == 0) {
        const char *out_path = argv[4];
        int listen_fd = -1;
        uint16_t port = 0;
        if (argc >= 7 && strcmp(argv[5], "--port") == 0) {
            port = (uint16_t)strtoul(argv[6], NULL, 10);
            if (continuity_native_server_start_lan_port(&listen_fd, port) != 0) {
                fputs("synapse-continuity: ntransport serve failed\n", stderr);
                return 2;
            }
        } else {
            if (continuity_native_server_start_lan(&listen_fd, &port) != 0) {
                fputs("synapse-continuity: ntransport serve failed\n", stderr);
                return 2;
            }
        }
        printf("{\"schema\":\"synapse.continuity.peer-serve/v1\",\"port\":%u,\"waiting\":true}\n", (unsigned)port);
        fflush(stdout);
        char peer_out[CONTINUITY_PEER_ID_LEN];
        int pfd = -1;
        uint64_t len = 0;
        if (continuity_native_server_accept(listen_fd, peer_out, sizeof(peer_out), &pfd, &len) != 0) {
            close(listen_fd);
            fputs("synapse-continuity: ntransport serve accept failed\n", stderr);
            return 2;
        }
        close(listen_fd);
        int ofd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (ofd < 0) {
            close(pfd);
            fputs("synapse-continuity: ntransport serve out failed\n", stderr);
            return 2;
        }
        if (lseek(pfd, 0, SEEK_SET) < 0) {
            close(ofd);
            close(pfd);
            fputs("synapse-continuity: ntransport serve read failed\n", stderr);
            return 2;
        }
        uint8_t chunk[4096];
        ssize_t n;
        while ((n = read(pfd, chunk, sizeof(chunk))) > 0) {
            if (write(ofd, chunk, (size_t)n) != n) {
                close(ofd);
                close(pfd);
                fputs("synapse-continuity: ntransport serve write failed\n", stderr);
                return 2;
            }
        }
        close(ofd);
        close(pfd);
        printf("{\"schema\":\"synapse.continuity.peer-serve/v1\",\"port\":%u,\"peer\":\"%s\",\"bytes\":%llu}\n",
               (unsigned)port, peer_out, (unsigned long long)len);
        return 0;
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 5 && strcmp(argv[2], "send") == 0) {
        if (continuity_native_client_send(argv[3], (uint16_t)strtoul(argv[4], NULL, 10), "peer-pc", argv[5]) != 0) {
            fprintf(stderr, "synapse-continuity: ntransport send failed errno=%d (%s)\n", errno, strerror(errno));
            return 2;
        }
        printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true}\n");
        return 0;
    }
    if (strcmp(argv[1], "clipboard") == 0 && argc >= 3 && strcmp(argv[2], "write") == 0) {
        const char *in = route_arg(argc, argv, 3, "--in");
        const char *mime = route_arg(argc, argv, 3, "--mime");
        if (!in || !mime) {
            fputs("synapse-continuity: clipboard write requires --in <file> --mime <mime>\n", stderr);
            return 2;
        }
        int payload_fd = -1;
        uint64_t payload_len = 0;
        if (continuity_clipboard_load_file(in, &payload_fd, &payload_len) != 0) {
            fputs("synapse-continuity: cannot load clipboard payload\n", stderr);
            return 2;
        }
        continuity_clipboard_status status;
        if (continuity_clipboard_write(mime, payload_fd, payload_len, &status) != 0) {
            close(payload_fd);
            fputs("synapse-continuity: clipboard write failed\n", stderr);
            return 2;
        }
        close(payload_fd);
        return continuity_print_clipboard(&status, OUTPUT_JSON);
    }
    if (strcmp(argv[1], "clipboard") == 0 && argc >= 3 && strcmp(argv[2], "read") == 0) {
        const char *out_path = route_arg(argc, argv, 3, "--out");
        const char *mime = route_arg(argc, argv, 3, "--mime");
        if (!out_path) {
            fputs("synapse-continuity: clipboard read requires --out <file>\n", stderr);
            return 2;
        }
        continuity_clipboard_status status;
        int payload_fd = -1;
        uint64_t payload_len = 0;
        char mime_out[64];
        if (continuity_clipboard_read(mime ? mime : "text/plain;charset=utf-8", &payload_fd, &payload_len,
                                      mime_out, sizeof(mime_out), &status) != 0) {
            fputs("synapse-continuity: clipboard read failed\n", stderr);
            return 2;
        }
        if (status.ready && payload_fd >= 0) {
            int dst = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (dst < 0 || continuity_clipboard_copy(payload_fd, payload_len, dst) != 0) {
                if (dst >= 0) close(dst);
                close(payload_fd);
                fputs("synapse-continuity: cannot write clipboard output\n", stderr);
                return 2;
            }
            close(dst);
            close(payload_fd);
            printf("{\"schema\":\"synapse.continuity.clipboard.read/v1\",\"ready\":true,\"mime\":\"%s\",\"bytes\":%llu}\n",
                   mime_out, (unsigned long long)payload_len);
            return 0;
        }
        return continuity_print_clipboard(&status, OUTPUT_JSON);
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
