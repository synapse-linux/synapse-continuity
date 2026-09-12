// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <synapse/core.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <time.h>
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

/* Receive a native peer payload, store it pending (no auto-apply), record in state. */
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

static int handle_native_peer(int peer, uint8_t *buf, size_t cap) {
    (void)buf;
    (void)cap;
    char peer_id[CONTINUITY_PEER_ID_LEN];
    int pfd = -1;
    uint64_t len = 0;
    if (continuity_native_peer_receive(peer, peer_id, sizeof(peer_id), &pfd, &len) != 0) {
        fprintf(stderr, "synapse-continuityd: peer receive failed errno=%d (%s)\n", errno, strerror(errno));
        close(peer);
        return -1;
    }
    close(peer);

    char id[32];
    snprintf(id, sizeof(id), "transfer-%llu", (unsigned long long)time(NULL));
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
    int ofd = open(pending, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (ofd < 0) {
        fprintf(stderr, "synapse-continuityd: pending open failed errno=%d (%s)\n", errno, strerror(errno));
        close(pfd);
        return -1;
    }
    if (lseek(pfd, 0, SEEK_SET) < 0) {
        fprintf(stderr, "synapse-continuityd: pending lseek failed errno=%d (%s)\n", errno, strerror(errno));
        close(ofd);
        close(pfd);
        return -1;
    }
    uint8_t chunk[4096];
    ssize_t n;
    while ((n = read(pfd, chunk, sizeof(chunk))) > 0) {
        if (write(ofd, chunk, (size_t)n) != n) {
            fprintf(stderr, "synapse-continuityd: pending write failed errno=%d (%s)\n", errno, strerror(errno));
            close(ofd);
            close(pfd);
            return -1;
        }
    }
    close(ofd);
    close(pfd);

    char state_path[SYNAPSE_PATH_MAX];
    if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
        fprintf(stderr, "synapse-continuityd: state path failed errno=%d (%s)\n", errno, strerror(errno));
        return -1;
    }
    continuity_state state;
    if (continuity_state_load_or_init(&state, state_path) != 0) {
        fprintf(stderr, "synapse-continuityd: state load failed errno=%d (%s)\n", errno, strerror(errno));
        return -1;
    }
    if (continuity_state_add_transfer(&state, id, peer_id, "", len, pending) != 0) {
        fprintf(stderr, "synapse-continuityd: transfer add failed errno=%d (%s)\n", errno, strerror(errno));
        return -1;
    }
    if (continuity_state_save(&state, state_path) != 0) {
        fprintf(stderr, "synapse-continuityd: state save failed errno=%d (%s)\n", errno, strerror(errno));
        return -1;
    }

    printf("{\"schema\":\"synapse.continuity.peer-receive/v1\",\"id\":\"%s\",\"peer\":\"%s\",\"bytes\":%llu,\"pending\":\"%s\"}\n",
           id, peer_id, (unsigned long long)len, pending);
    fflush(stdout);
    return 0;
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

    /* native TCP peer listener + mDNS port advertisement */
    int tcp_listener = -1;
    uint16_t tcp_port = 0;
    int tcp_port_arg = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--tcp-port") == 0 && i + 1 < argc) {
            tcp_port_arg = (int)strtoul(argv[i + 1], NULL, 10);
            break;
        }
    }
    if (tcp_port_arg > 0) {
        if (continuity_native_server_start_lan_port(&tcp_listener, (uint16_t)tcp_port_arg) != 0) {
            tcp_listener = -1;
        } else {
            tcp_port = (uint16_t)tcp_port_arg;
        }
    } else {
        if (continuity_native_server_start_lan(&tcp_listener, &tcp_port) == 0) {
            /* ephemeral */
        } else {
            tcp_listener = -1;
        }
    }
    if (tcp_listener >= 0) {
        continuity_native_advertise_handle adv_handle;
        if (continuity_native_advertise_start(&adv_handle, tcp_port) == 0) {
            printf("{\"schema\":\"synapse.continuity.daemon/v1\",\"tcpPort\":%u,\"advertised\":%s}\n",
                   (unsigned)tcp_port, adv_handle.committed ? "true" : "false");
            fflush(stdout);
        } else {
            printf("{\"schema\":\"synapse.continuity.daemon/v1\",\"tcpPort\":%u,\"advertised\":false}\n",
                   (unsigned)tcp_port);
            fflush(stdout);
        }
    }

    for (;;) {
        struct pollfd pfds[2];
        nfds_t n = 0;
        pfds[n].fd = listener;
        pfds[n].events = POLLIN;
        n++;
        if (tcp_listener >= 0) {
            pfds[n].fd = tcp_listener;
            pfds[n].events = POLLIN;
            n++;
        }
        int r = poll(pfds, n, -1);
        if (r < 0) continue;
        for (nfds_t i = 0; i < n; i++) {
            if (!(pfds[i].revents & POLLIN)) continue;
            if (pfds[i].fd == listener) {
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
            } else if (pfds[i].fd == tcp_listener) {
                int peer = accept(tcp_listener, NULL, NULL);
                if (peer < 0) continue;
                (void)handle_native_peer(peer, request_buf, DAEMON_RESPONSE_LIMIT);
            }
        }
    }
}
