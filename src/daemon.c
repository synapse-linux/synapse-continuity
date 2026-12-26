// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"
#include "trust.h"
#include "crypto_channel.h"

#include <synapse/core.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define DAEMON_RESPONSE_LIMIT (1U * 1024U * 1024U)
#define DAEMON_LISTEN_BACKLOG 8
#define DAEMON_SOCKET_TIMEOUT_MS 5000

static volatile sig_atomic_t daemon_stop = 0;

static void handle_signal(int signum) {
    (void)signum;
    daemon_stop = 1;
}

static int dispatch(const char *command, output_format format) {
    if (strcmp(command, "status") == 0) {
        continuity_inventory inventory;
        continuity_inventory_probe(&inventory);
        return continuity_print_status(&inventory, format);
    }
    if (strcmp(command, "providers") == 0) {
        continuity_inventory inventory;
        continuity_inventory_probe(&inventory);
        return continuity_print_providers(&inventory, format);
    }
    if (strcmp(command, "capabilities") == 0) return continuity_print_capabilities(format);
    if (strcmp(command, "peers") == 0) {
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
    if (strcmp(command, "routes") == 0) return continuity_print_routes(format);
    if (strcmp(command, "state") == 0) {
        char path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(path, sizeof(path)) != 0) return -1;
        continuity_state state;
        if (continuity_state_load_or_init(&state, path) != 0) return -1;
        return continuity_print_state(&state, format);
    }
    if (strcmp(command, "loopback") == 0) {
        continuity_loopback_report report;
        if (continuity_loopback_run(&report) != 0) return -1;
        return continuity_print_loopback(&report, format);
    }
    return -1;
}

static void print_error(FILE *out, const char *code) {
    fprintf(out, "{\"schema\":\"synapse.continuity.error/v1\",\"error\":\"%s\"}\n", code);
}

/* Tokens name a pending capture and are also the consent handle, so they must
 * be bounded and pattern-checked before they reach state or the filesystem. */
static bool token_ok(const char *token) {
    if (!token || !*token) return false;
    size_t len = strnlen(token, 64);
    if (len == 0 || len >= 64) return false;
    if (strncmp(token, "transfer-", 9) != 0) return false;
    for (size_t i = 0; i < len; i++) {
        char ch = token[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.')) return false;
        if (ch == '.' && (i == 0 || token[i - 1] == '.' || (i + 1 < len && token[i + 1] == '.'))) return false;
    }
    return true;
}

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

/* Apply a captured payload into the seat. The broker owns the state document
 * and the payload spool, so the apply path lives here rather than in a client
 * that would otherwise re-open a file it does not own. */
/* Each broker command returns 0 when it produced a document, whether that
 * document reports success or an explicit failure, and -1 only when it
 * produced nothing at all. */
static int broker_apply_transfer(const char *id) {
    if (!token_ok(id)) {
        print_error(stdout, "invalid-token");
        return 0;
    }
    char state_path[SYNAPSE_PATH_MAX];
    if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
        print_error(stdout, "state-path");
        return 0;
    }
    continuity_state state;
    if (continuity_state_load_or_init(&state, state_path) != 0) {
        print_error(stdout, "state-load");
        return 0;
    }
    continuity_transfer trx;
    if (continuity_state_find_transfer(&state, id, &trx) != 0) {
        print_error(stdout, "unknown-transfer");
        return 0;
    }
    int pfd = open(trx.path, O_RDONLY);
    if (pfd < 0) {
        print_error(stdout, "payload-unavailable");
        return 0;
    }
    struct stat info;
    if (fstat(pfd, &info) != 0 || !S_ISREG(info.st_mode) || (uint64_t)info.st_size != trx.bytes) {
        close(pfd);
        print_error(stdout, "payload-size-mismatch");
        return 0;
    }
    continuity_clipboard_status status;
    int rc = continuity_clipboard_write(trx.mime, pfd, (uint64_t)info.st_size, &status);
    close(pfd);
    /* The operator's consent was confirmed by the client that asked for this
     * apply; the broker still refuses to consume bytes the compositor did not
     * retain, because a pending record must survive a failed apply. */
    if (rc != 0 || !status.retained) {
        print_error(stdout, status.reason[0] ? status.reason : "apply-failed");
        return 0;
    }
    if (continuity_state_remove_transfer(&state, id) != 0) {
        print_error(stdout, "state-remove");
        return 0;
    }
    if (continuity_state_save(&state, state_path) != 0) {
        print_error(stdout, "state-save");
        return 0;
    }
    unlink(trx.path);
    printf("{\"schema\":\"synapse.continuity.transfer-accept/v1\",\"id\":\"%s\",\"applied\":true,"
           "\"retained\":true,\"appliedBy\":\"broker\"}\n", id);
    fflush(stdout);
    return 0;
}

static int broker_write_clipboard_fd(int payload_fd, const char *mime) {
    uint64_t len = 0;
    if (continuity_validate_payload_fd(payload_fd, &len) != 0) {
        print_error(stdout, "payload-invalid");
        return 0;
    }
    if (!continuity_mime_valid(mime)) {
        print_error(stdout, "invalid-mime");
        return 0;
    }
    continuity_clipboard_status status;
    int rc = continuity_clipboard_write(mime, payload_fd, len, &status);
    /* The document reports what the compositor actually did; the caller's exit
     * code is derived from it rather than from a transport-level status. */
    (void)rc;
    return continuity_print_clipboard(&status, OUTPUT_JSON);
}

static int broker_list_messages(void) {
    char state_path[SYNAPSE_PATH_MAX];
    if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
        print_error(stdout, "state-path");
        return 0;
    }
    continuity_state state;
    if (continuity_state_load_or_init(&state, state_path) != 0) {
        print_error(stdout, "state-load");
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
        printf(",\"originProven\":%s,", state.messages[i].origin_proven ? "true" : "false");
        synapse_json_string(stdout, "trust");
        fputc(':', stdout);
        synapse_json_string(stdout, state.messages[i].trust[0] ? state.messages[i].trust : "unattested");
        printf(",\"notifiedAt\":%llu,\"notifyId\":%u",
               (unsigned long long)state.messages[i].notified_at,
               (unsigned)state.messages[i].notify_id);
        fputc('}', stdout);
    }
    printf("]}\n");
    fflush(stdout);
    return 0;
}

