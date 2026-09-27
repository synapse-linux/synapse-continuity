// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>

#ifdef __linux__
#include <linux/memfd.h>
#include <sys/syscall.h>
#endif

#include <sys/stat.h>
#include <sys/uio.h>
#include <poll.h>

int continuity_frame_encode(const continuity_frame *frame, uint8_t *buf, size_t cap, size_t *out_len) {
    if (!frame || !buf || !out_len) return -1;
    if (frame->length > CONTINUITY_IPC_MAX_LENGTH) return -1;
    size_t total = CONTINUITY_FRAME_HEADER + frame->length;
    if (cap < total) return -1;

    memcpy(buf, CONTINUITY_IPC_MAGIC, 4);
    buf[4] = CONTINUITY_IPC_VERSION;
    buf[5] = frame->type;
    buf[6] = (uint8_t)(frame->flags & 0xFFu);
    buf[7] = (uint8_t)((frame->flags >> 8) & 0xFFu);
    buf[8] = (uint8_t)(frame->seq & 0xFFu);
    buf[9] = (uint8_t)((frame->seq >> 8) & 0xFFu);
    buf[10] = (uint8_t)((frame->seq >> 16) & 0xFFu);
    buf[11] = (uint8_t)((frame->seq >> 24) & 0xFFu);
    buf[12] = (uint8_t)(frame->length & 0xFFu);
    buf[13] = (uint8_t)((frame->length >> 8) & 0xFFu);
    buf[14] = (uint8_t)((frame->length >> 16) & 0xFFu);
    buf[15] = (uint8_t)((frame->length >> 24) & 0xFFu);
    if (frame->length > 0) memcpy(buf + CONTINUITY_FRAME_HEADER, frame->payload, frame->length);
    *out_len = total;
    return 0;
}

int continuity_frame_decode(const uint8_t *buf, size_t len, continuity_frame *frame) {
    if (!buf || !frame) return -1;
    if (len < CONTINUITY_FRAME_HEADER) return -1;
    if (memcmp(buf, CONTINUITY_IPC_MAGIC, 4) != 0) return -1;
    if (buf[4] != CONTINUITY_IPC_VERSION) return -1;

    uint32_t length = (uint32_t)buf[12] | ((uint32_t)buf[13] << 8) | ((uint32_t)buf[14] << 16) | ((uint32_t)buf[15] << 24);
    if (length > CONTINUITY_IPC_MAX_LENGTH) return -1;
    if (len < CONTINUITY_FRAME_HEADER + length) return -1;

    frame->type = buf[5];
    frame->flags = (uint16_t)(buf[6] | ((uint16_t)buf[7] << 8));
    frame->seq = (uint32_t)buf[8] | ((uint32_t)buf[9] << 8) | ((uint32_t)buf[10] << 16) | ((uint32_t)buf[11] << 24);
    frame->length = length;
    frame->payload = length ? buf + CONTINUITY_FRAME_HEADER : NULL;
    return 0;
}

int continuity_sealed_memfd(size_t size) {
#ifdef __linux__
    int fd = (int)syscall(SYS_memfd_create, "synapse-continuity", MFD_ALLOW_SEALING);
    if (fd < 0) return -1;
    if (size > 0) {
        if (ftruncate(fd, (off_t)size) != 0) {
            close(fd);
            return -1;
        }
    }
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(fd);
        return -1;
    }
    return fd;
#else
    (void)size;
    return -1;
#endif
}

