// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool inject_io;
static bool read_eintr_injected;
static bool write_eintr_injected;
static size_t read_calls;
static size_t write_calls;

ssize_t __real_read(int fd, void *buffer, size_t count);
ssize_t __real_write(int fd, const void *buffer, size_t count);
ssize_t __real___read_chk(int fd, void *buffer, size_t count,
                          size_t buffer_size);
ssize_t __real___write_chk(int fd, const void *buffer, size_t count,
                           size_t buffer_size);

ssize_t __wrap_read(int fd, void *buffer, size_t count) {
    if (inject_io) {
        read_calls++;
        if (!read_eintr_injected) {
            read_eintr_injected = true;
            errno = EINTR;
            return -1;
        }
        if (count > 23U) count = 23U;
    }
    return __real_read(fd, buffer, count);
}

ssize_t __wrap_write(int fd, const void *buffer, size_t count) {
    if (inject_io) {
        write_calls++;
        if (!write_eintr_injected) {
            write_eintr_injected = true;
            errno = EINTR;
            return -1;
        }
        if (count > 17U) count = 17U;
    }
    return __real_write(fd, buffer, count);
}

ssize_t __wrap___read_chk(int fd, void *buffer, size_t count,
                          size_t buffer_size) {
    if (inject_io) {
        read_calls++;
        if (!read_eintr_injected) {
            read_eintr_injected = true;
            errno = EINTR;
            return -1;
        }
        if (count > 23U) count = 23U;
    }
    return __real___read_chk(fd, buffer, count, buffer_size);
}

ssize_t __wrap___write_chk(int fd, const void *buffer, size_t count,
                           size_t buffer_size) {
    if (inject_io) {
        write_calls++;
        if (!write_eintr_injected) {
            write_eintr_injected = true;
            errno = EINTR;
            return -1;
        }
        if (count > 17U) count = 17U;
    }
    return __real___write_chk(fd, buffer, count, buffer_size);
}

static void injection_begin(void) {
    read_eintr_injected = false;
    write_eintr_injected = false;
    read_calls = 0;
    write_calls = 0;
    inject_io = true;
}

static void injection_end(void) {
    inject_io = false;
}

static int write_exact(int fd, const uint8_t *data, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t written = __real_write(fd, data + offset, length - offset);
        if (written <= 0) return -1;
        offset += (size_t)written;
    }
    return 0;
}

static int expect_contents(int fd, const uint8_t *expected, size_t length) {
    uint8_t *actual = malloc(length ? length : 1U);
    if (!actual) return -1;
    if (lseek(fd, 0, SEEK_SET) < 0) {
        free(actual);
        return -1;
    }
    size_t offset = 0;
    while (offset < length) {
        ssize_t received = __real_read(fd, actual + offset, length - offset);
        if (received <= 0) {
            free(actual);
            return -1;
        }
        offset += (size_t)received;
    }
    int result = memcmp(actual, expected, length) == 0 ? 0 : -1;
    free(actual);
    return result;
}

#define REQUIRE(condition, message)                                            \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "clipboard I/O test failed at line %d: %s\n",     \
                    __LINE__, (message));                                       \
            result = 1;                                                         \
            goto cleanup;                                                       \
        }                                                                       \
    } while (0)

int main(void) {
    int result = 0;
    int source = -1;
    int copied = -1;
    uint8_t *payload = NULL;
    char directory[] = "/tmp/synapse-continuity-clipboard-io-XXXXXX";
    char input_path[sizeof(directory) + 16U] = {0};
    char output_path[sizeof(directory) + 16U] = {0};
    const size_t length = 32771U;
    uint64_t loaded_length = 0;

    REQUIRE(mkdtemp(directory) != NULL, "create private test directory");
    REQUIRE(snprintf(input_path, sizeof(input_path), "%s/input", directory) > 0,
            "format input path");
    REQUIRE(snprintf(output_path, sizeof(output_path), "%s/output", directory) > 0,
            "format output path");

    payload = malloc(length);
    REQUIRE(payload != NULL, "allocate payload");
    for (size_t i = 0; i < length; i++)
        payload[i] = (uint8_t)((i * 37U + 11U) & 0xffU);

    int input = open(input_path, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    REQUIRE(input >= 0, "create input file");
    REQUIRE(write_exact(input, payload, length) == 0, "write fixture payload");
    close(input);

    injection_begin();
    int load_result = continuity_clipboard_load_file(input_path, &source,
                                                     &loaded_length);
    injection_end();
    REQUIRE(load_result == 0, "load file despite EINTR and short reads/writes");
    REQUIRE(loaded_length == length, "loaded byte count");
    REQUIRE(read_eintr_injected && write_eintr_injected,
            "load path exercised both EINTR cases");
    REQUIRE(read_calls > 2U && write_calls > 2U,
            "load path exercised repeated short I/O");
    REQUIRE(expect_contents(source, payload, length) == 0,
            "loaded sealed memfd content");
    int seals = fcntl(source, F_GET_SEALS);
    REQUIRE(seals >= 0 && (seals & F_SEAL_WRITE),
            "loaded payload remains write-sealed");

    copied = open(output_path, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    REQUIRE(copied >= 0, "create copy destination");
    injection_begin();
    int copy_result = continuity_clipboard_copy(source, length, copied);
    injection_end();
    REQUIRE(copy_result == 0, "copy despite EINTR and short reads/writes");
    REQUIRE(read_eintr_injected && write_eintr_injected,
            "copy path exercised both EINTR cases");
    REQUIRE(read_calls > 2U && write_calls > 2U,
            "copy path exercised repeated short I/O");
    REQUIRE(expect_contents(copied, payload, length) == 0,
            "copied destination content");

    int rejected = open(input_path, O_RDONLY | O_CLOEXEC);
    REQUIRE(rejected >= 0, "open read-only failure destination");
    int rejected_copy = continuity_clipboard_copy(source, length, rejected);
    close(rejected);
    REQUIRE(rejected_copy != 0, "propagate destination write failure");

    puts("clipboard-io: EINTR, short reads/writes, sealed load, copy and failure passed");

cleanup:
    injection_end();
    if (source >= 0) close(source);
    if (copied >= 0) close(copied);
    free(payload);
    unlink(input_path);
    unlink(output_path);
    rmdir(directory);
    return result;
}