static int broker_list_transfers(void) {
    char state_path[SYNAPSE_PATH_MAX];
    if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
        print_error(stdout, "state-path");
        return 0;
    }
    continuity_state state;
    if (continuity_state_load_or_init(&state, state_path) != 0) {
        print_error(stdout, "state-load");
        return 0;
    }
    printf("{\"schema\":\"synapse.continuity.transfers/v1\",\"count\":%zu,\"transfers\":[",
           state.transfer_count);
    for (size_t i = 0; i < state.transfer_count; i++) {
        if (i) fputc(',', stdout);
        fputc('{', stdout);
        /* synapse_json_string emits the quotes itself, so a field is written as
         * key, colon, value with no extra quoting of its own. */
        synapse_json_string(stdout, "id");
        fputc(':', stdout);
        synapse_json_string(stdout, state.transfers[i].id);
        fputc(',', stdout);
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
    fflush(stdout);
    return 0;
}
static int dispatch_message(const uint8_t *payload, size_t len, int fd) {
    char command[64];
    if (continuity_msg_string(payload, len, "command", command, sizeof(command)) != 0) return -1;

    /* Message-shaped requests are versioned. A client that does not declare
     * the schema is only allowed the legacy read-only commands. */
    static const char *legacy[] = {"status", "providers", "capabilities", "peers", "routes",
                                   "state", "loopback", NULL};
    bool allowed = false;
    char schema[48];
    if (continuity_msg_string(payload, len, "schema", schema, sizeof(schema)) != 0 ||
        strcmp(schema, CONTINUITY_MSG_SCHEMA) != 0) {
        for (int i = 0; legacy[i]; i++)
            if (strcmp(command, legacy[i]) == 0) allowed = true;
        if (!allowed) return -1;
        return dispatch(command, OUTPUT_JSON);
    }

    if (strcmp(command, "clipboard.write") == 0) {
        char mime[CONTINUITY_MIME_LEN];
        char mime_default[CONTINUITY_MIME_LEN];
        if (continuity_msg_string(payload, len, "mime", mime, sizeof(mime)) != 0) {
            print_error(stdout, "mime-required");
            return 0;
        }
        (void)mime_default;
        if (fd < 0) {
            print_error(stdout, "payload-required");
            return 0;
        }
        return broker_write_clipboard_fd(fd, mime);
    }
    if (strcmp(command, "transfer.accept") == 0) {
        char id[64];
        char consent[16];
        if (continuity_msg_string(payload, len, "id", id, sizeof(id)) != 0) {
            print_error(stdout, "id-required");
            return 0;
        }
        if (continuity_msg_string(payload, len, "consent", consent, sizeof(consent)) != 0 ||
            strcmp(consent, "confirmed") != 0) {
            print_error(stdout, "consent-required");
            return 0;
        }
        return broker_apply_transfer(id);
    }
    if (strcmp(command, "transfer.save") == 0) {
        char id[64];
        char dest[SYNAPSE_PATH_MAX];
        char consent[16];
        char reason[64];
        uint64_t written = 0;
        if (continuity_msg_string(payload, len, "id", id, sizeof(id)) != 0) {
            print_error(stdout, "id-required");
            return 0;
        }
        if (continuity_msg_string(payload, len, "path", dest, sizeof(dest)) != 0) {
            print_error(stdout, "path-required");
            return 0;
        }
        if (continuity_msg_string(payload, len, "consent", consent, sizeof(consent)) != 0 ||
            strcmp(consent, "confirmed") != 0) {
            print_error(stdout, "consent-required");
            return 0;
        }
        if (!token_ok(id)) {
            print_error(stdout, "invalid-token");
            return 0;
        }
        if (continuity_transfer_save(id, dest, &written, reason, sizeof(reason)) != 0) {
            print_error(stdout, reason[0] ? reason : "save-failed");
            return 0;
        }
        printf("{\"schema\":\"synapse.continuity.transfer-save/v1\",\"id\":\"%s\",\"saved\":true,"
               "\"bytes\":%llu,\"path\":", id, (unsigned long long)written);
        synapse_json_string(stdout, dest);
        printf(",\"savedBy\":\"broker\"}\n");
        fflush(stdout);
        return 0;
    }
    if (strcmp(command, "transfer.list") == 0) return broker_list_transfers();
    if (strcmp(command, "message.notify") == 0) {
        char id[64];
        char raw[32];
        if (continuity_msg_string(payload, len, "id", id, sizeof(id)) != 0) {
            print_error(stdout, "id-required");
            return 0;
        }
        if (!message_token_ok(id)) {
            print_error(stdout, "invalid-token");
            return 0;
        }
        /* The notification itself was presented by the session helper; the
         * broker records the fact and the identifier the daemon returned. */
        uint32_t notify_id = 0;
        if (continuity_scan_number(payload, len, "notifyId", raw, sizeof(raw)) == 0)
            notify_id = (uint32_t)strtoul(raw, NULL, 10);
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            print_error(stdout, "state-path");
            return 0;
        }
        continuity_state st;
        if (continuity_state_load_or_init(&st, state_path) != 0) {
            print_error(stdout, "state-load");
            return 0;
        }
        continuity_message msg;
        if (continuity_state_find_message(&st, id, &msg) != 0) {
            print_error(stdout, "unknown-message");
            return 0;
        }
        if (continuity_state_mark_notified(&st, id, (uint64_t)time(NULL), notify_id) != 0) {
            print_error(stdout, "notify-record");
            return 0;
        }
        if (continuity_state_save(&st, state_path) != 0) {
            print_error(stdout, "state-save");
            return 0;
        }
        printf("{\"schema\":\"synapse.continuity.message-notify/v1\",\"id\":\"%s\","
               "\"notified\":true,\"notifyId\":%u,\"notifiedBy\":\"session\","
               "\"recordedBy\":\"broker\"}\n", id, (unsigned)notify_id);
        fflush(stdout);
        return 0;
    }

    if (strcmp(command, "device") == 0) {
        continuity_device device;
        if (continuity_device_probe(&device) != 0) {
            print_error(stdout, "device-probe");
            return 0;
        }
        return continuity_print_device(&device, OUTPUT_JSON);
    }
    if (strcmp(command, "identity") == 0) {
        char sdir[SYNAPSE_PATH_MAX];
        continuity_identity_key lid;
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
            continuity_trust_load_or_create_identity(sdir, &lid) != 0) {
            print_error(stdout, "identity-load");
            return 0;
        }
        printf("{\"schema\":\"synapse.continuity.identity/v1\",\"peerId\":\"%s\","
               "\"algorithm\":\"ed25519\",\"pubkeyHex\":\"%s\",\"fingerprint\":\"%s\"}\n",
               lid.peer_id, lid.pub_hex, lid.fingerprint);
        fflush(stdout);
        continuity_trust_wipe_identity(&lid);
        return 0;
    }
    if (strcmp(command, "peers.status") == 0) {
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            print_error(stdout, "state-path");
            return 0;
        }
        continuity_state st;
        if (continuity_state_load_or_init(&st, state_path) != 0) {
            print_error(stdout, "state-load");
            return 0;
        }
        return continuity_print_peer_status(&st, OUTPUT_JSON);
    }

    if (strcmp(command, "messages") == 0) return broker_list_messages();
    if (strcmp(command, "message.dismiss") == 0) {
        char id[64];
        char consent[16];
        if (continuity_msg_string(payload, len, "id", id, sizeof(id)) != 0) {
            print_error(stdout, "id-required");
            return 0;
        }
        if (continuity_msg_string(payload, len, "consent", consent, sizeof(consent)) != 0 ||
            strcmp(consent, "confirmed") != 0) {
            print_error(stdout, "consent-required");
            return 0;
        }
        if (!message_token_ok(id)) {
            print_error(stdout, "invalid-token");
            return 0;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            print_error(stdout, "state-path");
            return 0;
        }
        continuity_state st;
        if (continuity_state_load_or_init(&st, state_path) != 0) {
            print_error(stdout, "state-load");
            return 0;
        }
        continuity_message msg;
        if (continuity_state_find_message(&st, id, &msg) != 0) {
            print_error(stdout, "unknown-message");
            return 0;
        }
        if (continuity_state_remove_message(&st, id) != 0) {
            print_error(stdout, "dismiss-failed");
            return 0;
        }
        if (continuity_state_save(&st, state_path) != 0) {
            print_error(stdout, "state-save");
            return 0;
        }
        printf("{\"schema\":\"synapse.continuity.message-dismiss/v1\",\"id\":\"%s\","
               "\"dismissed\":true,\"dismissedBy\":\"broker\"}\n", id);
        fflush(stdout);
        return 0;
    }


    for (int i = 0; legacy[i]; i++)
        if (strcmp(command, legacy[i]) == 0) allowed = true;
    if (!allowed) return -1;
    return dispatch(command, OUTPUT_JSON);
}

