// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#ifdef __linux__
#include <linux/memfd.h>
#include <sys/syscall.h>
#endif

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
