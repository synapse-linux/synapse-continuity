// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"
#include "trust.h"
#include "crypto_channel.h"
#include "touch_display.h"
#include "touch_adapter.h"
#include "touch_dashboard.h"

#include <synapse/core.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <time.h>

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

/* A message token is its own namespace. The transfer validator above is not
 * widened: a dismissal token must never reach a transfer apply or save path,
 * so the two prefixes are checked by separate rules and the only shared part
 * is the character filter. */
static bool message_token_ok(const char *token) {
    if (!token || !*token) return false;
    size_t len = strnlen(token, 64);
    if (len == 0 || len >= 64) return false;
    for (size_t i = 0; i < len; i++) {
        char ch = token[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.')) return false;
        if (ch == '.' && (i == 0 || token[i - 1] == '.' || (i + 1 < len && token[i + 1] == '.'))) return false;
    }
    return strncmp(token, "message-", 8) == 0;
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

/* Build a message document from a bounded body. The body never comes from
 * argv: a command-line argument is visible in /proc/<pid>/cmdline to any local
 * process and lands in the user's persistent shell history, which is exactly
 * the leak class the payload rule exists for. The caller names a file or
 * stdin, the same discipline as a file transfer. The title is a short
 * presentation label, not the payload, so it may be typed. */
static int message_body_read(const char *file, char *body, size_t cap, size_t *len_out) {
    if (!file || !body || !len_out || cap == 0) return -1;
    body[0] = '\0';
    int fd = 0;
    int close_fd = 0;
    if (strcmp(file, "-") == 0) {
        fd = STDIN_FILENO;
    } else {
        fd = open(file, O_RDONLY);
        if (fd < 0) return -1;
        close_fd = 1;
    }
    size_t len = 0;
    while (len < cap) {
        ssize_t n = read(fd, body + len, cap - len);
        if (n == 0) break;
        if (n < 0) {
            if (close_fd) close(fd);
            return -1;
        }
        len += (size_t)n;
    }
    if (close_fd) close(fd);
    if (len == 0 || len >= cap) return -1; /* empty or oversized: not a message */
    body[len] = '\0';
    /* Reject a body that cannot survive one line of presentation without
     * becoming a second record: NUL is impossible after the read bound, and
     * control characters other than tab and newline are hostile. */
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)body[i];
        if (ch == 0 || (ch < 0x20u && ch != '\n' && ch != '\t')) return -1;
    }
    *len_out = len;
    return 0;
}

/* Write a document to a private spool and return its path. The transport reads
 * a path, so anything that starts in memory has to land in a file first; it is
 * created with mode 0600 in the caller's runtime directory and removed by the
 * caller once the send is done. */
static int spool_write(const char *contents, char *path, size_t path_cap) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) dir = "/tmp";
    char tmpl[SYNAPSE_PATH_MAX];
    if (snprintf(tmpl, sizeof(tmpl), "%s/synapse-continuity-spool-XXXXXX", dir) >=
        (int)sizeof(tmpl))
        return -1;
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        unlink(tmpl);
        return -1;
    }
    FILE *stream = fdopen(fd, "w");
    if (!stream) {
        close(fd);
        unlink(tmpl);
        return -1;
    }
    /* Written as two statements on purpose: a || would short-circuit and skip
     * fclose when fputs failed, leaking the stream exactly when the error
     * path matters. */
    int write_failed = (fputs(contents, stream) == EOF);
    int close_failed = (fclose(stream) != 0);
    int rc = (write_failed || close_failed) ? -1 : 0;
    if (rc != 0) unlink(tmpl);
    if (path && path_cap) {
        if (snprintf(path, path_cap, "%s", tmpl) >= (int)path_cap) return -1;
    }
    return rc;
}

/* Write the message document to a private spool and return its path. The file
 * is created in the caller's runtime directory with mode 0600 and removed by
 * the caller after the send, because the transport reads a path. */
static int message_spool_write(const char *kind, const char *title, const char *body, char *path,
                               size_t path_cap) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) dir = "/tmp";
    char tmpl[SYNAPSE_PATH_MAX];
    if (snprintf(tmpl, sizeof(tmpl), "%s/synapse-continuity-msg-XXXXXX", dir) >= (int)sizeof(tmpl))
        return -1;
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        unlink(tmpl);
        return -1;
    }
    FILE *stream = fdopen(fd, "w");
    if (!stream) {
        close(fd);
        unlink(tmpl);
        return -1;
    }
    /* synapse_json_string writes the surrounding quotes itself, so a field is
     * emitted as key, colon, value with no quoting of our own: an extra quote
     * here made every body and title start with a stray character. */
    fputs("{\"kind\":\"", stream);
    fputs(kind, stream);
    fputs("\",\"title\":", stream);
    synapse_json_string(stream, title ? title : "");
    fputs(",\"body\":", stream);
    synapse_json_string(stream, body);
    fputs("}\n", stream);
    int close_failed = (fclose(stream) != 0);
    int rc = close_failed ? -1 : 0;
    if (rc != 0) unlink(tmpl);
    if (path && path_cap) {
        if (snprintf(path, path_cap, "%s", tmpl) >= (int)path_cap) return -1;
    }
    return rc;
}

static bool parse_u64_strict(const char *s, uint64_t *out) {
    if (!s || !*s || s[0] == '-' || s[0] == '+' || !out) return false;
    errno = 0;
    char *end = NULL;
    unsigned long long val = strtoull(s, &end, 10);
    if (errno != 0 || !end || *end != '\0') return false;
    *out = (uint64_t)val;
    return true;
}

static bool parse_bool_strict(const char *s, bool *out) {
    if (!s || !out) return false;
    if (strcmp(s, "true") == 0) { *out = true; return true; }
    if (strcmp(s, "false") == 0) { *out = false; return true; }
    return false;
}