static int dispatch_capture_message(const uint8_t *payload, size_t len, int fd, char *out, size_t cap) {
    FILE *saved_stdout = stdout;
    char *mem = NULL;
    size_t mem_len = 0;
    FILE *stream = open_memstream(&mem, &mem_len);
    if (!stream) return -1;
    stdout = stream;
    int rc = dispatch_message(payload, len, fd);
    if (fflush(stream) != 0) rc = -1;
    stdout = saved_stdout;
    if (fclose(stream) != 0) rc = -1;
    /* fclose leaves the buffer owned by the caller even when nothing was
     * written, so every return below has to release it: a refused request
     * would otherwise leak one buffer per connection. */
    if (!mem || !mem[0]) {
        free(mem);
        return -1;
    }
    size_t copy = mem_len < cap - 1 ? mem_len : cap - 1;
    memcpy(out, mem, copy);
    out[copy] = '\0';
    free(mem);
    return rc;
}

static void handle_connection(int conn, uint8_t *request_buf, size_t request_cap) {
    continuity_frame frame;
    int payload_fd = -1;
    if (continuity_ipc_recv(conn, request_buf, request_cap, &frame, &payload_fd) != 0) {
        if (payload_fd >= 0) close(payload_fd);
        close(conn);
        return;
    }
    char *response = malloc(DAEMON_RESPONSE_LIMIT);
    if (!response) {
        if (payload_fd >= 0) close(payload_fd);
        close(conn);
        return;
    }
    const char err[] = "{\"schema\":\"synapse.continuity.error/v1\",\"error\":\"unknown-command\"}\n";
    char *body = (char *)err;
    size_t body_len = sizeof(err) - 1;
    if (dispatch_capture_message(frame.payload, frame.length, payload_fd, response,
                                DAEMON_RESPONSE_LIMIT) == 0) {
        body = response;
        body_len = strlen(response);
    }
    const continuity_frame reply = {
        .type = CONTINUITY_MSG_RESPONSE, .flags = 0, .seq = frame.seq,
        .length = (uint32_t)body_len, .payload = (const uint8_t *)body,
    };
    (void)continuity_ipc_send(conn, &reply, -1);
    free(response);
    if (payload_fd >= 0) close(payload_fd);
    close(conn);
}


