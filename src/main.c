// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <synapse/core.h>

#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>

#define CLI_MIME_DEFAULT "text/plain;charset=utf-8"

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

/* --format is a machine contract: an unrecognised value must fail closed
 * instead of silently falling back to JSON, for every subcommand. */
static void enforce_format(int argc, char **argv) {
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--format") != 0) continue;
        if (i + 1 >= argc || (strcmp(argv[i + 1], "text") != 0 && strcmp(argv[i + 1], "json") != 0)) {
            fputs("synapse-continuity: --format accepts text or json\n", stderr);
            exit(2);
        }
    }
}

static int arg_index(int argc, char **argv, int start, const char *key) {
    for (int i = start; i < argc; i++)
        if (strcmp(argv[i], key) == 0) return i;
    return -1;
}

static output_format format_after(int argc, char **argv, int start) {
    int index = arg_index(argc, argv, start, "--format");
    if (index < 0) return OUTPUT_JSON;
    if (index + 1 >= argc) return OUTPUT_JSON;
    if (strcmp(argv[index + 1], "text") == 0) return OUTPUT_TEXT;
    return OUTPUT_JSON;
}

/* A pending-transfer token becomes a path component and a state key, so it is
 * validated against a conservative identifier charset before it is used. */
static bool token_ok(const char *token) {
    if (!token || !*token) return false;
    size_t len = strnlen(token, 64);
    if (len == 0 || len >= 64) return false;
    for (size_t i = 0; i < len; i++) {
        char ch = token[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.')) return false;
        if (ch == '.' && (i == 0 || token[i - 1] == '.' || (i + 1 < len && token[i + 1] == '.'))) return false;
    }
    return strncmp(token, "transfer-", 9) == 0;
}

static bool mime_ok(const char *mime) {
    /* One validator for both ends: what the CLI refuses, the peer transport
     * refuses too. */
    return continuity_mime_valid(mime);
}

static int load_payload(const char *path, int *fd_out, uint64_t *len_out) {
    struct stat info;
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) return -1;
    if (info.st_size == 0) return -1;
    return continuity_clipboard_load_file(path, fd_out, len_out);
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
    enforce_format(argc, argv);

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
        char *response = malloc(1U * 1024U * 1024U);
        if (!response) {
            fputs("synapse-continuity: out of memory\n", stderr);
            return 2;
        }
        if (continuity_client_request(path, argv[2], response, 1U * 1024U * 1024U) != 0) {
            free(response);
            fputs("synapse-continuity: daemon unavailable\n", stderr);
            return 2;
        }
        fputs(response, stdout);
        free(response);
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
        if (strcmp(argv[2], "list") == 0) return continuity_print_routes_model(format_after(argc, argv, 3));
        if (strcmp(argv[2], "scenario") == 0) {
            continuity_route_report report;
            if (continuity_route_scenario(&report) != 0) {
                fputs("synapse-continuity: route scenario failed\n", stderr);
                return 2;
            }
            return continuity_print_route_scenario(&report, format_after(argc, argv, 3));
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
            return continuity_print_plan(&plan, format_after(argc, argv, 3));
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
            return continuity_print_plan(&plan, format_after(argc, argv, 3));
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
        return continuity_print_clipboard_loopback(&report, format_after(argc, argv, 3));
    }
    if (strcmp(argv[1], "advertise") == 0) {
        const char *port_arg = route_arg(argc, argv, 2, "--port");
        const char *seconds_arg = route_arg(argc, argv, 2, "--seconds");
        uint16_t port = 0;
        if (port_arg) {
            unsigned long parsed = strtoul(port_arg, NULL, 10);
            if (parsed == 0 || parsed > 65535) {
                fputs("synapse-continuity: --port requires a real TCP port\n", stderr);
                return 2;
            }
            port = (uint16_t)parsed;
        }
        int seconds = seconds_arg ? (int)strtol(seconds_arg, NULL, 10) : 4;
        continuity_native_advertise_report report;
        if (continuity_native_advertise_port(&report, port) != 0) {
            fputs("synapse-continuity: advertise failed\n", stderr);
            return 2;
        }
        (void)seconds;
        return continuity_print_native_advertise(&report, format_after(argc, argv, 2));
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
        output_format format = format_after(argc, argv, 3);
        if (format == OUTPUT_TEXT) {
            printf("transfers: %zu\n", state.transfer_count);
            for (size_t i = 0; i < state.transfer_count; i++)
                printf("  %s %s %s %llu bytes\n", state.transfers[i].id, state.transfers[i].peer,
                       state.transfers[i].mime, (unsigned long long)state.transfers[i].bytes);
            return 0;
        }
        printf("{\"schema\":\"synapse.continuity.transfers/v1\",\"count\":%zu,\"transfers\":[", state.transfer_count);
        for (size_t i = 0; i < state.transfer_count; i++) {
            if (i) fputc(',', stdout);
            fputc('{', stdout);
            synapse_json_string(stdout, "id");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].id);
            fputc(',', stdout);
            /* The remote peer identifier is untrusted display data. */
            synapse_json_string(stdout, "peer");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].peer);
            fputc(',', stdout);
            synapse_json_string(stdout, "mime");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].mime);
            printf(",\"bytes\":%llu,", (unsigned long long)state.transfers[i].bytes);
            synapse_json_string(stdout, "path");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].path);
            printf(",\"originProven\":%s,", state.transfers[i].origin_proven ? "true" : "false");
            synapse_json_string(stdout, "trust");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].trust[0] ? state.transfers[i].trust : "unattested");
            fputc('}', stdout);
        }
        printf("]}\n");
        return 0;
    }
    if (strcmp(argv[1], "transfer") == 0 && argc >= 4 && strcmp(argv[2], "accept") == 0) {
        const char *token = argv[3];
        if (!token_ok(token)) {
            fputs("synapse-continuity: invalid transfer token\n", stderr);
            return 2;
        }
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
        fprintf(stderr, "synapse-continuity: apply %llu-byte %s transfer %s from %s (trust %s, origin proven %s)? [y/N]: ",
                (unsigned long long)trx.bytes, trx.mime, token, trx.peer,
                trx.trust[0] ? trx.trust : "unattested", trx.origin_proven ? "yes" : "no");
        char answer[8];
        if (fgets(answer, sizeof(answer), stdin) == NULL) {
            fputs("synapse-continuity: consent unavailable\n", stderr);
            return 2;
        }
        if (answer[0] != 'y' && answer[0] != 'Y') {
            fputs("synapse-continuity: declined\n", stderr);
            return 2;
        }
        /* The broker owns the state document and the payload spool, so an
         * apply goes through it whenever it is running. Falling back to the
         * direct path after a broker failure would let a client bypass the
         * broker's retention gate, so a live broker that refuses is final. */
        char sock_path[SYNAPSE_PATH_MAX];
        if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 &&
            continuity_socket_live(sock_path)) {
            char params[192];
            snprintf(params, sizeof(params), "{\"id\":\"%s\",\"consent\":\"confirmed\"}", token);
            char *resp = malloc(1U * 1024U * 1024U);
            if (!resp) {
                fputs("synapse-continuity: out of memory\n", stderr);
                return 2;
            }
            if (continuity_client_message(sock_path, "transfer.accept", params, -1, resp,
                                         1U * 1024U * 1024U) != 0) {
                free(resp);
                fputs("synapse-continuity: broker unavailable for transfer accept\n", stderr);
                return 2;
            }
            char applied_by[32];
            if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "appliedBy",
                                      applied_by, sizeof(applied_by)) == 0 &&
                strcmp(applied_by, "broker") == 0) {
                output_format fmt = OUTPUT_JSON;
                for (int k = 4; k < argc; k++)
                    if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                        fmt = OUTPUT_TEXT;
                if (fmt == OUTPUT_TEXT) {
                    printf("transfer %s applied by broker (retained)\n", token);
                } else {
                    printf("{\"schema\":\"synapse.continuity.transfer-accept/v1\",\"id\":\"%s\","
                           "\"applied\":true,\"retained\":true,\"appliedBy\":\"broker\"}\n", token);
                }
                free(resp);
                return 0;
            }
            char reason[64];
            if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "error",
                                      reason, sizeof(reason)) == 0) {
                fprintf(stderr, "synapse-continuity: broker refused transfer accept: %s\n", reason);
            } else {
                fputs("synapse-continuity: broker refused transfer accept\n", stderr);
            }
            free(resp);
            return 2;
        }
        int pfd = -1;
        uint64_t len = 0;
        if (load_payload(trx.path, &pfd, &len) != 0) {
            fputs("synapse-continuity: transfer accept load failed\n", stderr);
            return 2;
        }
        continuity_clipboard_status status;
        if (continuity_clipboard_write(trx.mime, pfd, len, &status) != 0) {
            /* The payload stays untouched so the operator can retry or inspect
             * what failed; a rejected transfer is never consumed silently. */
            close(pfd);
            fputs("synapse-continuity: transfer accept apply failed\n", stderr);
            if (!status.reason[0]) snprintf(status.reason, sizeof(status.reason), "%s", "apply-failed");
            fprintf(stderr, "synapse-continuity: %s\n", status.reason);
            return 2;
        }
        if (!status.retained) {
            close(pfd);
            fputs("synapse-continuity: transfer accept not retained by the compositor\n", stderr);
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
        printf("{\"schema\":\"synapse.continuity.transfer-accept/v1\",\"id\":\"%s\",\"applied\":true,"
               "\"retained\":true,\"appliedBy\":\"direct\"}\n", token);
        return 0;
    }
    if (strcmp(argv[1], "transfer") == 0 && argc >= 4 && strcmp(argv[2], "save") == 0) {
        const char *token = argv[3];
        const char *dest = route_arg(argc, argv, 4, "--out");
        if (!token_ok(token)) {
            fputs("synapse-continuity: invalid transfer token\n", stderr);
            return 2;
        }
        if (!dest || !dest[0]) {
            fputs("synapse-continuity: transfer save requires --out <path>\n", stderr);
            return 2;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: transfer save failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: transfer save failed\n", stderr);
            return 2;
        }
        continuity_transfer trx;
        if (continuity_state_find_transfer(&state, token, &trx) != 0) {
            fprintf(stderr, "synapse-continuity: unknown transfer %s\n", token);
            return 2;
        }
        /* A captured file has no clipboard surface on the seat, so saving it to
         * disk is the honest destination. The operator still has to approve
         * writing bytes that arrived from an unattested peer. */
        fprintf(stderr,
                "synapse-continuity: save %llu-byte %s transfer %s from %s (trust %s, origin proven %s) to %s? [y/N]: ",
                (unsigned long long)trx.bytes, trx.mime, token, trx.peer,
                trx.trust[0] ? trx.trust : "unattested", trx.origin_proven ? "yes" : "no", dest);
        fflush(stderr);
        char answer[8];
        if (fgets(answer, sizeof(answer), stdin) == NULL) {
            fputs("synapse-continuity: consent unavailable\n", stderr);
            return 2;
        }
        if (answer[0] != 'y' && answer[0] != 'Y') {
            fputs("synapse-continuity: declined\n", stderr);
            return 2;
        }

        char sock_path[SYNAPSE_PATH_MAX];
        if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 && continuity_socket_live(sock_path)) {
            /* Same rule as accept: the broker owns the payload, so a live broker
             * answers and a refusal by it is final. */
            char escaped_dest[SYNAPSE_PATH_MAX * 2];
            size_t w = 0;
            for (const char *c = dest; *c && w + 2 < sizeof(escaped_dest); c++) {
                if (*c == '"' || *c == '\\') escaped_dest[w++] = '\\';
                escaped_dest[w++] = *c;
            }
            escaped_dest[w] = '\0';
            char params[SYNAPSE_PATH_MAX * 2 + 128];
            snprintf(params, sizeof(params), "{\"id\":\"%s\",\"consent\":\"confirmed\",\"path\":\"%s\"}",
                     token, escaped_dest);
            char *resp = malloc(1U * 1024U * 1024U);
            if (!resp) {
                fputs("synapse-continuity: out of memory\n", stderr);
                return 2;
            }
            if (continuity_client_message(sock_path, "transfer.save", params, -1, resp,
                                         1U * 1024U * 1024U) != 0) {
                free(resp);
                fputs("synapse-continuity: broker unavailable for transfer save\n", stderr);
                return 2;
            }
            bool saved = false;
            (void)continuity_msg_bool((const uint8_t *)resp, strlen(resp), "saved", &saved);
            if (saved) {
                output_format fmt = OUTPUT_JSON;
                for (int k = 4; k < argc; k++)
                    if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                        fmt = OUTPUT_TEXT;
                if (fmt == OUTPUT_TEXT) {
                    printf("transfer %s saved to %s by broker\n", token, dest);
                } else {
                    printf("{\"schema\":\"synapse.continuity.transfer-save/v1\",\"id\":\"%s\","
                           "\"saved\":true,\"bytes\":%llu,\"path\":",
                           token, (unsigned long long)trx.bytes);
                    synapse_json_string(stdout, dest);
                    printf(",\"savedBy\":\"broker\"}\n");
                }
                free(resp);
                return 0;
            }
            char reason[64];
            if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "error", reason,
                                      sizeof(reason)) == 0) {
                fprintf(stderr, "synapse-continuity: broker refused transfer save: %s\n", reason);
            } else {
                fputs("synapse-continuity: broker refused transfer save\n", stderr);
            }
            free(resp);
            return 2;
        }

        uint64_t written = 0;
        char reason[64];
        if (continuity_transfer_save(token, dest, &written, reason, sizeof(reason)) != 0) {
            fprintf(stderr, "synapse-continuity: transfer save failed: %s\n",
                    reason[0] ? reason : "save-failed");
            return 2;
        }
        printf("{\"schema\":\"synapse.continuity.transfer-save/v1\",\"id\":\"%s\","
               "\"saved\":true,\"bytes\":%llu,\"path\":",
               token, (unsigned long long)written);
        synapse_json_string(stdout, dest);
        printf(",\"savedBy\":\"direct\"}\n");
        return 0;
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "loopback") == 0) {
        continuity_native_transport_loopback_report report;
        if (continuity_native_transport_loopback(&report) != 0) {
            fputs("synapse-continuity: ntransport loopback failed\n", stderr);
            return 2;
        }
        return continuity_print_native_transport_loopback(&report, format_after(argc, argv, 3));
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "tcploopback") == 0) {
        continuity_native_transport_loopback_report report;
        if (continuity_native_transport_tcp_loopback(&report) != 0) {
            fputs("synapse-continuity: ntransport tcploopback failed\n", stderr);
            return 2;
        }
        return continuity_print_native_transport_tcp_loopback(&report, format_after(argc, argv, 3));
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "peerloop") == 0) {
        continuity_native_peer_loopback_report report;
        if (continuity_native_peer_loopback(&report) != 0) {
            fputs("synapse-continuity: ntransport peerloop failed\n", stderr);
            return 2;
        }
        return continuity_print_native_peer_loopback(&report, format_after(argc, argv, 3));
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 5 && strcmp(argv[2], "serve") == 0 && strcmp(argv[3], "--out") == 0) {
        const char *out_path = argv[4];
        const char *port_arg = route_arg(argc, argv, 5, "--port");
        int listen_fd = -1;
        uint16_t port = 0;
        if (port_arg) {
            unsigned long parsed = strtoul(port_arg, NULL, 10);
            if (parsed == 0 || parsed > 65535) {
                fputs("synapse-continuity: --port requires a real TCP port\n", stderr);
                return 2;
            }
            if (continuity_native_server_start_lan_port(&listen_fd, (uint16_t)parsed) != 0) {
                fputs("synapse-continuity: ntransport serve failed\n", stderr);
                return 2;
            }
            port = (uint16_t)parsed;
        } else {
            if (continuity_native_server_start_lan(&listen_fd, &port) != 0) {
                fputs("synapse-continuity: ntransport serve failed\n", stderr);
                return 2;
            }
        }
        printf("{\"schema\":\"synapse.continuity.peer-serve/v1\",\"port\":%u,\"waiting\":true}\n", (unsigned)port);
        fflush(stdout);
        char peer_out[CONTINUITY_PEER_ID_LEN];
        char mime_out[CONTINUITY_MIME_LEN];
        int pfd = -1;
        uint64_t len = 0;
        if (continuity_native_server_accept(listen_fd, peer_out, sizeof(peer_out), mime_out, sizeof(mime_out),
                                           &pfd, &len) != 0) {
            close(listen_fd);
            fprintf(stderr, "synapse-continuity: ntransport serve accept failed reason=%s errno=%d (%s)\n",
                    continuity_native_peer_last_reason(), errno, strerror(errno));
            return 2;
        }
        close(listen_fd);
        int ofd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_EXCL, 0600);
        if (ofd < 0) {
            close(pfd);
            fputs("synapse-continuity: ntransport serve out failed\n", stderr);
            return 2;
        }
        if (lseek(pfd, 0, SEEK_SET) < 0) {
            close(ofd);
            unlink(out_path);
            close(pfd);
            fputs("synapse-continuity: ntransport serve read failed\n", stderr);
            return 2;
        }
        uint8_t chunk[4096];
        ssize_t n;
        uint64_t written = 0;
        while ((n = read(pfd, chunk, sizeof(chunk))) > 0) {
            if (write(ofd, chunk, (size_t)n) != n) {
                close(ofd);
                unlink(out_path);
                close(pfd);
                fputs("synapse-continuity: ntransport serve write failed\n", stderr);
                return 2;
            }
            written += (uint64_t)n;
        }
        close(ofd);
        close(pfd);
        if (written != len) {
            unlink(out_path);
            fputs("synapse-continuity: ntransport serve truncated\n", stderr);
            return 2;
        }
        printf("{\"schema\":\"synapse.continuity.peer-serve/v1\",\"port\":%u,\"peer\":", (unsigned)port);
        synapse_json_string(stdout, peer_out);
        fputs(",\"mime\":", stdout);
        synapse_json_string(stdout, mime_out);
        printf(",\"bytes\":%llu}\n", (unsigned long long)len);
        return 0;
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "send") == 0) {
        /* Dial-by-peer form: name the peer, not the host and port. */
        const char *peer = route_arg(argc, argv, 3, "--peer");
        if (peer) {
            const char *file = route_arg(argc, argv, 3, "--file");
            const char *pmime = route_arg(argc, argv, 3, "--mime");
            if (!pmime) pmime = CLI_MIME_DEFAULT;
            if (!file) {
                fputs("synapse-continuity: ntransport send --peer requires --file <path>\n", stderr);
                return 2;
            }
            if (!mime_ok(pmime)) {
                fputs("synapse-continuity: --mime is invalid\n", stderr);
                return 2;
            }
            char target[CONTINUITY_ADDR_LEN];
            uint16_t dialed_port = 0;
            char reason[64];
            if (continuity_native_send_to_peer(peer, file, pmime, target, sizeof(target),
                                              &dialed_port, reason, sizeof(reason)) != 0) {
                fprintf(stderr, "synapse-continuity: ntransport send --peer failed reason=%s errno=%d (%s)\n",
                        reason[0] ? reason : "send-failed", errno, strerror(errno));
                return 2;
            }
            printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true,\"peer\":");
            synapse_json_string(stdout, peer);
            printf(",\"address\":");
            synapse_json_string(stdout, target);
            printf(",\"port\":%u,\"mime\":", (unsigned)dialed_port);
            synapse_json_string(stdout, pmime);
            printf("}\n");
            return 0;
        }
        const char *mime = route_arg(argc, argv, 6, "--mime");
        if (!mime) mime = CLI_MIME_DEFAULT;
        if (!mime_ok(mime)) {
            fputs("synapse-continuity: --mime is invalid\n", stderr);
            return 2;
        }
        /* NULL declares this machine's own identity, so a send to a broker on
         * the same host is a genuine loop and the receiver suppresses it. A
         * single-host rig stands in for a second machine with
         * SYNAPSE_CONTINUITY_PEER_ID on the sender. */
        if (continuity_native_client_send(argv[3], (uint16_t)strtoul(argv[4], NULL, 10), NULL, argv[5], mime) != 0) {
            fprintf(stderr, "synapse-continuity: ntransport send failed reason=%s errno=%d (%s)\n",
                    continuity_native_peer_last_reason(), errno, strerror(errno));
            return 2;
        }
        printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true,\"mime\":");
        synapse_json_string(stdout, mime);
        printf("}\n");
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
        bool via_broker = false;
        for (int k = 3; k < argc; k++)
            if (strcmp(argv[k], "--via-broker") == 0) via_broker = true;
        if (via_broker) {
            /* Hand the payload to the broker as a sealed descriptor instead of
             * letting this client open the compositor itself: the bytes then
             * never enter argv, the environment or a world-readable file. */
            uint64_t handed = 0;
            payload_fd = continuity_payload_fd_from_path(in, &handed);
            if (payload_fd < 0) {
                fputs("synapse-continuity: cannot prepare payload descriptor\n", stderr);
                return 2;
            }
            char sock_path[SYNAPSE_PATH_MAX];
            if (continuity_socket_path(sock_path, sizeof(sock_path)) != 0 ||
                !continuity_socket_live(sock_path)) {
                close(payload_fd);
                fputs("synapse-continuity: broker is not reachable\n", stderr);
                return 2;
            }
            char params[CONTINUITY_MIME_LEN * 2 + 64];
            /* The MIME is a machine field, so it must be escaped before it
             * rides inside a JSON document. */
            char escaped[CONTINUITY_MIME_LEN * 2];
            size_t w = 0;
            for (const char *c = mime; *c && w + 2 < sizeof(escaped); c++) {
                if (*c == '"' || *c == '\\') escaped[w++] = '\\';
                escaped[w++] = *c;
            }
            escaped[w] = '\0';
            snprintf(params, sizeof(params), "{\"mime\":\"%s\"}", escaped);
            char *resp = malloc(256U * 1024U);
            if (!resp) {
                close(payload_fd);
                fputs("synapse-continuity: out of memory\n", stderr);
                return 2;
            }
            int mrc = continuity_client_message(sock_path, "clipboard.write", params, payload_fd,
                                                resp, 256U * 1024U);
            close(payload_fd);
            if (mrc != 0) {
                free(resp);
                fputs("synapse-continuity: broker write failed\n", stderr);
                return 2;
            }
            fputs(resp, stdout);
            bool retained = false;
            (void)continuity_msg_bool((const uint8_t *)resp, strlen(resp), "retained", &retained);
            free(resp);
            return retained ? 0 : 1;
        }
        if (load_payload(in, &payload_fd, &payload_len) != 0) {
            fputs("synapse-continuity: cannot load clipboard payload\n", stderr);
            return 2;
        }
        continuity_clipboard_status status;
        int rc = continuity_clipboard_write(mime, payload_fd, payload_len, &status);
        close(payload_fd);
        /* An accepted payload is one the compositor actually pulled. Reporting
         * success when nothing pulled it would make every capability test
         * pass on a compositor without a clipboard manager while the payload
         * is already gone. */
        if (continuity_print_clipboard(&status, format_after(argc, argv, 3)) != 0) return 2;
        return (rc == 0 && status.retained) ? 0 : 1;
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
        if (continuity_clipboard_read(mime ? mime : CLI_MIME_DEFAULT, &payload_fd, &payload_len,
                                      mime_out, sizeof(mime_out), &status) != 0) {
            fputs("synapse-continuity: clipboard read failed\n", stderr);
            return 2;
        }
        if (status.ready && payload_fd >= 0) {
            int dst = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_EXCL, 0600);
            if (dst < 0 || continuity_clipboard_copy(payload_fd, payload_len, dst) != 0) {
                if (dst >= 0) {
                    close(dst);
                    unlink(out_path);
                }
                close(payload_fd);
                fputs("synapse-continuity: cannot write clipboard output\n", stderr);
                return 2;
            }
            close(dst);
            close(payload_fd);
            printf("{\"schema\":\"synapse.continuity.clipboard.read/v1\",\"ready\":true,\"mime\":");
            synapse_json_string(stdout, mime_out);
            printf(",\"bytes\":%llu}\n", (unsigned long long)payload_len);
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