int main(int argc, char **argv) {
    uint32_t mdns_major = synapse_mdns_api_major();
    if (mdns_major != SYNAPSE_MDNS_API_MAJOR) {
        fprintf(stderr, "synapse-continuity: unsupported libsynapse-mdns API major=%u (expected=1)\n",
                (unsigned)mdns_major);
        return 2;
    }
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
        /* A command may carry its parameters as a versioned envelope body:
         * `daemon <command> <params-json>`. Parameters are machine fields
         * (identifiers, consent, ports), never payload content, so passing
         * them here does not put payload bytes in argv. Without this form the
         * apply commands would be reachable only from the CLI's own paths. */
        const char *params = (argc >= 4) ? argv[3] : NULL;
        int rc = params ? continuity_client_message(path, argv[2], params, -1, response,
                                                     1U * 1024U * 1024U)
                        : continuity_client_request(path, argv[2], response, 1U * 1024U * 1024U);
        if (rc != 0) {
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
    if (strcmp(argv[1], "messages") == 0 && argc >= 2) {
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: messages failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: messages failed\n", stderr);
            return 2;
        }
        output_format format = format_after(argc, argv, 2);
        if (format == OUTPUT_TEXT) {
            printf("messages: %zu\n", state.message_count);
            for (size_t i = 0; i < state.message_count; i++) {
                /* The body is printed as received data on one line; a newline
                 * inside it would look like a new record to a human reader, so
                 * text output folds it. JSON keeps the exact string escaped. */
                printf("  %s %s %s", state.messages[i].id, state.messages[i].peer,
                       state.messages[i].kind);
                if (state.messages[i].title[0]) printf(" \"%s\"", state.messages[i].title);
                printf(" %llu bytes", (unsigned long long)state.messages[i].bytes);
                if (state.messages[i].notified_at)
                    printf(" notified %u", (unsigned)state.messages[i].notify_id);
                fputc('\n', stdout);
                for (const char *c = state.messages[i].body; *c; c++) {
                    if (*c == '\n') fputc(' ', stdout);
                    else fputc(*c, stdout);
                }
                fputc('\n', stdout);
            }
            return 0;
        }
        printf("{\"schema\":\"synapse.continuity.messages/v1\",\"count\":%zu,\"messages\":[",
               state.message_count);
        for (size_t i = 0; i < state.message_count; i++) {
            if (i) fputc(',', stdout);
            fputc('{', stdout);
            synapse_json_string(stdout, "id");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].id);
            fputc(',', stdout);
            /* The remote peer identifier is untrusted display data. */
            synapse_json_string(stdout, "peer");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].peer);
            fputc(',', stdout);
            synapse_json_string(stdout, "kind");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].kind);
            fputc(',', stdout);
            synapse_json_string(stdout, "title");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].title);
            fputc(',', stdout);
            synapse_json_string(stdout, "body");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].body);
            printf(",\"bytes\":%llu,", (unsigned long long)state.messages[i].bytes);
            printf("\"originProven\":%s,", state.messages[i].origin_proven ? "true" : "false");
            synapse_json_string(stdout, "trust");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].trust[0] ? state.messages[i].trust : "unattested");
            printf(",\"notifiedAt\":%llu,\"notifyId\":%u",
                   (unsigned long long)state.messages[i].notified_at,
                   (unsigned)state.messages[i].notify_id);
            fputc('}', stdout);
        }
        printf("]}\n");
        return 0;
    }
    if (strcmp(argv[1], "message") == 0 && argc >= 4 && strcmp(argv[2], "dismiss") == 0) {
        const char *token = argv[3];
        if (!message_token_ok(token)) {
            fputs("synapse-continuity: invalid message token\n", stderr);
            return 2;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: message dismiss failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: message dismiss load failed\n", stderr);
            return 2;
        }
        continuity_message msg;
        if (continuity_state_find_message(&state, token, &msg) != 0) {
            fprintf(stderr, "synapse-continuity: unknown message %s\n", token);
            return 2;
        }
        /* Dismissing destroys an inbox item the user may still want to read, so
         * it is consented like an apply. The body is shown, not summarised: an
         * operator cannot confirm the removal of something they cannot see. */
        fprintf(stderr,
                "synapse-continuity: dismiss %s message %s from %s (trust %s, origin proven %s)? [y/N]: ",
                msg.kind, token, msg.peer, msg.trust[0] ? msg.trust : "unattested",
                msg.origin_proven ? "yes" : "no");
        if (msg.body[0]) fprintf(stderr, "synapse-continuity: body: %s\n", msg.body);
        char answer[8];
        if (fgets(answer, sizeof(answer), stdin) == NULL) {
            fputs("synapse-continuity: consent unavailable\n", stderr);
            return 2;
        }
        if (answer[0] != 'y' && answer[0] != 'Y') {
            fputs("synapse-continuity: declined\n", stderr);
            return 2;
        }
        /* Same discipline as transfer accept: the broker owns the state
         * document, so a live broker that refuses is final and the direct path
         * is only for a session without a broker. */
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
            if (continuity_client_message(sock_path, "message.dismiss", params, -1, resp,
                                         1U * 1024U * 1024U) != 0) {
                free(resp);
                fputs("synapse-continuity: broker unavailable for message dismiss\n", stderr);
                return 2;
            }
            char dismissed_by[32];
            int ok = continuity_msg_string((const uint8_t *)resp, strlen(resp), "dismissedBy",
                                           dismissed_by, sizeof(dismissed_by)) == 0 &&
                     strcmp(dismissed_by, "broker") == 0;
            if (!ok) {
                char err[64];
                err[0] = '\0';
                if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "code", err,
                                         sizeof(err)) == 0 && err[0])
                    fprintf(stderr, "synapse-continuity: broker refused message dismiss: %s\n", err);
                else
                    fputs("synapse-continuity: broker refused message dismiss\n", stderr);
                free(resp);
                return 2;
            }
            output_format fmt_broker = OUTPUT_JSON;
            for (int k = 4; k < argc; k++)
                if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                    fmt_broker = OUTPUT_TEXT;
            if (fmt_broker == OUTPUT_TEXT) printf("message %s dismissed by broker\n", token);
            else printf("{\"schema\":\"synapse.continuity.message-dismiss/v1\",\"id\":\"%s\","
                        "\"dismissed\":true,\"dismissedBy\":\"broker\"}\n", token);
            free(resp);
            return 0;
        }
        if (continuity_state_remove_message(&state, token) != 0) {
            fputs("synapse-continuity: message dismiss remove failed\n", stderr);
            return 2;
        }
        if (continuity_state_save(&state, state_path) != 0) {
            fputs("synapse-continuity: message dismiss save failed\n", stderr);
            return 2;
        }
        output_format fmt_direct = OUTPUT_JSON;
        for (int k = 4; k < argc; k++)
            if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                fmt_direct = OUTPUT_TEXT;
        if (fmt_direct == OUTPUT_TEXT) printf("message %s dismissed\n", token);
        else printf("{\"schema\":\"synapse.continuity.message-dismiss/v1\",\"id\":\"%s\","
                    "\"dismissed\":true,\"dismissedBy\":\"direct\"}\n", token);
        return 0;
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
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "cryptoloop") == 0) {
        continuity_crypto_loopback_report report;
        int rc = continuity_crypto_loopback_run(&report);
        output_format fmt = format_after(argc, argv, 3);
        if (fmt == OUTPUT_TEXT) {
            printf("cryptoloop: handshake=%s trust=%s encrypted=%s sealed=%s content=%s tamper_rejected=%s unknown_rejected=%s revoked_rejected=%s sas=%s\n",
                   report.handshake_ok ? "true" : "false",
                   report.trust_verified ? "verified" : "unattested",
                   report.encrypted_ok ? "true" : "false",
                   report.sealed_ok ? "true" : "false",
                   report.content_ok ? "true" : "false",
                   report.tamper_rejected ? "true" : "false",
                   report.unknown_rejected ? "true" : "false",
                   report.revoked_rejected ? "true" : "false",
                   report.sas);
        } else {
            printf("{\"schema\":\"synapse.continuity.crypto-loopback/v1\",\"handshake\":%s,"
                   "\"trust\":\"%s\",\"originProven\":%s,\"encrypted\":%s,\"sealed\":%s,"
                   "\"content\":%s,\"tamperRejected\":%s,\"unknownRejected\":%s,"
                   "\"revokedRejected\":%s,\"remotePeerId\":\"%s\","
                   "\"remoteFingerprint\":\"%s\",\"sas\":\"%s\"}\n",
                   report.handshake_ok ? "true" : "false",
                   report.trust_verified ? "verified" : "unattested",
                   report.trust_verified ? "true" : "false",
                   report.encrypted_ok ? "true" : "false",
                   report.sealed_ok ? "true" : "false",
                   report.content_ok ? "true" : "false",
                   report.tamper_rejected ? "true" : "false",
                   report.unknown_rejected ? "true" : "false",
                   report.revoked_rejected ? "true" : "false",
                   report.remote_peer_id,
                   report.remote_fingerprint,
                   report.sas);
        }
        return rc == 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "identity") == 0) {
        char state_dir[SYNAPSE_PATH_MAX];
        continuity_identity_key id;
        if (continuity_trust_state_dir(state_dir, sizeof(state_dir)) != 0 ||
            continuity_trust_load_or_create_identity(state_dir, &id) != 0) {
            fputs("synapse-continuity: identity load failed\n", stderr);
            return 2;
        }
        output_format fmt = format_after(argc, argv, 2);
        if (fmt == OUTPUT_TEXT) {
            printf("peer_id: %s\npubkey: %s\nfingerprint: %s\n",
                   id.peer_id, id.pub_hex, id.fingerprint);
        } else {
            printf("{\"schema\":\"synapse.continuity.identity/v1\",\"peerId\":\"%s\","
                   "\"algorithm\":\"ed25519\",\"pubkeyHex\":\"%s\",\"fingerprint\":\"%s\"}\n",
                   id.peer_id, id.pub_hex, id.fingerprint);
        }
        continuity_trust_wipe_identity(&id);
        return 0;
    }
    if (strcmp(argv[1], "trust") == 0 && argc >= 3) {
        char state_dir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(state_dir, sizeof(state_dir)) != 0) {
            fputs("synapse-continuity: trust state dir failed\n", stderr);
            return 2;
        }
        const char *sub = argv[2];
        output_format fmt = format_after(argc, argv, 3);
        if (strcmp(sub, "list") == 0) {
            continuity_trust_store store;
            if (continuity_trust_store_load(state_dir, &store) != 0) {
                fputs("synapse-continuity: trust store load failed\n", stderr);
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("trusted peers: %zu\n", store.count);
                for (size_t i = 0; i < store.count; ++i) {
                    printf("  %s\t%s\t%s\t%s\n",
                           store.peers[i].peer_id,
                           store.peers[i].revoked ? "revoked" : "trusted",
                           store.peers[i].fingerprint,
                           store.peers[i].label);
                }
            } else {
                fputs("{\"schema\":\"synapse.continuity.trust-list/v1\",\"peers\":[", stdout);
                for (size_t i = 0; i < store.count; ++i) {
                    if (i > 0U) fputc(',', stdout);
                    fputs("{\"peerId\":", stdout);
                    synapse_json_string(stdout, store.peers[i].peer_id);
                    fputs(",\"pubkeyHex\":", stdout);
                    synapse_json_string(stdout, store.peers[i].pub_hex);
                    fputs(",\"fingerprint\":", stdout);
                    synapse_json_string(stdout, store.peers[i].fingerprint);
                    fputs(",\"label\":", stdout);
                    synapse_json_string(stdout, store.peers[i].label);
                    fprintf(stdout, ",\"status\":\"%s\",\"pairedAt\":%llu,\"revokedAt\":%llu}",
                            store.peers[i].revoked ? "revoked" : "trusted",
                            (unsigned long long)store.peers[i].paired_at,
                            (unsigned long long)store.peers[i].revoked_at);
                }
                fputs("]}\n", stdout);
            }
            return 0;
        }
        const char *peer_id = NULL, *pubkey = NULL, *label = "";
        for (int i = 3; i < argc; ++i) {
            if (strcmp(argv[i], "--peer") == 0 && i + 1 < argc) peer_id = argv[++i];
            else if (strcmp(argv[i], "--pubkey") == 0 && i + 1 < argc) pubkey = argv[++i];
            else if (strcmp(argv[i], "--label") == 0 && i + 1 < argc) label = argv[++i];
            else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
            else { fputs("synapse-continuity: invalid trust arguments\n", stderr); return 2; }
        }
        if (strcmp(sub, "sas") == 0) {
            uint8_t rpub[32];
            continuity_identity_key local_id;
            char sas[CONTINUITY_SAS_LEN];
            if (!peer_id || !continuity_peer_id_valid(peer_id) || !pubkey ||
                !continuity_hex_decode_32(pubkey, rpub) ||
                continuity_trust_load_or_create_identity(state_dir, &local_id) != 0 ||
                !continuity_trust_compute_sas(local_id.peer_id, local_id.pub, peer_id, rpub, sas)) {
                fputs("synapse-continuity: trust sas failed\n", stderr);
                return 2;
            }
            if (fmt == OUTPUT_TEXT) printf("sas: %s\n", sas);
            else printf("{\"schema\":\"synapse.continuity.trust-sas/v1\",\"localPeerId\":\"%s\","
                        "\"remotePeerId\":\"%s\",\"sas\":\"%s\"}\n",
                        local_id.peer_id, peer_id, sas);
            continuity_trust_wipe_identity(&local_id);
            return 0;
        }
        if (strcmp(sub, "add") == 0) {
            continuity_identity_key local_id;
            continuity_trusted_peer added;
            char sas[CONTINUITY_SAS_LEN];
            if (!peer_id || !pubkey ||
                continuity_trust_load_or_create_identity(state_dir, &local_id) != 0 ||
                continuity_trust_peer_add(state_dir, peer_id, pubkey, label, &added) != 0 ||
                !continuity_trust_compute_sas(local_id.peer_id, local_id.pub, added.peer_id, added.pub, sas)) {
                fputs("synapse-continuity: trust add rejected\n", stderr);
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("trusted %s (%s) sas=%s\n", added.peer_id, added.fingerprint, sas);
            } else {
                printf("{\"schema\":\"synapse.continuity.trust-mutation/v1\",\"action\":\"add\","
                       "\"status\":\"trusted\",\"peerId\":\"%s\",\"fingerprint\":\"%s\",\"sas\":\"%s\"}\n",
                       added.peer_id, added.fingerprint, sas);
            }
            continuity_trust_wipe_identity(&local_id);
            return 0;
        }
        if (strcmp(sub, "revoke") == 0) {
            if (!peer_id || continuity_trust_peer_revoke(state_dir, peer_id) != 0) {
                fputs("synapse-continuity: trust revoke failed\n", stderr);
                return 2;
            }
            if (fmt == OUTPUT_TEXT) printf("revoked %s\n", peer_id);
            else printf("{\"schema\":\"synapse.continuity.trust-mutation/v1\",\"action\":\"revoke\","
                        "\"status\":\"revoked\",\"peerId\":\"%s\"}\n", peer_id);
            return 0;
        }
        fputs("synapse-continuity: unknown trust subcommand\n", stderr);
        return 2;
    }
    if (strcmp(argv[1], "handoff") == 0 && argc >= 3 && strcmp(argv[2], "build") == 0) {
        const char *app_id = NULL, *uri = NULL, *title = "";
        for (int i = 3; i < argc; ++i) {
            if (strcmp(argv[i], "--app") == 0 && i + 1 < argc) app_id = argv[++i];
            else if (strcmp(argv[i], "--uri") == 0 && i + 1 < argc) uri = argv[++i];
            else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) title = argv[++i];
            else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
            else { fputs("synapse-continuity: invalid handoff arguments\n", stderr); return 2; }
        }
        char doc_buf[2048];
        if (!app_id || !uri || continuity_handoff_build_json(app_id, uri, title, doc_buf, sizeof(doc_buf)) != 0) {
            fputs("synapse-continuity: invalid handoff payload or unsafe URI scheme\n", stderr);
            return 2;
        }
        printf("%s\n", doc_buf);
        return 0;
    }
    if (strcmp(argv[1], "display") == 0 && argc >= 3) {
        char state_dir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(state_dir, sizeof(state_dir)) != 0) {
            fputs("synapse-continuity: display state dir failed\n", stderr);
            return 2;
        }
        const char *sub = argv[2];
        output_format fmt = format_after(argc, argv, 3);
        bool json_fmt = (fmt == OUTPUT_JSON);
        continuity_touch_display cfg;
        if (continuity_touch_display_load(state_dir, &cfg) != 0) {
            fputs("synapse-continuity: display state load failed\n", stderr);
            return 2;
        }
        if (strcmp(sub, "status") == 0) {
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "register") == 0) {
            const char *id = NULL, *touch_id = NULL, *label = "";
            uint64_t width = 0, height = 0, refresh = 0;
            bool has_w = false, has_h = false, has_r = false;
            for (int i = 3; i < argc; ++i) {
                if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) id = argv[++i];
                else if (strcmp(argv[i], "--touch") == 0 && i + 1 < argc) touch_id = argv[++i];
                else if (strcmp(argv[i], "--label") == 0 && i + 1 < argc) label = argv[++i];
                else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) has_w = parse_u64_strict(argv[++i], &width);
                else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) has_h = parse_u64_strict(argv[++i], &height);
                else if (strcmp(argv[i], "--refresh") == 0 && i + 1 < argc) has_r = parse_u64_strict(argv[++i], &refresh);
                else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid display register arguments\n", stderr); return 2; }
            }
            if (!id || !touch_id || !has_w || !has_h || !has_r ||
                width > 16384U || height > 16384U || refresh > 480U ||
                continuity_touch_display_register(&cfg, id, label, touch_id,
                                                  (unsigned)width, (unsigned)height, (unsigned)refresh) != 0 ||
                continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display register failed\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "power") == 0) {
            const char *state_str = NULL;
            int brightness = -1, idle_dim = -1, idle_sleep = -1, wake_on_touch = -1;
            for (int i = 3; i < argc; ++i) {
                uint64_t val = 0;
                bool bval = false;
                if (strcmp(argv[i], "--state") == 0 && i + 1 < argc) state_str = argv[++i];
                else if (strcmp(argv[i], "--brightness") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &val) || val > 100U) {
                        fputs("synapse-continuity: invalid --brightness\n", stderr);
                        return 2;
                    }
                    brightness = (int)val;
                } else if (strcmp(argv[i], "--idle-dim") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &val) || val > 86400U) {
                        fputs("synapse-continuity: invalid --idle-dim\n", stderr);
                        return 2;
                    }
                    idle_dim = (int)val;
                } else if (strcmp(argv[i], "--idle-sleep") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &val) || val > 86400U) {
                        fputs("synapse-continuity: invalid --idle-sleep\n", stderr);
                        return 2;
                    }
                    idle_sleep = (int)val;
                } else if (strcmp(argv[i], "--wake-on-touch") == 0 && i + 1 < argc) {
                    if (!parse_bool_strict(argv[++i], &bval)) {
                        fputs("synapse-continuity: invalid --wake-on-touch\n", stderr);
                        return 2;
                    }
                    wake_on_touch = bval ? 1 : 0;
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid display power arguments\n", stderr); return 2; }
            }
            touch_display_power_state pstate = cfg.power_state;
            if (state_str && !continuity_touch_power_parse(state_str, &pstate)) {
                fputs("synapse-continuity: invalid --state\n", stderr);
                return 2;
            }
            if (continuity_touch_display_set_power(&cfg, pstate, brightness,
                                                   idle_dim, idle_sleep, wake_on_touch) != 0 ||
                continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display power update failed\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "grant-input") == 0) {
            bool enable_pointer = false, enable_keyboard = false;
            uint64_t ttl = 300U;
            uint64_t now_epoch = (uint64_t)time(NULL);
            for (int i = 3; i < argc; ++i) {
                if (strcmp(argv[i], "--pointer") == 0) enable_pointer = true;
                else if (strcmp(argv[i], "--keyboard") == 0) enable_keyboard = true;
                else if (strcmp(argv[i], "--ttl") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &ttl)) {
                        fputs("synapse-continuity: invalid --ttl\n", stderr);
                        return 2;
                    }
                } else if (strcmp(argv[i], "--now") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &now_epoch)) {
                        fputs("synapse-continuity: invalid --now\n", stderr);
                        return 2;
                    }
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid display grant-input arguments\n", stderr); return 2; }
            }
            if (ttl > TOUCH_DISPLAY_MAX_LEASE_SEC ||
                continuity_touch_display_grant_input(&cfg, enable_pointer, enable_keyboard,
                                                     (unsigned)ttl, now_epoch) != 0 ||
                continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display grant-input rejected\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "revoke-input") == 0) {
            if (!cfg.configured) {
                fputs("synapse-continuity: display unconfigured\n", stderr);
                return 2;
            }
            continuity_touch_display_revoke_input(&cfg);
            if (continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display revoke-input save failed\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "touch-wake") == 0) {
            if (!cfg.configured) {
                fputs("synapse-continuity: display unconfigured\n", stderr);
                return 2;
            }
            bool woke = continuity_touch_display_touch_wake(&cfg);
            if (woke && continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display touch-wake save failed\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "check-event") == 0) {
            const char *kind_str = NULL;
            uint64_t now_epoch = (uint64_t)time(NULL);
            for (int i = 3; i < argc; ++i) {
                if (strcmp(argv[i], "--kind") == 0 && i + 1 < argc) kind_str = argv[++i];
                else if (strcmp(argv[i], "--now") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &now_epoch)) {
                        fputs("synapse-continuity: invalid --now\n", stderr);
                        return 2;
                    }
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid display check-event arguments\n", stderr); return 2; }
            }
            touch_input_kind kind;
            if (!kind_str) {
                fputs("synapse-continuity: display check-event requires --kind\n", stderr);
                return 2;
            }
            if (strcmp(kind_str, "touch") == 0) kind = TOUCH_INPUT_TOUCH;
            else if (strcmp(kind_str, "pointer") == 0) kind = TOUCH_INPUT_POINTER;
            else if (strcmp(kind_str, "keyboard") == 0) kind = TOUCH_INPUT_KEYBOARD;
            else {
                fputs("synapse-continuity: --kind must be touch, pointer, or keyboard\n", stderr);
                return 2;
            }
            const char *reason = "denied";
            bool admitted = continuity_touch_display_admit_event(&cfg, kind, now_epoch, &reason);
            if (!json_fmt) {
                printf("event=%s admitted=%s reason=%s power=%s\n",
                       kind_str, admitted ? "true" : "false", reason,
                       continuity_touch_power_name(cfg.power_state));
            } else {
                printf("{\"schema\":\"synapse.continuity.touch-event-decision/v1\","
                       "\"kind\":\"%s\",\"admitted\":%s,\"reason\":\"%s\",\"powerState\":\"%s\"}\n",
                       kind_str, admitted ? "true" : "false", reason,
                       continuity_touch_power_name(cfg.power_state));
            }
            return admitted ? 0 : 3;
        }
        if (strcmp(sub, "adapter") == 0 && argc >= 4) {
            const char *asub = argv[3];
            touch_adapter_platform plat = continuity_touch_platform_detect();
            bool dry_run = false;
            const char *ack = NULL;
            for (int i = 4; i < argc; ++i) {
                if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
                    if (!continuity_touch_platform_parse(argv[++i], &plat)) {
                        fputs("synapse-continuity: invalid --target platform\n", stderr);
                        return 2;
                    }
                } else if (strcmp(argv[i], "--dry-run") == 0) {
                    dry_run = true;
                } else if (strcmp(argv[i], "--ack") == 0 && i + 1 < argc) {
                    ack = argv[++i];
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
                    ++i;
                } else {
                    fputs("synapse-continuity: invalid display adapter arguments\n", stderr);
                    return 2;
                }
            }
            touch_adapter_plan plan;
            if (strcmp(asub, "probe") == 0) {
                continuity_touch_adapter_probe(plat, &plan);
                plan.display_configured = cfg.configured;
                continuity_touch_adapter_print(&plan, json_fmt);
                return 0;
            }
            if (strcmp(asub, "plan") == 0) {
                if (continuity_touch_adapter_build_plan(&cfg, plat, &plan) != 0) {
                    fputs("synapse-continuity: display adapter plan failed\n", stderr);
                    return 2;
                }
                continuity_touch_adapter_print(&plan, json_fmt);
                return 0;
            }
            if (strcmp(asub, "apply") == 0) {
                if (continuity_touch_adapter_build_plan(&cfg, plat, &plan) != 0) {
                    fputs("synapse-continuity: display adapter plan failed\n", stderr);
                    return 2;
                }
                int rc = continuity_touch_adapter_apply(&plan, dry_run, ack);
                if (rc != 0) {
                    fputs("synapse-continuity: display adapter apply rejected or failed (requires native host + --ack or --dry-run)\n", stderr);
                    return 2;
                }
                continuity_touch_adapter_print(&plan, json_fmt);
                return 0;
            }
            fputs("synapse-continuity: unknown display adapter subcommand\n", stderr);
            return 2;
        }
        if (strcmp(sub, "dashboard") == 0 && argc >= 4) {
            const char *dsub = argv[3];
            if (strcmp(dsub, "validate") == 0 || strcmp(dsub, "install") == 0) {
                const char *file_path = NULL;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--file") == 0 && i + 1 < argc) file_path = argv[++i];
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard arguments\n", stderr); return 2; }
                }
                if (!file_path) {
                    fputs("synapse-continuity: --file is required\n", stderr);
                    return 2;
                }
                touch_dashboard_profile prof;
                char err[128] = {0};
                int rc = (strcmp(dsub, "install") == 0)
                             ? continuity_touch_dashboard_install(state_dir, file_path, &prof, err, sizeof(err))
                             : continuity_touch_dashboard_load_file(file_path, &prof, err, sizeof(err));
                if (rc != 0) {
                    fprintf(stderr, "synapse-continuity: dashboard %s failed: %s\n", dsub, err);
                    return 2;
                }
                continuity_touch_dashboard_print_profile(&prof, json_fmt);
                return 0;
            }
            if (strcmp(dsub, "list") == 0) {
                touch_dashboard_catalog cat;
                if (continuity_touch_dashboard_list(state_dir, &cat) != 0) {
                    fputs("synapse-continuity: dashboard list failed\n", stderr);
                    return 2;
                }
                continuity_touch_dashboard_print_catalog(&cat, json_fmt);
                return 0;
            }
            if (strcmp(dsub, "remove") == 0) {
                const char *id = NULL;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) id = argv[++i];
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard remove arguments\n", stderr); return 2; }
                }
                if (!id || continuity_touch_dashboard_remove(state_dir, id) != 0) {
                    fputs("synapse-continuity: dashboard remove failed\n", stderr);
                    return 2;
                }
                if (!json_fmt) printf("removed dashboard %s\n", id);
                else printf("{\"schema\":\"synapse.continuity.touch-dashboard-mutation/v1\",\"action\":\"remove\",\"id\":\"%s\",\"ok\":true}\n", id);
                return 0;
            }
            if (strcmp(dsub, "activate") == 0) {
                const char *id = NULL;
                bool auto_mode = false;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) id = argv[++i];
                    else if (strcmp(argv[i], "--auto") == 0) auto_mode = true;
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard activate arguments\n", stderr); return 2; }
                }
                if ((id && auto_mode) || (!id && !auto_mode)) {
                    fputs("synapse-continuity: specify either --id <profile> or --auto\n", stderr);
                    return 2;
                }
                if (continuity_touch_dashboard_set_active(state_dir, auto_mode ? NULL : id) != 0) {
                    fputs("synapse-continuity: dashboard activate failed\n", stderr);
                    return 2;
                }
                if (!json_fmt) printf("dashboard active mode: %s\n", auto_mode ? "auto" : id);
                else printf("{\"schema\":\"synapse.continuity.touch-dashboard-active/v1\",\"manualPin\":%s,\"profileId\":\"%s\"}\n",
                            auto_mode ? "false" : "true", auto_mode ? "" : id);
                return 0;
            }
            if (strcmp(dsub, "resolve") == 0) {
                const char *proc = NULL, *title = NULL;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--process") == 0 && i + 1 < argc) proc = argv[++i];
                    else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) title = argv[++i];
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard resolve arguments\n", stderr); return 2; }
                }
                touch_dashboard_profile prof;
                bool matched = false;
                char reason[64] = {0};
                if (continuity_touch_dashboard_resolve(state_dir, proc, title, &prof,
                                                       &matched, reason, sizeof(reason)) != 0) {
                    fputs("synapse-continuity: dashboard resolve failed\n", stderr);
                    return 2;
                }
                if (!json_fmt) {
                    printf("resolved: matched=%s reason=%s id=%s\n",
                           matched ? "true" : "false", reason, matched ? prof.id : "");
                } else {
                    printf("{\"schema\":\"synapse.continuity.touch-dashboard-resolve/v1\","
                           "\"matched\":%s,\"reason\":\"%s\",\"profileId\":\"%s\","
                           "\"focusPolicy\":\"%s\",\"widgetCount\":%zu}\n",
                           matched ? "true" : "false", reason,
                           matched ? prof.id : "",
                           matched ? prof.focus_policy : "",
                           matched ? prof.widget_count : (size_t)0U);
                }
                return 0;
            }
            if (strcmp(dsub, "feed") == 0) {
                const char *pid = NULL, *sid = NULL, *root = NULL;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) pid = argv[++i];
                    else if (strcmp(argv[i], "--source") == 0 && i + 1 < argc) sid = argv[++i];
                    else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) root = argv[++i];
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard feed arguments\n", stderr); return 2; }
                }
                char *feed_json = NULL;
                if (!pid || !sid || !root ||
                    continuity_touch_dashboard_read_feed(state_dir, pid, sid, root, &feed_json) != 0) {
                    fputs("synapse-continuity: dashboard feed read rejected\n", stderr);
                    return 2;
                }
                printf("%s\n", feed_json);
                free(feed_json);
                return 0;
            }
            fputs("synapse-continuity: unknown display dashboard subcommand\n", stderr);
            return 2;
        }
        fputs("synapse-continuity: unknown display subcommand\n", stderr);
        return 2;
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
        /* Phase 4B authenticated encrypted TCP send:
         *   ntransport send --crypto <host> <port> --in <file> [--mime <mime>]
         *   ntransport send --crypto <host> <port> --device */
        if (argc >= 6 && strcmp(argv[3], "--crypto") == 0) {
            const char *host = argv[4];
            unsigned long raw_port = strtoul(argv[5], NULL, 10);
            if (raw_port == 0 || raw_port > 65535 || argv[5][0] == '0') {
                fputs("synapse-continuity: invalid port for --crypto send\n", stderr);
                return 2;
            }
            const char *in_file = route_arg(argc, argv, 6, "--in");
            const char *mime_arg = route_arg(argc, argv, 6, "--mime");
            bool is_dev = route_flag(argc, argv, 6, "--device");
            char spool[SYNAPSE_PATH_MAX] = "";
            const char *send_path = in_file;
            const char *send_mime = mime_arg ? mime_arg : CLI_MIME_DEFAULT;
            if (is_dev) {
                continuity_device dev;
                char doc[CONTINUITY_DEVICE_DOC_MAX + 1];
                if (continuity_device_probe(&dev) != 0 ||
                    continuity_device_report_write(&dev, doc, sizeof(doc)) != 0 ||
                    spool_write(doc, spool, sizeof(spool)) != 0) {
                    fputs("synapse-continuity: crypto device report build failed\n", stderr);
                    return 2;
                }
                send_path = spool;
                send_mime = CONTINUITY_DEVICE_MIME;
            }
            if (!send_path || !mime_ok(send_mime)) {
                if (spool[0]) unlink(spool);
                fputs("synapse-continuity: --crypto send requires --in <file> or --device\n", stderr);
                return 2;
            }
            char sdir[SYNAPSE_PATH_MAX];
            char rpeer[64] = "";
            char rfp[CONTINUITY_FINGERPRINT_LEN] = "";
            char reason[64] = "";
            uint64_t bytes = 0;
            int rc = (continuity_trust_state_dir(sdir, sizeof(sdir)) == 0)
                         ? continuity_crypto_client_send(host, (uint16_t)raw_port, sdir,
                                                         send_path, send_mime, true,
                                                         rpeer, sizeof(rpeer),
                                                         rfp, sizeof(rfp), &bytes,
                                                         reason, sizeof(reason))
                         : -1;
            if (spool[0]) unlink(spool);
            if (rc != 0) {
                fprintf(stderr, "synapse-continuity: encrypted send rejected reason=%s\n",
                        reason[0] ? reason : "send-failed");
                return 2;
            }
            output_format fmt = format_after(argc, argv, 6);
            if (fmt == OUTPUT_TEXT) {
                printf("encrypted send ok: peer=%s mime=%s bytes=%llu trust=verified\n",
                       rpeer, send_mime, (unsigned long long)bytes);
            } else {
                printf("{\"schema\":\"synapse.continuity.crypto-send/v1\",\"sent\":true,"
                       "\"encrypted\":true,\"trust\":\"verified\",\"originProven\":true,"
                       "\"remotePeerId\":\"%s\",\"remoteFingerprint\":\"%s\",\"mime\":",
                       rpeer, rfp);
                synapse_json_string(stdout, send_mime);
                printf(",\"bytes\":%llu}\n", (unsigned long long)bytes);
            }
            return 0;
        }
        /* Dial-by-peer form: name the peer, not the host and port. */
        const char *peer = route_arg(argc, argv, 3, "--peer");
            /* Device status form: this machine's read-only report, sent under
             * its own MIME. It is a document, not a payload of user content,
             * so it is built in memory and spooled the same way. */
            int is_device = 0;
            for (int k = 3; k < argc; k++)
                if (strcmp(argv[k], "--device") == 0) is_device = 1;
            if (is_device) {
                const char *msg_host = "";
                uint16_t msg_port = 0;
                if (!peer) {
                    if (argc < 5) {
                        fputs("synapse-continuity: --device needs --peer <id> or <host> <port>\n",
                              stderr);
                        return 2;
                    }
                    msg_host = argv[3];
                    unsigned long raw_port = strtoul(argv[4], NULL, 10);
                    if (raw_port == 0 || raw_port > 65535 || argv[4][0] == '0') {
                        fputs("synapse-continuity: port is invalid\n", stderr);
                        return 2;
                    }
                    msg_port = (uint16_t)raw_port;
                }
                continuity_device device;
                if (continuity_device_probe(&device) != 0) {
                    fputs("synapse-continuity: device probe failed\n", stderr);
                    return 2;
                }
                char doc[CONTINUITY_DEVICE_DOC_MAX + 1];
                if (continuity_device_report_write(&device, doc, sizeof(doc)) != 0) {
                    fputs("synapse-continuity: device report too large\n", stderr);
                    return 2;
                }
                char spool[SYNAPSE_PATH_MAX];
                if (spool_write(doc, spool, sizeof(spool)) != 0) {
                    fputs("synapse-continuity: device spool failed\n", stderr);
                    return 2;
                }
                char target[CONTINUITY_ADDR_LEN] = "";
                uint16_t dialed_port = msg_port;
                char reason[64];
                int rc;
                if (peer)
                    rc = continuity_native_send_to_peer(peer, spool, CONTINUITY_DEVICE_MIME, target,
                                                       sizeof(target), &dialed_port, reason,
                                                       sizeof(reason));
                else
                    rc = continuity_native_client_send(msg_host, msg_port, NULL, spool,
                                                       CONTINUITY_DEVICE_MIME);
                int spool_errno = errno;
                if (unlink(spool) != 0)
                    fprintf(stderr, "synapse-continuity: device spool unlink failed errno=%d (%s)\n",
                            errno, strerror(errno));
                if (rc != 0) {
                    const char *stage = peer ? (reason[0] ? reason : "send-failed")
                                             : (continuity_native_peer_last_reason() &&
                                                *continuity_native_peer_last_reason()
                                                ? continuity_native_peer_last_reason() : "send-failed");
                    fprintf(stderr, "synapse-continuity: ntransport send failed reason=%s errno=%d (%s)\n",
                            stage, spool_errno, strerror(spool_errno));
                    return 2;
                }
                printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true,\"peer\":");
                if (peer) synapse_json_string(stdout, peer);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 16];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"address\":");
                if (peer && target[0]) synapse_json_string(stdout, target);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 16];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"port\":%u,\"mime\":", (unsigned)dialed_port);
                synapse_json_string(stdout, CONTINUITY_DEVICE_MIME);
                printf(",\"bytes\":%zu}\n", strlen(doc));
                return 0;
            }
            /* Message form: an inbox item, not a file. It dials either by peer
             * identifier or by the positional host and port form, because a
             * fixture and a lab rig need the same capability. */
            int is_message = 0;
            for (int k = 3; k < argc; k++)
                if (strcmp(argv[k], "--message") == 0) is_message = 1;
            if (is_message) {
                /* Never NULL: the peer form has no positional host, and a
                 * printf %s argument must not be a null pointer. */
                const char *msg_host = "";
                uint16_t msg_port = 0;
                if (!peer) {
                    if (argc < 6) {
                        fputs("synapse-continuity: --message needs --peer <id> or <host> <port>\n", stderr);
                        return 2;
                    }
                    msg_host = argv[3];
                    unsigned long raw_port = strtoul(argv[4], NULL, 10);
                    if (raw_port == 0 || raw_port > 65535 || argv[4][0] == '0') {
                        fputs("synapse-continuity: port is invalid\n", stderr);
                        return 2;
                    }
                    msg_port = (uint16_t)raw_port;
                }
                const char *in = route_arg(argc, argv, 3, "--in");
                int use_stdin = 0;
                for (int k = 3; k < argc; k++)
                    if (strcmp(argv[k], "--stdin") == 0) use_stdin = 1;
                const char *title = route_arg(argc, argv, 3, "--title");
                int url_kind = 0;
                for (int k = 3; k < argc; k++)
                    if (strcmp(argv[k], "--url") == 0) url_kind = 1;
                if (!in && !use_stdin) {
                    fputs("synapse-continuity: --message requires --in <file> or --stdin\n", stderr);
                    return 2;
                }
                if (in && use_stdin) {
                    fputs("synapse-continuity: --in and --stdin are mutually exclusive\n", stderr);
                    return 2;
                }
                if (title && strnlen(title, CONTINUITY_MESSAGE_TITLE_LEN) >= CONTINUITY_MESSAGE_TITLE_LEN) {
                    fputs("synapse-continuity: --title is too long\n", stderr);
                    return 2;
                }
                char body[CONTINUITY_MESSAGE_BODY_MAX + 1];
                size_t body_len = 0;
                if (message_body_read(in ? in : "-", body, sizeof(body), &body_len) != 0) {
                    fputs("synapse-continuity: message body is invalid, empty or too large"
                          " (max 4096 bytes, use a file transfer for more)\n", stderr);
                    return 2;
                }
                if (url_kind && strstr(body, "://") == NULL) {
                    fputs("synapse-continuity: --url body is not a URL\n", stderr);
                    return 2;
                }
                char spool[SYNAPSE_PATH_MAX];
                if (message_spool_write(url_kind ? "url" : "text", title, body, spool,
                                       sizeof(spool)) != 0) {
                    fputs("synapse-continuity: message spool failed\n", stderr);
                    return 2;
                }
                char target[CONTINUITY_ADDR_LEN] = "";
                uint16_t dialed_port = msg_port;
                char reason[64];
                int rc;
                if (peer)
                    rc = continuity_native_send_to_peer(peer, spool, CONTINUITY_MESSAGE_MIME, target,
                                                       sizeof(target), &dialed_port, reason,
                                                       sizeof(reason));
                else
                    rc = continuity_native_client_send(msg_host, msg_port, NULL, spool,
                                                       CONTINUITY_MESSAGE_MIME);
                int spool_errno = errno;
                if (unlink(spool) != 0) fprintf(stderr, "synapse-continuity: message spool unlink failed errno=%d (%s)\n",
                                                errno, strerror(errno));
                if (rc != 0) {
                    const char *stage = peer ? (reason[0] ? reason : "send-failed")
                                             : (continuity_native_peer_last_reason() &&
                                                *continuity_native_peer_last_reason()
                                                ? continuity_native_peer_last_reason() : "send-failed");
                    fprintf(stderr, "synapse-continuity: ntransport send failed reason=%s errno=%d (%s)\n",
                            stage, spool_errno, strerror(spool_errno));
                    return 2;
                }
                printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true,\"peer\":");
                if (peer) synapse_json_string(stdout, peer);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 8];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"address\":");
                if (peer && target[0]) synapse_json_string(stdout, target);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 8];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"port\":%u,\"mime\":", (unsigned)dialed_port);
                synapse_json_string(stdout, CONTINUITY_MESSAGE_MIME);
                printf(",\"kind\":\"%s\",\"bytes\":%zu}\n", url_kind ? "url" : "text", body_len);
                return 0;
            }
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

    if (strcmp(argv[1], "message") == 0 && argc >= 4 && strcmp(argv[2], "notify") == 0) {
        const char *token = argv[3];
        if (!message_token_ok(token)) {
            fputs("synapse-continuity: invalid message token\n", stderr);
            return 2;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: message notify failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: message notify load failed\n", stderr);
            return 2;
        }
        continuity_message msg;
        if (continuity_state_find_message(&state, token, &msg) != 0) {
            fprintf(stderr, "synapse-continuity: unknown message %s\n", token);
            return 2;
        }
        /* Presenting is a desktop-session mutation, so it happens here in the
         * session helper and never inside the broker, which owns state but
         * must not open a session bus. Asking the daemon to show something the
         * operator named is the consent for this path. */
        char summary[CONTINUITY_MESSAGE_TITLE_LEN + CONTINUITY_PEER_ID_LEN + 16];
        if (msg.title[0])
            snprintf(summary, sizeof(summary), "%s", msg.title);
        else
            snprintf(summary, sizeof(summary), "Message from %s", msg.peer);
        char reason[64];
        uint32_t notify_id = 0;
        if (continuity_notify_present(SYNAPSE_NOTIFY_APP, "", summary, msg.body, &notify_id,
                                     reason, sizeof(reason)) != 0) {
            fprintf(stderr, "synapse-continuity: message notify failed: %s\n",
                    reason[0] ? reason : "notify-refused");
            return 2;
        }
        /* The notification daemon accepted the presentation; the broker records
         * the fact when it is running, and the direct path writes the same
         * field itself when there is no broker. */
        char sock_path[SYNAPSE_PATH_MAX];
        if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 &&
            continuity_socket_live(sock_path)) {
            char params[256];
            snprintf(params, sizeof(params), "{\"id\":\"%s\",\"notifyId\":%u}", token,
                     (unsigned)notify_id);
            char *resp = malloc(1U * 1024U * 1024U);
            if (!resp) {
                fputs("synapse-continuity: out of memory\n", stderr);
                return 2;
            }
            if (continuity_client_message(sock_path, "message.notify", params, -1, resp,
                                         1U * 1024U * 1024U) != 0) {
                free(resp);
                /* The notification is already on screen: a broker that cannot
                 * be reached is reported as a bookkeeping failure, not as a
                 * failed presentation. */
                fputs("synapse-continuity: notification shown, broker unavailable to record it\n",
                      stderr);
                return 2;
            }
            /* notifiedBy describes who presented ("session"); recordedBy
             * describes who stored the fact. Checking the first for "broker"
             * would make a successful recording look like a refusal. */
            char ok[32];
            int accepted = continuity_msg_string((const uint8_t *)resp, strlen(resp), "recordedBy",
                                                ok, sizeof(ok)) == 0 &&
                           strcmp(ok, "broker") == 0;
            if (!accepted) {
                char err[64];
                err[0] = '\0';
                if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "code", err,
                                         sizeof(err)) == 0 && err[0])
                    fprintf(stderr, "synapse-continuity: notification shown, broker refused to "
                                    "record it: %s\n", err);
                else
                    fputs("synapse-continuity: notification shown, broker refused to record it\n",
                          stderr);
                free(resp);
                return 2;
            }
            output_format fmt_b = OUTPUT_JSON;
            for (int k = 4; k < argc; k++)
                if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                    fmt_b = OUTPUT_TEXT;
            if (fmt_b == OUTPUT_TEXT)
                printf("message %s notified by the desktop session (id %u), recorded by broker\n",
                       token, (unsigned)notify_id);
            else
            printf("{\"schema\":\"synapse.continuity.message-notify/v1\",\"id\":\"%s\","
                   "\"notified\":true,\"notifyId\":%u,\"notifiedBy\":\"session\","
                   "\"recordedBy\":\"broker\"}\n", token, (unsigned)notify_id);
            free(resp);
            return 0;
        }
        if (continuity_state_mark_notified(&state, token, (uint64_t)time(NULL), notify_id) != 0) {
            fputs("synapse-continuity: notification shown, state update failed\n", stderr);
            return 2;
        }
        if (continuity_state_save(&state, state_path) != 0) {
            fputs("synapse-continuity: notification shown, state save failed\n", stderr);
            return 2;
        }
        output_format fmt_d = OUTPUT_JSON;
        for (int k = 4; k < argc; k++)
            if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                fmt_d = OUTPUT_TEXT;
        if (fmt_d == OUTPUT_TEXT)
            printf("message %s notified by the desktop session (id %u)\n", token,
                   (unsigned)notify_id);
        else
            printf("{\"schema\":\"synapse.continuity.message-notify/v1\",\"id\":\"%s\","
                   "\"notified\":true,\"notifyId\":%u,\"notifiedBy\":\"session\","
                   "\"recordedBy\":\"direct\"}\n", token, (unsigned)notify_id);
        return 0;
    }
    if (strcmp(argv[1], "peers") == 0 && argc >= 3 && strcmp(argv[2], "status") == 0) {
        /* The peer-chosen status documents we received, keyed by the peer
         * identifier rather than by the hostname the peer claims. */
        char path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(path, sizeof(path)) != 0) {
            fputs("synapse-continuity: peers status failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, path) != 0) {
            fputs("synapse-continuity: peers status load failed\n", stderr);
            return 2;
        }
        return continuity_print_peer_status(&state, format_after(argc, argv, 3));
    }

    output_format format;
    if (continuity_parse_format(argc, argv, 2, &format) != 0) {
        fputs("synapse-continuity: invalid arguments or output format\n", stderr);
        continuity_usage(stderr);
        return 2;
    }

    if (strcmp(argv[1], "device") == 0) {
        /* Read-only inventory of this machine: nothing here mutates, contacts
         * a peer or opens a session bus. */
        continuity_device device;
        if (continuity_device_probe(&device) != 0) {
            fputs("synapse-continuity: device probe failed\n", stderr);
            return 2;
        }
        return continuity_print_device(&device, format);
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