static int mkdir_p(const char *path) {
    char tmp[SYNAPSE_PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;
    return 0;
}

/* Turn a spooled message payload into an inbox record. The declared MIME is
 * what selects this path, so a peer cannot smuggle a message claim into a
 * binary transfer without declaring the message MIME. The document is parsed
 * under the envelope rules (insignificant whitespace tolerated, malformed
 * document rejected) and every field is bounded: a message body is data that
 * is never executed, opened or written into a clipboard by its arrival. */
static int record_peer_message(uint64_t len, const char *peer_id, const char *pending,
                               const char *state_path, bool origin_proven, const char *trust,
                               bool encrypted) {
#define MSG_FAIL(reason_text) do { \
        fprintf(stderr, "synapse-continuityd: message receive failed reason=%s\n", (reason_text)); \
        unlink(pending); \
        return -1; \
    } while (0)
    if (len == 0 || len > CONTINUITY_MESSAGE_DOC_MAX) MSG_FAIL("message-too-large");
    /* The payload descriptor is closed by the spool copy above, so the
     * document is read back from the spool file itself: same bytes, owned by
     * this process in a 0600 file inside a 0700 directory. */
    char doc[CONTINUITY_MESSAGE_DOC_MAX + 1];
    int dfd = open(pending, O_RDONLY);
    if (dfd < 0) MSG_FAIL("message-read");
    ssize_t got = read(dfd, doc, sizeof(doc) - 1);
    close(dfd);
    if (got < 0 || (size_t)got != (size_t)len) MSG_FAIL("message-read");
    doc[got] = '\0';

    const uint8_t *bytes = (const uint8_t *)doc;
    char kind[CONTINUITY_MESSAGE_KIND_LEN];
    char body[CONTINUITY_MESSAGE_BODY_MAX + 1];
    char title[CONTINUITY_MESSAGE_TITLE_LEN];
    if (continuity_scan_string(bytes, (size_t)got, "kind", kind, sizeof(kind)) != 0) MSG_FAIL("message-kind");
    if (continuity_scan_string(bytes, (size_t)got, "body", body, sizeof(body)) != 0) MSG_FAIL("message-body");
    if (continuity_scan_string(bytes, (size_t)got, "title", title, sizeof(title)) != 0) {
        /* A title is presentation context, so an absent one is legitimate. It
         * has to be an absent key, not a malformed document: the scanner
         * returns -1 for both, and a hostile document must not pass. */
        if (strstr(doc, "\"title\":") == NULL) title[0] = '\0';
        else MSG_FAIL("message-title");
    }

    if (strcmp(kind, "text") != 0 && strcmp(kind, "url") != 0) MSG_FAIL("message-kind");
    if (body[0] == '\0') MSG_FAIL("message-body");
    if (strnlen(body, CONTINUITY_MESSAGE_BODY_MAX + 1) > CONTINUITY_MESSAGE_BODY_MAX) MSG_FAIL("message-body");
    /* Control characters have no place in a message body: a tab and a newline
     * are legitimate text, anything else (escape, bell, NUL-injection) is a
     * hostile string that must not reach a presentation surface. */
    for (const char *c = body; *c; c++) {
        unsigned char ch = (unsigned char)*c;
        if (ch < 0x20u && ch != '\n' && ch != '\t') MSG_FAIL("message-body");
    }
    /* A URL body is data, never fetched. Requiring the authority separator is
     * not a URI parser, it is a check that the sender meant what the kind says. */
    if (strcmp(kind, "url") == 0 && strstr(body, "://") == NULL) MSG_FAIL("message-url");

    char state_path_copy[SYNAPSE_PATH_MAX];
    snprintf(state_path_copy, sizeof(state_path_copy), "%s", state_path);
    continuity_state st;
    if (continuity_state_load_or_init(&st, state_path_copy) != 0) MSG_FAIL("state-load");

    unsigned seed = ((unsigned)time(NULL) << 1) ^ (unsigned)getpid() ^ (unsigned)len;
    char id[64];
    snprintf(id, sizeof(id), "message-%llu-%04x", (unsigned long long)time(NULL), seed & 0xFFFFu);

    /* Origin honesty is carried from the transport, never claimed by the peer:
     * the native transport reports unproven and unattested until pairing. */
    /* bytes is the message content, not the JSON document that carried it:
     * an operator reading an inbox wants to know how long the message is. */
    const char *trust_label = (origin_proven && trust && strcmp(trust, "verified") == 0)
                                  ? "verified"
                                  : "unattested";
    if (continuity_state_add_message(&st, id, peer_id, kind, title, body, (uint64_t)strlen(body),
                                     origin_proven, trust_label) != 0)
        MSG_FAIL("message-add");
    if (continuity_state_save(&st, state_path_copy) != 0) MSG_FAIL("state-save");

    /* The spool is removed immediately: a message has no apply path that could
     * later consume the file, so keeping it would retain remote content in the
     * state directory without any record pointing at it. */
    if (unlink(pending) != 0) fprintf(stderr, "synapse-continuityd: message spool unlink failed errno=%d (%s)\n",
                                      errno, strerror(errno));

    printf("{\"schema\":\"synapse.continuity.message-receive/v1\",\"id\":\"%s\",\"peer\":\"%s\","
           "\"kind\":\"%s\",\"bytes\":%llu,\"trust\":\"%s\",\"originProven\":%s,\"encrypted\":%s}\n",
           id, peer_id, kind, (unsigned long long)len, trust_label,
           origin_proven ? "true" : "false", encrypted ? "true" : "false");
    fflush(stdout);
    return 0;
}

/* Store a status report a peer chose to share. The document is parsed under
 * the envelope rules and the report replaces any older one from the same peer
 * identifier: a status document describes the machine as it is now, so
 * keeping history would present stale values as current. Every field stays
 * untrusted display data, and origin honesty comes from the transport. */