int continuity_selftest(void) {
    const uint8_t payload[] = {'h', 'i'};
    const continuity_frame frame = {
        .type = CONTINUITY_MSG_REQUEST,
        .flags = 1,
        .seq = 42,
        .length = 2,
        .payload = payload,
    };
    uint8_t buf[64];
    size_t len = 0;
    if (continuity_frame_encode(&frame, buf, sizeof(buf), &len) != 0) return -1;
    if (len != CONTINUITY_FRAME_HEADER + 2U) return -1;

    continuity_frame out;
    if (continuity_frame_decode(buf, len, &out) != 0) return -1;
    if (out.type != CONTINUITY_MSG_REQUEST || out.seq != 42 || out.length != 2 || out.flags != 1) return -1;
    if (out.payload[0] != 'h' || out.payload[1] != 'i') return -1;

    buf[0] = 'X'; /* bad magic */
    if (continuity_frame_decode(buf, len, &out) == 0) return -1;
    buf[0] = 'S';
    buf[4] = 99; /* unknown version */
    if (continuity_frame_decode(buf, len, &out) == 0) return -1;
    buf[4] = CONTINUITY_IPC_VERSION;
    if (continuity_frame_decode(buf, len - 1, &out) == 0) return -1; /* truncated */

    int fd = continuity_sealed_memfd(16);
    if (fd < 0) return -1;
    errno = 0;
    if (write(fd, "x", 1) != -1) { /* sealed: write must fail */
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

/* ---- descriptor handoff ----
 * The broker receives payload bytes only through a sealed descriptor. A
 * descriptor that is a regular file would let a client name a path the broker
 * then reads with its own authority, so only a write-sealed memfd is accepted.
 */
int continuity_validate_payload_fd(int fd, uint64_t *len_out) {
    if (fd < 0 || !len_out) return -1;
    *len_out = 0;
    int seals_raw = fcntl(fd, F_GET_SEALS);
    if (seals_raw == -1) return -1; /* not a sealed memfd at all */
    unsigned seals = (unsigned)seals_raw;
    if (!(seals & (unsigned)F_SEAL_WRITE)) return -1;        /* writable: unbounded */
    if (!(seals & (unsigned)F_SEAL_SHRINK)) return -1;
    struct stat info;
    if (fstat(fd, &info) != 0) return -1;
    if (!S_ISREG(info.st_mode)) return -1;
    if (info.st_size <= 0) return -1;
    if ((uint64_t)info.st_size > CONTINUITY_NATIVE_MAX_TRANSFER) return -1;
    if (lseek(fd, 0, SEEK_SET) < 0) return -1;
    *len_out = (uint64_t)info.st_size;
    return 0;
}

int continuity_payload_fd_from_path(const char *path, uint64_t *len_out) {
    if (!path || !len_out) return -1;
    struct stat info;
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0) return -1;
    if ((uint64_t)info.st_size > CONTINUITY_NATIVE_MAX_TRANSFER) return -1;
    int src = open(path, O_RDONLY);
    if (src < 0) return -1;
    int dst = continuity_sealed_memfd((size_t)info.st_size);
    if (dst < 0) {
        close(src);
        return -1;
    }
    /* The memfd is write-sealed, so the copy is made by mapping it read-write
     * before the seal is applied; here the seal was added at creation, so the
     * fill happens through the descriptor's write side only if permitted.
     * Instead we create an unsealed memfd, fill it, then seal it. */
    close(dst);
    int fd = (int)syscall(SYS_memfd_create, "synapse-payload", MFD_ALLOW_SEALING);
    if (fd < 0) {
        close(src);
        return -1;
    }
    uint8_t chunk[65536];
    uint64_t written = 0;
    ssize_t n;
    while ((n = read(src, chunk, sizeof(chunk))) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(fd, chunk + off, (size_t)(n - off));
            if (w <= 0) {
                close(fd);
                close(src);
                return -1;
            }
            off += w;
        }
        written += (uint64_t)n;
    }
    close(src);
    if (written == 0 || written != (uint64_t)info.st_size) {
        close(fd);
        return -1;
    }
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(fd);
        return -1;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        close(fd);
        return -1;
    }
    *len_out = written;
    return fd;
}

#define CMSG_FIRSTHDR_FROM_BUF(buf, len) ((struct cmsghdr *)(buf))

