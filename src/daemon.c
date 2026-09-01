// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <synapse/core.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define DAEMON_RESPONSE_LIMIT (1U * 1024U * 1024U)
#define DAEMON_LISTEN_BACKLOG 8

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

static int dispatch_capture(const char *command, char *out, size_t cap) {
    int fds[2];
    if (pipe(fds) != 0) return -1;
    int saved = dup(STDOUT_FILENO);
    if (saved < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (dup2(fds[1], STDOUT_FILENO) < 0) {
        close(fds[0]);
        close(fds[1]);
        close(saved);
        return -1;
    }
    close(fds[1]);
    int rc = dispatch(command, OUTPUT_JSON);
    fflush(stdout);
    if (dup2(saved, STDOUT_FILENO) < 0) {
        rc = -1;
    }
    close(saved);
    size_t filled = 0;
    ssize_t r;
    while ((r = read(fds[0], out + filled, cap - 1 - filled)) > 0 && filled < cap - 1)
        filled += (size_t)r;
    out[filled] = '\0';
    close(fds[0]);
    return rc;
}

static int read_frame(int conn, uint8_t *buf, size_t cap, uint32_t *seq, size_t *payload_len) {
    uint8_t header[CONTINUITY_FRAME_HEADER];
    size_t off = 0;
    while (off < sizeof(header)) {
        ssize_t r = read(conn, header + off, sizeof(header) - off);
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    if (memcmp(header, CONTINUITY_IPC_MAGIC, 4) != 0) return -1;
    if (header[4] != CONTINUITY_IPC_VERSION) return -1;
    uint32_t length = (uint32_t)header[12] | ((uint32_t)header[13] << 8) | ((uint32_t)header[14] << 16) | ((uint32_t)header[15] << 24);
    if (length > cap) return -1;
    off = 0;
    while (off < length) {
        ssize_t r = read(conn, buf + off, length - off);
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    *seq = (uint32_t)header[8] | ((uint32_t)header[9] << 8) | ((uint32_t)header[10] << 16) | ((uint32_t)header[11] << 24);
    *payload_len = length;
    return 0;
}

static int write_frame(int conn, const char *payload, size_t len, uint32_t seq) {
    const continuity_frame frame = {
        .type = CONTINUITY_MSG_RESPONSE,
        .flags = 0,
        .seq = seq,
        .length = (uint32_t)len,
        .payload = (const uint8_t *)payload,
    };
    uint8_t *buf = malloc(CONTINUITY_FRAME_HEADER + len);
    if (!buf) return -1;
    size_t out_len = 0;
    if (continuity_frame_encode(&frame, buf, CONTINUITY_FRAME_HEADER + len, &out_len) != 0) {
        free(buf);
        return -1;
    }
    size_t off = 0;
    while (off < out_len) {
        ssize_t w = write(conn, buf + off, out_len - off);
        if (w <= 0) {
            free(buf);
            return -1;
        }
        off += (size_t)w;
    }
    free(buf);
    return 0;
}

static int request_command(const uint8_t *payload, size_t len, char *command, size_t cap) {
    const char needle[] = "\"command\":\"";
    size_t total = 0;
    for (size_t i = 0; i + sizeof(needle) - 1 <= len; i++) {
        if (memcmp(payload + i, needle, sizeof(needle) - 1) == 0) {
            for (size_t j = i + sizeof(needle) - 1; j < len; j++) {
                if (payload[j] == '"') {
                    command[total] = '\0';
                    return 0;
                }
                if (total >= cap - 1) return -1;
                command[total++] = (char)payload[j];
            }
        }
    }
    return -1;
}

static void handle_connection(int conn, uint8_t *request_buf, size_t request_cap) {
    uint32_t seq = 0;
    size_t payload_len = 0;
    if (read_frame(conn, request_buf, request_cap, &seq, &payload_len) != 0) {
        close(conn);
        return;
    }
    char command[64];
    char response[DAEMON_RESPONSE_LIMIT];
    if (request_command(request_buf, payload_len, command, sizeof(command)) != 0 ||
        dispatch_capture(command, response, sizeof(response)) != 0) {
        const char err[] = "{\"schema\":\"synapse.continuity.error/v1\",\"error\":\"unknown-command\"}\n";
        (void)write_frame(conn, err, sizeof(err) - 1, seq);
        close(conn);
        return;
    }
    (void)write_frame(conn, response, strlen(response), seq);
    close(conn);
}

int main(int argc, char **argv) {
    char path[SYNAPSE_PATH_MAX];
    if (argc >= 2) {
        if (strnlen(argv[1], SYNAPSE_PATH_MAX) >= SYNAPSE_PATH_MAX) {
            fputs("synapse-continuityd: socket path too long\n", stderr);
            return 2;
        }
        snprintf(path, sizeof(path), "%s", argv[1]);
    } else if (continuity_socket_path(path, sizeof(path)) != 0) {
        fputs("synapse-continuityd: cannot resolve socket path\n", stderr);
        return 2;
    }

    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0) {
        perror("socket");
        return 2;
    }
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (strnlen(path, sizeof(address.sun_path)) >= sizeof(address.sun_path)) {
        close(listener);
        return 2;
    }
    memcpy(address.sun_path, path, strnlen(path, sizeof(address.sun_path)));
    unlink(path);
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0) {
        perror("bind");
        close(listener);
        return 2;
    }
    if (chmod(path, 0700) != 0) {
        perror("chmod");
        close(listener);
        return 2;
    }
    if (listen(listener, DAEMON_LISTEN_BACKLOG) != 0) {
        perror("listen");
        close(listener);
        return 2;
    }

    uint8_t *request_buf = malloc(DAEMON_RESPONSE_LIMIT);
    if (!request_buf) {
        close(listener);
        return 2;
    }
    for (;;) {
        int conn = accept(listener, NULL, NULL);
        if (conn < 0) continue;
        struct ucred credential;
        socklen_t credential_len = sizeof(credential);
        if (getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &credential, &credential_len) != 0 ||
            credential.uid != getuid()) {
            close(conn);
            continue;
        }
        handle_connection(conn, request_buf, DAEMON_RESPONSE_LIMIT);
    }
}