static int record_peer_status(uint64_t len, const char *peer_id, const char *pending,
                              const char *state_path, bool origin_proven, const char *trust,
                              bool encrypted) {
#define STATUS_FAIL(reason_text) do { \
        fprintf(stderr, "synapse-continuityd: status receive failed reason=%s\n", (reason_text)); \
        unlink(pending); \
        return -1; \
    } while (0)
    if (len == 0 || len > CONTINUITY_DEVICE_DOC_MAX) STATUS_FAIL("status-too-large");
    char doc[CONTINUITY_DEVICE_DOC_MAX + 1];
    int dfd = open(pending, O_RDONLY);
    if (dfd < 0) STATUS_FAIL("status-read");
    ssize_t got = read(dfd, doc, sizeof(doc) - 1);
    close(dfd);
    if (got < 0 || (size_t)got != (size_t)len) STATUS_FAIL("status-read");
    doc[got] = '\0';

    continuity_device report;
    if (continuity_device_report_parse(doc, (size_t)got, &report) != 0) STATUS_FAIL("status-document");
    /* The report is keyed by the identity the transport declared, not by the
     * identifier the document chose to carry: a report must not be able to
     * rename the peer it is stored under, and a fixture or a single-host rig
     * that names a stand-in on the handshake must not be refused for writing
     * its own machine identifier in the body. The document value stays
     * visible as data, and the parser has already bounded it. */
    const char *trust_label = (origin_proven && trust && strcmp(trust, "verified") == 0)
                                  ? "verified"
                                  : "unattested";
    snprintf(report.peer, sizeof(report.peer), "%s", peer_id);
    report.origin_proven = origin_proven;
    snprintf(report.trust, sizeof(report.trust), "%s", trust_label);

    char path_copy[SYNAPSE_PATH_MAX];
    snprintf(path_copy, sizeof(path_copy), "%s", state_path);
    continuity_state st;
    if (continuity_state_load_or_init(&st, path_copy) != 0) STATUS_FAIL("state-load");
    if (continuity_state_put_peer_status(&st, &report) != 0) STATUS_FAIL("status-stale");
    if (continuity_state_save(&st, path_copy) != 0) STATUS_FAIL("state-save");

    /* The spool is removed: a stored report is the record, and nothing later
     * could consume the file. */
    if (unlink(pending) != 0)
        fprintf(stderr, "synapse-continuityd: status spool unlink failed errno=%d (%s)\n", errno,
                strerror(errno));

    printf("{\"schema\":\"synapse.continuity.device-receive/v1\",\"peer\":\"%s\",\"bytes\":%llu,"
           "\"hostname\":\"%s\",\"trust\":\"%s\",\"originProven\":%s,\"encrypted\":%s}\n",
           peer_id, (unsigned long long)len, report.hostname, trust_label,
           origin_proven ? "true" : "false", encrypted ? "true" : "false");
    fflush(stdout);
    return 0;
}

static int handle_native_peer(int peer, const char *source_addr, bool crypto_required,
                              uint8_t *buf, size_t cap) {
    (void)buf;
    (void)cap;
    char peer_id[CONTINUITY_PEER_ID_LEN];
    char mime[CONTINUITY_MIME_LEN];
    char fingerprint[CONTINUITY_FINGERPRINT_LEN] = "";
    char trust[16] = "unattested";
    char crypto_reason[64] = "";
    bool origin_proven = false;
    bool encrypted = false;
    int pfd = -1;
    uint64_t len = 0;

    if (crypto_required) {
        char sdir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
            continuity_crypto_peer_receive(peer, sdir, true, peer_id, sizeof(peer_id),
                                           mime, sizeof(mime), &pfd, &len,
                                           fingerprint, sizeof(fingerprint),
                                           &origin_proven, trust, sizeof(trust),
                                           crypto_reason, sizeof(crypto_reason)) != 0) {
            fprintf(stderr, "synapse-continuityd: encrypted peer rejected source=%s reason=%s\n",
                    (source_addr && source_addr[0]) ? source_addr : "unknown",
                    crypto_reason[0] ? crypto_reason : "handshake-failed");
            close(peer);
            return -1;
        }
        encrypted = true;
    } else {
        if (continuity_native_peer_receive(peer, peer_id, sizeof(peer_id), mime, sizeof(mime), &pfd, &len) != 0) {
            fprintf(stderr, "synapse-continuityd: peer receive failed reason=%s errno=%d (%s)\n",
                    continuity_native_peer_last_reason(), errno, strerror(errno));
            close(peer);
            return -1;
        }
    }
    close(peer);

    /* A token must be unique and unguessable enough to survive same-second
     * arrivals; a timestamp alone silently overwrote earlier payloads. */
    unsigned seed = ((unsigned)time(NULL) << 1) ^ (unsigned)getpid() ^ (unsigned)len;
    char id[64];
    snprintf(id, sizeof(id), "transfer-%llu-%04x", (unsigned long long)time(NULL), seed & 0xFFFFu);

    /* The declared identity is display data, and the source address is the only
     * independent observation of where the bytes arrived from. The broker
     * reports both and claims no correlation: the persisted peer record carries
     * no address by design, so a match would require either persisting
     * reachability data or making the broker run discovery on a timer, and
     * neither is a decision this slice takes silently. */
    fprintf(stderr, "synapse-continuityd: payload arrived id=%s declared-peer=%s observed-source=%s\n",
            id, peer_id[0] ? peer_id : "(none)", (source_addr && source_addr[0]) ? source_addr : "unknown");

    char pending[SYNAPSE_PATH_MAX];
    if (continuity_pending_path(pending, sizeof(pending), id) != 0) {
        fprintf(stderr, "synapse-continuityd: pending path failed errno=%d (%s)\n", errno, strerror(errno));
        close(pfd);
        return -1;
    }
    const char *slash = strrchr(pending, '/');
    if (slash) {
        char dir[SYNAPSE_PATH_MAX];
        snprintf(dir, sizeof(dir), "%.*s", (int)(slash - pending), pending);
        if (mkdir_p(dir) != 0) {
            fprintf(stderr, "synapse-continuityd: pending mkdir failed errno=%d (%s)\n", errno, strerror(errno));
            close(pfd);
            return -1;
        }
    }
    int ofd = open(pending, O_WRONLY | O_CREAT | O_TRUNC | O_EXCL, 0600);
    if (ofd < 0) {
        fprintf(stderr, "synapse-continuityd: pending open failed errno=%d (%s)\n", errno, strerror(errno));
        close(pfd);
        return -1;
    }
    if (lseek(pfd, 0, SEEK_SET) < 0) {
        fprintf(stderr, "synapse-continuityd: pending lseek failed errno=%d (%s)\n", errno, strerror(errno));
        close(ofd);
        unlink(pending);
        close(pfd);
        return -1;
    }
    uint8_t chunk[4096];
    ssize_t n;
    uint64_t written = 0;
    while ((n = read(pfd, chunk, sizeof(chunk))) > 0) {
        if (write(ofd, chunk, (size_t)n) != n) {
            fprintf(stderr, "synapse-continuityd: pending write failed errno=%d (%s)\n", errno, strerror(errno));
            close(ofd);
            unlink(pending);
            close(pfd);
            return -1;
        }
        written += (uint64_t)n;
    }
    close(ofd);
    close(pfd);
    /* A truncated spool is a failed transfer, never a partial pending record. */
    if (written != len) {
        fprintf(stderr, "synapse-continuityd: pending incomplete wrote=%llu declared=%llu\n",
                (unsigned long long)written, (unsigned long long)len);
        unlink(pending);
        return -1;
    }

    char state_path[SYNAPSE_PATH_MAX];
    if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
        fprintf(stderr, "synapse-continuityd: state path failed errno=%d (%s)\n", errno, strerror(errno));
        unlink(pending);
        return -1;
    }
    continuity_state state;
    if (continuity_state_load_or_init(&state, state_path) != 0) {
        fprintf(stderr, "synapse-continuityd: state load failed errno=%d (%s)\n", errno, strerror(errno));
        unlink(pending);
        return -1;
    }
    /* A message is an inbox item, not a payload awaiting apply: the declared
     * MIME selects this path, the record replaces the spool, and the rest of
     * the transfer machinery (consent, apply, save) does not apply to it. */
    if (strcmp(mime, CONTINUITY_MESSAGE_MIME) == 0) {
        /* pfd is already closed by the spool copy; the branch works on the
         * spooled file only. */
        return record_peer_message(len, peer_id, pending, state_path, origin_proven, trust, encrypted);
    }
    if (strcmp(mime, CONTINUITY_DEVICE_MIME) == 0)
        return record_peer_status(len, peer_id, pending, state_path, origin_proven, trust, encrypted);
    /* The declared MIME is stored so consent can show what will be applied and
     * so the apply path can validate it. Authenticated peers carry verified trust. */
    if (continuity_state_add_transfer_attested(&state, id, peer_id, mime[0] ? mime : "text/plain",
                                               len, pending, origin_proven, trust) != 0) {
        fprintf(stderr, "synapse-continuityd: transfer add failed errno=%d (%s)\n", errno, strerror(errno));
        unlink(pending);
        return -1;
    }
    if (continuity_state_save(&state, state_path) != 0) {
        fprintf(stderr, "synapse-continuityd: state save failed errno=%d (%s)\n", errno, strerror(errno));
        unlink(pending);
        return -1;
    }

    printf("{\"schema\":\"synapse.continuity.peer-receive/v1\",\"id\":\"%s\",\"peer\":\"%s\","
           "\"bytes\":%llu,\"pending\":\"%s\",\"trust\":\"%s\",\"originProven\":%s,\"encrypted\":%s}\n",
           id, peer_id, (unsigned long long)len, pending, trust,
           origin_proven ? "true" : "false", encrypted ? "true" : "false");
    fflush(stdout);
    return 0;
}