int continuity_ipc_send(int conn, const continuity_frame *frame, int fd) {
    if (!frame) return -1;
    if (frame->length > CONTINUITY_IPC_MAX_LENGTH) return -1;
    size_t total = CONTINUITY_FRAME_HEADER + frame->length;
    uint8_t *buf = malloc(total);
    if (!buf) return -1;
    size_t out_len = 0;
    if (continuity_frame_encode(frame, buf, total, &out_len) != 0) {
        free(buf);
        return -1;
    }

    /* The descriptor rides on the first sendmsg of the frame, so the control
     * buffer is filled once and reused by every continuation write. */
    union {
        char data[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } cbuf;
    memset(cbuf.data, 0, sizeof(cbuf.data));
    if (fd >= 0) {
        struct cmsghdr *cmsg = CMSG_FIRSTHDR_FROM_BUF(&cbuf, sizeof(cbuf.data));
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
    }

    size_t off = 0;
    int rc = 0;
    while (off < out_len) {
        struct iovec iov;
        iov.iov_base = buf + off;
        iov.iov_len = out_len - off;
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        if (fd >= 0 && off == 0) {
            msg.msg_control = cbuf.data;
            msg.msg_controllen = sizeof(cbuf.data);
        }
        ssize_t w = sendmsg(conn, &msg, MSG_NOSIGNAL);
        if (w <= 0) {
            rc = -1;
            break;
        }
        off += (size_t)w;
    }
    free(buf);
    return rc;
}

int continuity_ipc_recv(int conn, uint8_t *buf, size_t cap, continuity_frame *frame, int *fd_out) {
    if (!buf || !frame || !fd_out || cap == 0) return -1;
    *fd_out = -1;
    uint8_t header[CONTINUITY_FRAME_HEADER];
    size_t off = 0;
    bool first = true;
    while (off < sizeof(header)) {
        struct iovec iov;
        iov.iov_base = header + off;
        iov.iov_len = sizeof(header) - off;
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        union {
            char data[CMSG_SPACE(sizeof(int))];
            struct cmsghdr align;
        } cbuf;
        if (first) {
            msg.msg_control = cbuf.data;
            msg.msg_controllen = sizeof(cbuf.data);
        }
        ssize_t r = recvmsg(conn, &msg, 0);
        if (r <= 0) return -1;
        if (first) {
            struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
            if (cmsg && cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
                cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
                int received = -1;
                memcpy(&received, CMSG_DATA(cmsg), sizeof(int));
                *fd_out = received;
            }
            if ((size_t)r == sizeof(header)) first = false;
        }
        off += (size_t)r;
    }
    if (memcmp(header, CONTINUITY_IPC_MAGIC, 4) != 0) return -1;
    if (header[4] != CONTINUITY_IPC_VERSION) return -1;
    uint32_t length = (uint32_t)header[12] | ((uint32_t)header[13] << 8) |
                      ((uint32_t)header[14] << 16) | ((uint32_t)header[15] << 24);
    if (length > cap) return -1;
    off = 0;
    while (off < length) {
        ssize_t r = read(conn, buf + off, length - off);
        if (r <= 0) return -1;
        off += (size_t)r;
    }

    frame->type = header[5];
    frame->flags = (uint16_t)(header[6] | ((uint16_t)header[7] << 8));
    frame->seq = (uint32_t)header[8] | ((uint32_t)header[9] << 8) |
                 ((uint32_t)header[10] << 16) | ((uint32_t)header[11] << 24);
    frame->length = length;
    frame->payload = length ? buf : NULL;

    bool flag = (frame->flags & CONTINUITY_MSG_FLAG_HAS_FD) != 0;
    if (flag && *fd_out < 0) return -1;
    if (!flag && *fd_out >= 0) {
        close(*fd_out);
        *fd_out = -1;
        return -1;
    }
    return 0;
}

/* A JSON boolean field, whitespace-tolerant, for machine contracts. */
int continuity_scan_number(const uint8_t *doc, size_t len, const char *key, char *out, size_t cap) {
    if (!doc || !key || !out || cap == 0) return -1;
    out[0] = '\0';
    char pattern[72];
    if (snprintf(pattern, sizeof(pattern), "\"%s\":", key) >= (int)sizeof(pattern)) return -1;
    size_t needle = strlen(pattern);
    if (needle >= len) return -1;
    for (size_t i = 0; i + needle <= len; i++) {
        if (memcmp(doc + i, pattern, needle) != 0) continue;
        size_t cursor = i + needle;
        while (cursor < len && (doc[cursor] == ' ' || doc[cursor] == '\t' ||
                                doc[cursor] == '\n' || doc[cursor] == '\r'))
            cursor++;
        /* A literal ends at the next structural character. */
        size_t start = cursor;
        while (cursor < len && doc[cursor] != ',' && doc[cursor] != '}' && doc[cursor] != ']' &&
               doc[cursor] != ' ' && doc[cursor] != '\t' && doc[cursor] != '\n' && doc[cursor] != '\r')
            cursor++;
        size_t width = cursor - start;
        if (width == 0 || width >= cap) return -1;
        memmove(out, doc + start, width);
        out[width] = '\0';
        /* Only a number or a boolean is a valid unquoted literal: a value such
         * as null is reported as absent by the caller, and anything else is a
         * malformed document. */
        if (strcmp(out, "true") == 0 || strcmp(out, "false") == 0 || strcmp(out, "null") == 0)
            return 0;
        for (size_t k = 0; k < width; k++) {
            char ch = out[k];
            if (!((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.' || ch == 'e' ||
                   ch == 'E'))
                return -1;
            if (k > 0 && (ch == '-' || ch == '+') && out[k - 1] != 'e' && out[k - 1] != 'E')
                return -1;
            if (k > 0 && ch == '.' && strchr(out, '.')) return -1;
        }
        return 0;
    }
    return -1;
}

int continuity_scan_string(const uint8_t *doc, size_t len, const char *key, char *out, size_t cap) {
    return continuity_msg_string(doc, len, key, out, cap);
}

int continuity_msg_bool(const uint8_t *payload, size_t len, const char *key, bool *value) {
    if (!payload || !key || !value) return -1;
    char pattern[72];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    size_t needle = strlen(pattern);
    if (needle >= len) return -1;
    for (size_t i = 0; i + needle <= len; i++) {
        if (memcmp(payload + i, pattern, needle) != 0) continue;
        size_t cursor = i + needle;
        while (cursor < len && (payload[cursor] == ' ' || payload[cursor] == '\t' ||
                                payload[cursor] == '\n' || payload[cursor] == '\r'))
            cursor++;
        if (cursor + 4 <= len && memcmp(payload + cursor, "true", 4) == 0) { *value = true; return 0; }
        if (cursor + 5 <= len && memcmp(payload + cursor, "false", 5) == 0) { *value = false; return 0; }
        return -1;
    }
    return -1;
}

int continuity_msg_string(const uint8_t *payload, size_t len, const char *key, char *out, size_t cap) {
    if (!payload || !key || !out || cap == 0) return -1;
    char pattern[72];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    size_t needle = strlen(pattern);
    if (needle >= len) return -1;
    out[0] = '\0';
    for (size_t i = 0; i + needle <= len; i++) {
        if (memcmp(payload + i, pattern, needle) != 0) continue;
        size_t cursor = i + needle;
        while (cursor < len && (payload[cursor] == ' ' || payload[cursor] == '\t' ||
                                payload[cursor] == '\n' || payload[cursor] == '\r'))
            cursor++;
        if (cursor >= len || payload[cursor] != '"') return -1;
        cursor++;
        size_t written = 0;
        /* A quote terminates the value unless it was escaped, so the rule is
         * decided per character instead of combining "the previous byte was not
         * a backslash" with a first-iteration exception. The old condition
         * copied the first byte unconditionally, which made an empty value
         * ("") read its own closing quote as content and then run on into the
         * following keys: an empty title came back as a separator and a quote. */
        bool closed = false;
        while (cursor < len) {
            char ch = (char)payload[cursor];
            if (ch == '"') { closed = true; break; }
            if (ch == '\\') {
                if (cursor + 1 >= len) return -1;
                char next = (char)payload[cursor + 1];
                char decoded = '\0';
                switch (next) {
                case '"': decoded = '"'; break;
                case '\\': decoded = '\\'; break;
                case 'n': decoded = '\n'; break;
                case 'r': decoded = '\r'; break;
                case 't': decoded = '\t'; break;
                case '/': decoded = '/'; break;
                default: return -1; /* \u escapes are not part of this contract */
                }
                if (written + 1 >= cap) return -1;
                out[written++] = decoded;
                cursor += 2;
                continue;
            }
            /* Raw control characters are illegal inside a JSON string: they
             * have to arrive escaped. Accepting them would smuggle a newline
             * into a field and let one record look like two. */
            if ((unsigned char)ch < 0x20u) return -1;
            if (written + 1 >= cap) return -1;
            out[written++] = ch;
            cursor++;
        }
        if (!closed) return -1;
        out[written] = '\0';
        return 0;
    }
    return -1;
}
