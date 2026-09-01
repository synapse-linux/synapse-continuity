// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "continuity_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define CLIENT_RESPONSE_LIMIT (1U * 1024U * 1024U)

int continuity_client_request(const char *path, const char *command, char *out, size_t cap) {
    if (!path || !command || !out || cap == 0) return -1;

    int sock = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sock < 0) return -1;
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (strnlen(path, sizeof(address.sun_path)) >= sizeof(address.sun_path)) {
        close(sock);
        return -1;
    }
    memcpy(address.sun_path, path, strnlen(path, sizeof(address.sun_path)));
    if (connect(sock, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(sock);
        return -1;
    }

    char request[256];
    snprintf(request, sizeof(request), "{\"command\":\"%s\"}", command);
    const continuity_frame frame = {
        .type = CONTINUITY_MSG_REQUEST,
        .flags = 0,
        .seq = 1,
        .length = (uint32_t)strlen(request),
        .payload = (const uint8_t *)request,
    };
    uint8_t *buf = malloc(CONTINUITY_FRAME_HEADER + frame.length);
    if (!buf) {
        close(sock);
        return -1;
    }
    size_t out_len = 0;
    if (continuity_frame_encode(&frame, buf, CONTINUITY_FRAME_HEADER + frame.length, &out_len) != 0) {
        free(buf);
        close(sock);
        return -1;
    }
    size_t off = 0;
    while (off < out_len) {
        ssize_t w = write(sock, buf + off, out_len - off);
        if (w <= 0) {
            free(buf);
            close(sock);
            return -1;
        }
        off += (size_t)w;
    }
    free(buf);

    uint8_t header[CONTINUITY_FRAME_HEADER];
    off = 0;
    while (off < sizeof(header)) {
        ssize_t r = read(sock, header + off, sizeof(header) - off);
        if (r <= 0) {
            close(sock);
            return -1;
        }
        off += (size_t)r;
    }
    if (memcmp(header, CONTINUITY_IPC_MAGIC, 4) != 0 || header[4] != CONTINUITY_IPC_VERSION) {
        close(sock);
        return -1;
    }
    uint32_t length = (uint32_t)header[12] | ((uint32_t)header[13] << 8) | ((uint32_t)header[14] << 16) | ((uint32_t)header[15] << 24);
    if (length > cap - 1) {
        close(sock);
        return -1;
    }
    off = 0;
    while (off < length) {
        ssize_t r = read(sock, (uint8_t *)out + off, length - off);
        if (r <= 0) {
            close(sock);
            return -1;
        }
        off += (size_t)r;
    }
    out[off] = '\0';
    close(sock);
    return 0;
}