static int parse_flagged(int argc, char **argv, const char *key, const char **value) {
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], key) == 0) {
            *value = argv[i + 1];
            return i + 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    uint32_t mdns_major = synapse_mdns_api_major();
    if (mdns_major != SYNAPSE_MDNS_API_MAJOR) {
        fprintf(stderr, "synapse-continuityd: unsupported libsynapse-mdns API major=%u (expected=1)\n",
                (unsigned)mdns_major);
        return 2;
    }
    const char *socket_arg = NULL;
    const char *tcp_port_arg = NULL;
    const char *bind_arg = NULL;
    const char *mdns_arg = NULL;
    const char *crypto_arg = NULL;

    if (!parse_flagged(argc, argv, "--socket", &socket_arg)) {
        /* Backward compatible form: a bare first argument is the socket path.
         * A flag in that position is never treated as a path, so a mistyped
         * invocation cannot create a socket file named after the flag. */
        if (argc >= 2 && argv[1][0] != '-') socket_arg = argv[1];
    }
    (void)parse_flagged(argc, argv, "--tcp-port", &tcp_port_arg);
    (void)parse_flagged(argc, argv, "--bind", &bind_arg);
    (void)parse_flagged(argc, argv, "--mdns", &mdns_arg);
    (void)parse_flagged(argc, argv, "--crypto", &crypto_arg);

    /* Reject unknown flags before any mutation so a typo cannot silently
     * change the listening surface. */
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-') continue;
        if (strcmp(argv[i], "--socket") == 0 || strcmp(argv[i], "--tcp-port") == 0 ||
            strcmp(argv[i], "--bind") == 0 || strcmp(argv[i], "--mdns") == 0 ||
            strcmp(argv[i], "--crypto") == 0) {
            i++;
            continue;
        }
        fprintf(stderr, "synapse-continuityd: unknown flag %s\n", argv[i]);
        return 2;
    }

    bool crypto_required = false;
    if (crypto_arg) {
        if (strcmp(crypto_arg, "required") == 0) crypto_required = true;
        else if (strcmp(crypto_arg, "legacy") == 0) crypto_required = false;
        else {
            fputs("synapse-continuityd: --crypto accepts required or legacy\n", stderr);
            return 2;
        }
    }

    char path[SYNAPSE_PATH_MAX];
    if (socket_arg) {
        if (socket_arg[0] != '/' || strnlen(socket_arg, SYNAPSE_PATH_MAX) >= SYNAPSE_PATH_MAX) {
            fputs("synapse-continuityd: --socket requires an absolute path\n", stderr);
            return 2;
        }
        snprintf(path, sizeof(path), "%s", socket_arg);
    } else if (continuity_socket_path(path, sizeof(path)) != 0) {
        fputs("synapse-continuityd: cannot resolve socket path\n", stderr);
        return 2;
    }

    /* The runtime directory may not exist yet (fresh boot, first run, or a
     * test rig with an isolated state dir). Creating it here is the difference
     * between a daemon that starts and one that fails with ENOENT. */
    char socket_dir[SYNAPSE_PATH_MAX];
    const char *socket_slash = strrchr(path, '/');
    if (!socket_slash) {
        fputs("synapse-continuityd: socket path must be absolute\n", stderr);
        return 2;
    }
    snprintf(socket_dir, sizeof(socket_dir), "%.*s", (int)(socket_slash - path), path);
    if (mkdir_p(socket_dir) != 0) {
        fprintf(stderr, "synapse-continuityd: cannot create socket directory %s errno=%d\n", socket_dir, errno);
        return 2;
    }

    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (strnlen(path, sizeof(address.sun_path)) >= sizeof(address.sun_path)) {
        fputs("synapse-continuityd: socket path too long\n", stderr);
        return 2;
    }
    memcpy(address.sun_path, path, strnlen(path, sizeof(address.sun_path)));

    /* The daemon owns exactly one listener at this path. Refusing to displace
     * a live socket avoids a second daemon silently unlinking the first one. */
    struct stat existing;
    if (stat(path, &existing) == 0) {
        int probe = socket(AF_UNIX, SOCK_STREAM, 0);
        if (probe >= 0) {
            struct timeval tv = {.tv_sec = 0, .tv_usec = 200000};
            (void)setsockopt(probe, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            (void)setsockopt(probe, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            int connected = connect(probe, (struct sockaddr *)&address, sizeof(address));
            close(probe);
            if (connected == 0) {
                fprintf(stderr, "synapse-continuityd: another broker is already listening on %s\n", path);
                return 2;
            }
        }
        unlink(path);
    }

    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0) {
        perror("socket");
        return 2;
    }
    int one = 1;
    (void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0) {
        fprintf(stderr, "synapse-continuityd: bind failed path=%s errno=%d (%s)\n", path, errno, strerror(errno));
        close(listener);
        return 2;
    }
    if (chmod(path, 0700) != 0) {
        perror("chmod");
        close(listener);
        unlink(path);
        return 2;
    }
    if (listen(listener, DAEMON_LISTEN_BACKLOG) != 0) {
        perror("listen");
        close(listener);
        unlink(path);
        return 2;
    }

    uint8_t *request_buf = malloc(DAEMON_RESPONSE_LIMIT);
    if (!request_buf) {
        close(listener);
        unlink(path);
        return 2;
    }

    /* Native TCP peer listener. It exists only when explicitly requested: an
     * unauthenticated remote surface must never be the default. */
    int tcp_listener = -1;
    uint16_t tcp_port = 0;
    if (tcp_port_arg) {
        long requested = strtol(tcp_port_arg, NULL, 10);
        if (requested <= 0 || requested > 65535) {
            fprintf(stderr, "synapse-continuityd: invalid --tcp-port\n");
            free(request_buf);
            close(listener);
            unlink(path);
            return 2;
        }
        if (bind_arg && strcmp(bind_arg, "127.0.0.1") == 0) {
            if (continuity_native_server_start_loopback_port(&tcp_listener, (uint16_t)requested) != 0) {
                fprintf(stderr, "synapse-continuityd: loopback peer listener failed errno=%d (%s)\n", errno, strerror(errno));
                free(request_buf);
                close(listener);
                unlink(path);
                return 2;
            }
            tcp_port = (uint16_t)requested;
        } else if (bind_arg) {
            fprintf(stderr, "synapse-continuityd: --bind accepts only 127.0.0.1 for now\n");
            free(request_buf);
            close(listener);
            unlink(path);
            return 2;
        } else {
            if (continuity_native_server_start_lan_port(&tcp_listener, (uint16_t)requested) != 0) {
                fprintf(stderr, "synapse-continuityd: peer listener failed errno=%d (%s)\n", errno, strerror(errno));
                free(request_buf);
                close(listener);
                unlink(path);
                return 2;
            }
            tcp_port = (uint16_t)requested;
        }
    }

    if (mdns_arg && strcmp(mdns_arg, "on") != 0 && strcmp(mdns_arg, "off") != 0) {
        fprintf(stderr, "synapse-continuityd: --mdns accepts on or off\n");
        free(request_buf);
        close(listener);
        if (tcp_listener >= 0) close(tcp_listener);
        unlink(path);
        return 2;
    }
    int mdns_enabled = !mdns_arg || strcmp(mdns_arg, "on") == 0;

    continuity_native_advertise_handle adv_handle;
    memset(&adv_handle, 0, sizeof(adv_handle));
    /* The persistent advertisement is owned by the broker loop: it must keep
     * servicing the avahi client, otherwise the service would disappear after a
     * one-shot window. */
    if (tcp_listener >= 0 && mdns_enabled) (void)continuity_native_advertise_start(&adv_handle, tcp_port);

    /* The log follows changes, so the startup state is the baseline it compares
     * against. Reporting it once at startup would duplicate the banner. */
    bool adv_reported_committed = adv_handle.committed;
    char adv_reported_reason[64] = "none";
    {
        bool ignored_committed = false;
        uint32_t ignored_attempts = 0;
        if (continuity_native_advertise_handle_state(&adv_handle, &ignored_committed,
                                                    &ignored_attempts, adv_reported_reason,
                                                    sizeof(adv_reported_reason)))
            (void)ignored_committed;
        else
            memset(adv_reported_reason, 0, sizeof(adv_reported_reason));
    }

    char local_peer_id[64] = "";
    char local_fp[CONTINUITY_FINGERPRINT_LEN] = "";
    if (crypto_required) {
        char sdir[SYNAPSE_PATH_MAX];
        continuity_identity_key lid;
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
            continuity_trust_load_or_create_identity(sdir, &lid) != 0) {
            fputs("synapse-continuityd: failed to initialize Ed25519 identity for --crypto required\n", stderr);
            continuity_native_advertise_stop(&adv_handle);
            if (tcp_listener >= 0) close(tcp_listener);
            close(listener);
            unlink(path);
            free(request_buf);
            return 2;
        }
        snprintf(local_peer_id, sizeof(local_peer_id), "%s", lid.peer_id);
        snprintf(local_fp, sizeof(local_fp), "%s", lid.fingerprint);
        continuity_trust_wipe_identity(&lid);
    }

    /* The broker always announces readiness on stdout, whether or not a peer
     * listener exists. A caller that blocks waiting for this line must never
     * wait for a process that is already running. */
    if (tcp_listener >= 0) {
        printf("{\"schema\":\"synapse.continuity.daemon/v1\",\"tcpPort\":%u,\"advertised\":%s,\"mdns\":\"%s\",\"advertiseReason\":\"%s\",\"crypto\":\"%s\",\"peerId\":\"%s\",\"fingerprint\":\"%s\"}\n",
               (unsigned)tcp_port,
               (mdns_enabled && adv_handle.committed) ? "true" : "false",
               mdns_enabled ? "on" : "off",
               continuity_native_advertise_last_reason(),
               crypto_required ? "required" : "legacy",
               local_peer_id,
               local_fp);
        fflush(stdout);
    } else {
        printf("{\"schema\":\"synapse.continuity.daemon/v1\",\"tcpPort\":null,\"advertised\":false,\"mdns\":\"%s\",\"crypto\":\"%s\"}\n",
               mdns_enabled ? "on" : "off",
               crypto_required ? "required" : "legacy");
        fflush(stdout);
    }

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_signal;
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    struct sigaction ignore_action;
    memset(&ignore_action, 0, sizeof(ignore_action));
    ignore_action.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ignore_action, NULL);

    for (;;) {
        struct pollfd pfds[3];
        nfds_t n = 0;
        pfds[n].fd = listener;
        pfds[n].events = POLLIN;
        n++;
        if (tcp_listener >= 0) {
            pfds[n].fd = tcp_listener;
            pfds[n].events = POLLIN;
            n++;
        }
        int r = poll(pfds, n, 1000);
        /* Capture the poll result before anything else runs. The advertisement
         * block below calls into libc, and libc may set errno on success as
         * well as failure; reading errno after it would make the EINTR test
         * report somebody else's error. */
        const int poll_errno = (r < 0) ? errno : 0;
        /* Non-blocking service of the mDNS client on every pass, so a
         * long-lived advertisement keeps reacting to avahi-daemon events. */
        (void)continuity_native_advertise_iterate(&adv_handle);
        if (tcp_listener >= 0 && mdns_enabled) {
            /* A withdrawal or a failed re-establishment is reported once per
             * change, not once per pass: an operator needs to learn that a peer
             * stopped being able to find this broker, and the reason, without
             * the log turning into a loop counter. */
            bool now_committed = false;
            uint32_t attempts = 0;
            char adv_reason_buf[64] = "none";
            if (continuity_native_advertise_handle_state(&adv_handle, &now_committed, &attempts,
                                                        adv_reason_buf, sizeof(adv_reason_buf))) {
                if (now_committed != adv_reported_committed ||
                    strcmp(adv_reason_buf, adv_reported_reason) != 0) {
                    adv_reported_committed = now_committed;
                    snprintf(adv_reported_reason, sizeof(adv_reported_reason), "%s", adv_reason_buf);
                    fprintf(stderr,
                            "synapse-continuityd: advertisement state changed committed=%s "
                            "reason=%s attempts=%u\n",
                            now_committed ? "true" : "false", adv_reason_buf, (unsigned)attempts);
                    fflush(stderr);
                }
            }
        }
        if (daemon_stop) break;
        if (r < 0) {
            if (poll_errno == EINTR) continue;
            break;
        }
        for (nfds_t i = 0; i < n; i++) {
            if (!(pfds[i].revents & POLLIN)) continue;
            if (pfds[i].fd == listener) {
                int conn = accept(listener, NULL, NULL);
                if (conn < 0) continue;
                struct timeval tv = {.tv_sec = DAEMON_SOCKET_TIMEOUT_MS / 1000,
                                     .tv_usec = (DAEMON_SOCKET_TIMEOUT_MS % 1000) * 1000};
                (void)setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                (void)setsockopt(conn, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                struct ucred credential;
                socklen_t credential_len = sizeof(credential);
                if (getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &credential, &credential_len) != 0 ||
                    credential.uid != getuid()) {
                    close(conn);
                    continue;
                }
                handle_connection(conn, request_buf, DAEMON_RESPONSE_LIMIT);
            } else if (tcp_listener >= 0 && pfds[i].fd == tcp_listener) {
                /* The source address of a peer connection is reachability data,
                 * and it is the only independent observation of where the bytes
                 * actually came from. Discarding it meant a broker could report
                 * a declared identity without ever noticing that the same
                 * identity was discovered somewhere else. */
                struct sockaddr_storage ss;
                socklen_t ss_len = sizeof(ss);
                int peer = accept(tcp_listener, (struct sockaddr *)&ss, &ss_len);
                if (peer < 0) continue;
                char source[CONTINUITY_ADDR_LEN] = "unknown";
                if (ss.ss_family == AF_INET) {
                    struct sockaddr_in *v4 = (struct sockaddr_in *)(void *)&ss;
                    if (inet_ntop(AF_INET, &v4->sin_addr, source, sizeof(source)))
                        source[CONTINUITY_ADDR_LEN - 1] = '\0';
                } else if (ss.ss_family == AF_INET6) {
                    struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)(void *)&ss;
                    if (inet_ntop(AF_INET6, &v6->sin6_addr, source, sizeof(source)))
                        source[CONTINUITY_ADDR_LEN - 1] = '\0';
                }
                (void)handle_native_peer(peer, source, crypto_required, request_buf, DAEMON_RESPONSE_LIMIT);
            }
        }
    }

    continuity_native_advertise_stop(&adv_handle);
    if (tcp_listener >= 0) close(tcp_listener);
    close(listener);
    unlink(path);
    free(request_buf);
    return 0;
}
