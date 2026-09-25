// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define CLIENT_REQUEST_LIMIT (256U * 1024U)
#define CLIENT_RESPONSE_LIMIT (1U * 1024U * 1024U)

static int connect_socket(const char *path) {
    int sock = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sock < 0) return -1;
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (!path || strnlen(path, sizeof(address.sun_path)) >= sizeof(address.sun_path)) {
        close(sock);
        return -1;
    }
    memcpy(address.sun_path, path, strnlen(path, sizeof(address.sun_path)));
    /* SOPEERCRED is the only credential the broker trusts, and it is only
     * meaningful on a real socket: abstract or symlinked paths are refused. */
    struct stat info;
    if (stat(path, &info) != 0 || !S_ISSOCK(info.st_mode)) {
        close(sock);
        return -1;
    }
    if (connect(sock, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(sock);
        return -1;
    }
    return sock;
}

static int read_response(int sock, char *out, size_t cap) {
    uint8_t header[CONTINUITY_FRAME_HEADER];
    size_t off = 0;
    while (off < sizeof(header)) {
        ssize_t r = read(sock, header + off, sizeof(header) - off);
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    if (memcmp(header, CONTINUITY_IPC_MAGIC, 4) != 0 || header[4] != CONTINUITY_IPC_VERSION) {
        return -1;
    }
    uint32_t length = (uint32_t)header[12] | ((uint32_t)header[13] << 8) |
                      ((uint32_t)header[14] << 16) | ((uint32_t)header[15] << 24);
    if (length > cap - 1) return -1;
    off = 0;
    while (off < length) {
        ssize_t r = read(sock, out + off, length - off);
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    out[off] = '\0';
    return 0;
}

static int send_and_receive(int sock, uint8_t *buf, size_t buf_len, uint32_t flags, int payload_fd,
                            char *out, size_t cap) {
    const continuity_frame request = {
        .type = CONTINUITY_MSG_REQUEST,
        .flags = (uint16_t)flags,
        .seq = 1,
        .length = (uint32_t)buf_len,
        .payload = buf,
    };
    uint8_t *packet = malloc(CONTINUITY_FRAME_HEADER + buf_len);
    if (!packet) return -1;
    size_t out_len = 0;
    if (continuity_frame_encode(&request, packet, CONTINUITY_FRAME_HEADER + buf_len, &out_len) != 0) {
        free(packet);
        return -1;
    }
    int rc = continuity_ipc_send(sock, &request, payload_fd);
    free(packet);
    if (rc != 0) return -1;
    return read_response(sock, out, cap);
}

bool continuity_socket_live(const char *path) {
    int sock = connect_socket(path);
    if (sock < 0) return false;
    close(sock);
    return true;
}

int continuity_client_request(const char *path, const char *command, char *out, size_t cap) {
    if (!command) return -1;
    int sock = connect_socket(path);
    if (sock < 0) return -1;
    /* The legacy read-only form is unchanged for compatibility. */
    size_t need = strlen(command) + 32;
    if (need > CLIENT_REQUEST_LIMIT) {
        close(sock);
        return -1;
    }
    uint8_t *buf = malloc(need);
    if (!buf) {
        close(sock);
        return -1;
    }
    int n = snprintf((char *)buf, need, "{\"command\":\"%s\"}", command);
    if (n < 0 || (size_t)n >= need) {
        free(buf);
        close(sock);
        return -1;
    }
    int rc = send_and_receive(sock, buf, (size_t)n, 0, -1, out, cap);
    free(buf);
    close(sock);
    return rc;
}

int continuity_client_message(const char *path, const char *command, const char *params_json,
                              int payload_fd, char *out, size_t cap) {
    if (!command || (!params_json && payload_fd >= 0)) return -1;
    int sock = connect_socket(path);
    if (sock < 0) return -1;

    size_t need = strlen(command) + (params_json ? strlen(params_json) : 0) + 128;
    if (need > CLIENT_REQUEST_LIMIT) {
        close(sock);
        return -1;
    }
    uint8_t *buf = malloc(need);
    if (!buf) {
        close(sock);
        return -1;
    }
    int n = -1;
    if (params_json) {
        n = snprintf((char *)buf, need,
                     "{\"schema\":\"%s\",\"seq\":1,\"command\":\"%s\",\"params\":%s}",
                     CONTINUITY_MSG_SCHEMA, command, params_json);
    } else {
        n = snprintf((char *)buf, need, "{\"schema\":\"%s\",\"seq\":1,\"command\":\"%s\"}",
                     CONTINUITY_MSG_SCHEMA, command);
    }
    if (n < 0 || (size_t)n >= need) {
        free(buf);
        close(sock);
        return -1;
    }
    uint32_t flags = payload_fd >= 0 ? CONTINUITY_MSG_FLAG_HAS_FD : 0;
    int rc = send_and_receive(sock, buf, (size_t)n, flags, payload_fd, out, cap);
    free(buf);
    close(sock);
    return rc;
}
