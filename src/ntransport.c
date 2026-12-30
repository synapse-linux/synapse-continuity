// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"
#include "peer_suite.h"

#include <synapse/core.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <time.h>

#ifdef __linux__
#include <linux/memfd.h>
#include <sys/syscall.h>
#endif

/* ---- envelope helpers ----
 * A transfer is a handshake exchange, one metadata frame that declares MIME and
 * the exact byte count, then payload chunks that are sealed into a memfd on the
 * receiver. A chunk larger than CONTINUITY_FRAME_MAX_PAYLOAD fails closed, and a
 * stream whose total does not match the declared count fails closed: a truncated
 * transfer is never reported as a success. */

#define CONTINUITY_IO_TIMEOUT_MS 5000
#define CONTINUITY_ACCEPT_TIMEOUT_MS 10000
#define CONTINUITY_FRAME_FLAG_FINAL 0x2U
#define CONTINUITY_FRAME_FLAG_HAS_FD 0x1U
#define CONTINUITY_ENVELOPE_MAX 1024U
#define CONTINUITY_INPUT_HANDSHAKE_TIMEOUT_MS 2000U

static int set_io_timeouts(int fd, int timeout_ms) {
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return 0;
}

static int wait_fd(int fd, short events, int timeout_ms) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = events;
    int r = poll(&pfd, 1, timeout_ms);
    if (r <= 0) return -1;
    if (pfd.revents & (POLLERR | POLLNVAL | POLLHUP)) return -1;
    if (!(pfd.revents & events)) return -1;
    return 0;
}

/* Wait for a socket to become writable, tolerating POLLERR. A non-blocking
 * connect that failed reports POLLOUT together with POLLERR, and the real
 * answer is then carried by SO_ERROR, not by poll. Rejecting POLLERR here
* turned every refused peer connection into a reported timeout and discarded
 * the error that named the refusal. */
static int wait_fd_writable(int fd, int timeout_ms) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLOUT;
    int r = poll(&pfd, 1, timeout_ms);
    if (r <= 0) return -1;
    if (pfd.revents & POLLNVAL) return -1;
    if (pfd.revents & (POLLOUT | POLLERR)) return 0;
    return -1;
}

/* Which stage of a peer exchange failed last. A remote peer drives these
 * stages, so a CLI or daemon caller must be able to say what happened instead
 * of reporting a bare "accept failed". */
static char g_peer_reason[24] = "none";

static void peer_reason(const char *reason) {
    snprintf(g_peer_reason, sizeof(g_peer_reason), "%s", reason);
}

const char *continuity_native_peer_last_reason(void) {
    return g_peer_reason;
}

static int connect_bounded(int fd, const struct sockaddr *addr, socklen_t alen, int timeout_ms) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) { peer_reason("connect-fcntl"); return -1; }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) { peer_reason("connect-fcntl"); return -1; }
    int rc = connect(fd, addr, alen);
    if (rc == 0) {
        (void)fcntl(fd, F_SETFL, flags);
        /* The same reason applies to success: a later stage that fails without
         * touching errno must not inherit EINPROGRESS from this connect. */
        errno = 0;
        return 0;
    }
    if (errno != EINPROGRESS) {
        /* An immediate refusal is a complete answer: the peer's port is closed
         * or the route is dead. errno already carries the real error, so it
         * stays as it is; the stage just gets a name. */
        (void)fcntl(fd, F_SETFL, flags);
        peer_reason("connect-error");
        return -1;
    }
    if (wait_fd_writable(fd, timeout_ms) != 0) {
        (void)fcntl(fd, F_SETFL, flags);
        /* No errno belongs to a poll timeout. Leaving EINPROGRESS behind would
         * blame a later stage for a wait that simply expired. */
        errno = ETIMEDOUT;
        peer_reason("connect-timeout");
        return -1;
    }
    int err = 0;
    socklen_t elen = sizeof(err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0) {
        (void)fcntl(fd, F_SETFL, flags);
        peer_reason("connect-sockopt");
        return -1;
    }
    (void)fcntl(fd, F_SETFL, flags);
    if (err != 0) {
        /* The socket's own failure is the reportable one. Leaving errno at
         * EINPROGRESS would blame a later stage for a refused connection. */
        peer_reason("connection-refused");
        errno = err;
        return -1;
    }
    /* The same reason applies to success: a later stage that fails without
     * touching errno must not inherit EINPROGRESS from this connect. */
    errno = 0;
    return 0;
}

static int write_all(int fd, const uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w <= 0) return -1;
        off += (size_t)w;
    }
    return 0;
}

static int read_all(int fd, uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t r = read(fd, buf + off, len - off);
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    return 0;
}

static int send_envelope(int fd, uint8_t type, uint32_t seq, bool final, const void *payload, size_t len) {
    if (len > CONTINUITY_FRAME_MAX_PAYLOAD) return -1;
    uint8_t *buf = malloc(CONTINUITY_FRAME_HEADER + len);
    if (!buf) return -1;
    continuity_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.type = type;
    frame.flags = final ? CONTINUITY_FRAME_FLAG_FINAL : 0;
    frame.seq = seq;
    frame.length = (uint32_t)len;
    frame.payload = (const uint8_t *)payload;
    size_t out = 0;
    int rc = continuity_frame_encode(&frame, buf, CONTINUITY_FRAME_HEADER + len, &out);
    if (rc == 0) rc = write_all(fd, buf, out) != 0 ? -1 : 0;
    free(buf);
    return rc;
}

static int recv_envelope(int fd, continuity_frame *frame, uint8_t *buf, size_t cap) {
    uint8_t hdr[CONTINUITY_FRAME_HEADER];
    if (read_all(fd, hdr, sizeof(hdr)) != 0) return -1;
    if (memcmp(hdr, CONTINUITY_IPC_MAGIC, 4) != 0) return -1;
    if (hdr[4] != CONTINUITY_IPC_VERSION) return -1;
    uint32_t length = (uint32_t)hdr[12] | ((uint32_t)hdr[13] << 8) | ((uint32_t)hdr[14] << 16) | ((uint32_t)hdr[15] << 24);
    if (length > cap) return -1;
    if (read_all(fd, buf, length) != 0) return -1;
    memset(frame, 0, sizeof(*frame));
    frame->type = hdr[5];
    frame->flags = (uint16_t)(hdr[6] | ((uint16_t)hdr[7] << 8));
    frame->seq = (uint32_t)hdr[8] | ((uint32_t)hdr[9] << 8) | ((uint32_t)hdr[10] << 16) | ((uint32_t)hdr[11] << 24);
    frame->length = length;
    frame->payload = length ? buf : NULL;
    return 0;
}

static int envelope_decode(const char *src, size_t len, char *out, size_t cap) {
    /* Decode a JSON string value with the same escape set the pinned core
     * emits. Untrusted peers may send any bytes, so every escape must be
     * valid and the result bounded; anything else fails closed. */
    size_t written = 0;
    for (size_t i = 0; i < len;) {
        char ch = src[i];
        if (ch == '\\' && i + 1 < len) {
            char next = src[++i];
            char decoded = '\0';
            switch (next) {
            case '"': decoded = '"'; break;
            case '\\': decoded = '\\'; break;
            case '/': decoded = '/'; break;
            case 'b': decoded = '\b'; break;
            case 'f': decoded = '\f'; break;
            case 'n': decoded = '\n'; break;
            case 'r': decoded = '\r'; break;
            case 't': decoded = '\t'; break;
            default: return -1;
            }
            i++;
            if (decoded == '\0') continue;
            if (written >= cap - 1) return -1;
            out[written++] = decoded;
            continue;
        }
        if (written >= cap - 1) return -1;
        out[written++] = ch;
        i++;
    }
    out[written] = '\0';
    return 0;
}

static int envelope_find_string(const uint8_t *buf, size_t len, const char *key, char *out, size_t cap) {
    /* Match the key and its colon only. Insignificant whitespace is legal JSON
     * between the colon and the opening quote, so a peer that pretty-prints its
     * envelope must still be understood. */
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    size_t needle = strlen(pattern);
    if (needle >= len) return -1;
    for (size_t i = 0; i + needle <= len; i++) {
        if (memcmp(buf + i, pattern, needle) != 0) continue;
        size_t start = i + needle;
        while (start < len && (buf[start] == ' ' || buf[start] == '\t' || buf[start] == '\n' || buf[start] == '\r'))
            start++;
        if (start >= len || buf[start] != '"') return -1;
        start++;
        size_t cursor = start;
        while (cursor < len && !(buf[cursor] == '"' && cursor > start && buf[cursor - 1] != '\\'))
            cursor++;
        if (cursor >= len) return -1;
        return envelope_decode((const char *)buf + start, cursor - start, out, cap);
    }
    return -1;
}

static bool envelope_mentions_key(const uint8_t *buf, size_t len, const char *key) {
    if (!buf || !key) return false;
    char marker[64];
    int marker_len = snprintf(marker, sizeof(marker), "\"%s\"", key);
    if (marker_len <= 0 || (size_t)marker_len >= sizeof(marker) ||
        (size_t)marker_len > len)
        return false;
    for (size_t i = 0; i <= len - (size_t)marker_len; i++) {
        if (memcmp(buf + i, marker, (size_t)marker_len) != 0) continue;
        size_t cursor = i + (size_t)marker_len;
        while (cursor < len && (buf[cursor] == ' ' || buf[cursor] == '\t' ||
                                buf[cursor] == '\n' || buf[cursor] == '\r'))
            cursor++;
        if (cursor < len && buf[cursor] == ':') return true;
    }
    return false;
}

static int envelope_find_uint(const uint8_t *buf, size_t len, const char *key, uint64_t *value) {
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    size_t needle = strlen(pattern);
    if (needle >= len) return -1;
    for (size_t i = 0; i + needle <= len; i++) {
        if (memcmp(buf + i, pattern, needle) != 0) continue;
        size_t cursor = i + needle;
        while (cursor < len && (buf[cursor] == ' ' || buf[cursor] == '\t' || buf[cursor] == '\n' || buf[cursor] == '\r'))
            cursor++;
        if (cursor >= len) return -1;
        uint64_t parsed = 0;
        size_t digits = 0;
        while (cursor < len && buf[cursor] >= '0' && buf[cursor] <= '9') {
            /* Bound the declared count before it is trusted. */
            if (parsed > CONTINUITY_NATIVE_MAX_TRANSFER) return -1;
            parsed = parsed * 10u + (uint64_t)(buf[cursor] - '0');
            cursor++;
            digits++;
        }
        if (digits == 0 || parsed > CONTINUITY_NATIVE_MAX_TRANSFER) return -1;
        *value = parsed;
        return 0;
    }
    return -1;
}

static int envelope_build(char *out, size_t cap, const char *key1, const char *value1, uint64_t number, const char *key2) {
    /* Emit an envelope with the core escaping helper so a hostile identifier or
     * MIME type can never break out of the JSON object on the wire. */
    char *mem = NULL;
    size_t mem_len = 0;
    FILE *stream = open_memstream(&mem, &mem_len);
    if (!stream) return -1;
    fputc('{', stream);
    synapse_json_string(stream, key1);
    fputc(':', stream);
    synapse_json_string(stream, value1);
    fputc(',', stream);
    synapse_json_string(stream, key2);
    fprintf(stream, ":%llu", (unsigned long long)number);
    fputc('}', stream);
    if (fclose(stream) != 0 || !mem) {
        free(mem);
        return -1;
    }
    int rc = 0;
    if (mem_len >= cap) rc = -1;
    else {
        memcpy(out, mem, mem_len);
        out[mem_len] = '\0';
    }
    free(mem);
    return rc;
}

/* ---- loopback fixtures ---- */

int continuity_native_transport_loopback(continuity_native_transport_loopback_report *report) {
    if (!report) return -1;
    memset(report, 0, sizeof(*report));

    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return -1;

    const char payload[] = "synapse-native-payload-42";
    const size_t payload_len = sizeof(payload) - 1;

    char envelope[CONTINUITY_ENVELOPE_MAX];
    if (envelope_build(envelope, sizeof(envelope), "mime", "text/plain", (uint64_t)payload_len, "bytes") != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (send_envelope(fds[0], CONTINUITY_MSG_REQUEST, 7, false, envelope, strlen(envelope)) != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (send_envelope(fds[0], CONTINUITY_MSG_REQUEST, 8, true, payload, payload_len) != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    report->framed_ok = true;

    continuity_frame meta;
    uint8_t *storage = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    uint8_t *buf = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    if (!storage || !buf) {
        free(storage);
        free(buf);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (recv_envelope(fds[1], &meta, storage, CONTINUITY_FRAME_MAX_PAYLOAD) != 0) {
        free(buf);
        free(storage);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    uint64_t declared = 0;
    char mime[CONTINUITY_MIME_LEN];
    if (envelope_find_uint(meta.payload, meta.length, "bytes", &declared) != 0 ||
        envelope_find_string(meta.payload, meta.length, "mime", mime, sizeof(mime)) != 0) {
        free(buf);
        free(storage);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    continuity_frame chunk;
    if (recv_envelope(fds[1], &chunk, buf, CONTINUITY_FRAME_MAX_PAYLOAD) != 0 ||
        !(chunk.flags & CONTINUITY_FRAME_FLAG_FINAL) || chunk.length != declared) {
        free(buf);
        free(storage);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }

    int memfd = (int)syscall(SYS_memfd_create, "synapse-native", MFD_ALLOW_SEALING);
    if (memfd < 0) {
        free(buf);
        free(storage);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (write(memfd, chunk.payload, chunk.length) != (ssize_t)chunk.length ||
        fcntl(memfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(memfd);
        free(buf);
        free(storage);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    report->sealed_ok = true;

    char check[64];
    if (lseek(memfd, 0, SEEK_SET) < 0) {
        close(memfd);
        free(buf);
        free(storage);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    ssize_t n = read(memfd, check, sizeof(check));
    bool content_ok = (n == (ssize_t)payload_len) && (memcmp(check, payload, payload_len) == 0);
    close(memfd);
    free(buf);
    free(storage);
    close(fds[0]);
    close(fds[1]);
    report->content_ok = content_ok;
    return content_ok ? 0 : -1;
}

int continuity_print_native_transport_loopback(const continuity_native_transport_loopback_report *report,
                                               output_format format) {
    if (!report) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.native-transport-loopback/v1\",\"framed\":%s,\"sealed\":%s,\"content\":%s}\n",
               report->framed_ok ? "true" : "false", report->sealed_ok ? "true" : "false",
               report->content_ok ? "true" : "false");
        return 0;
    }
    printf("native transport loopback: framed=%s sealed=%s content=%s\n",
           report->framed_ok ? "yes" : "no", report->sealed_ok ? "yes" : "no",
           report->content_ok ? "yes" : "no");
    return 0;
}

int continuity_native_transport_tcp_loopback(continuity_native_transport_loopback_report *report) {
    if (!report) return -1;
    memset(report, 0, sizeof(*report));

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) return -1;
    int one = 1;
    (void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001u);
    addr.sin_port = 0;
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listener, 1) != 0) {
        close(listener);
        return -1;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(listener, (struct sockaddr *)&addr, &alen) != 0) {
        close(listener);
        return -1;
    }

    int client = socket(AF_INET, SOCK_STREAM, 0);
    if (client < 0) {
        close(listener);
        return -1;
    }
    if (connect(client, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(client);
        close(listener);
        return -1;
    }
    int peer = accept(listener, NULL, NULL);
    if (peer < 0) {
        close(client);
        close(listener);
        return -1;
    }

    const char payload[] = "synapse-native-tcp-payload-42";
    const size_t payload_len = sizeof(payload) - 1;

    char envelope[CONTINUITY_ENVELOPE_MAX];
    if (envelope_build(envelope, sizeof(envelope), "mime", "text/plain", (uint64_t)payload_len, "bytes") != 0) {
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    if (send_envelope(client, CONTINUITY_MSG_REQUEST, 9, false, envelope, strlen(envelope)) != 0) {
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    if (send_envelope(client, CONTINUITY_MSG_REQUEST, 10, true, payload, payload_len) != 0) {
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    report->framed_ok = true;

    uint8_t *storage = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    uint8_t *chunk_buf = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    if (!storage || !chunk_buf) {
        free(storage);
        free(chunk_buf);
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    continuity_frame meta;
    if (recv_envelope(peer, &meta, storage, CONTINUITY_FRAME_MAX_PAYLOAD) != 0) {
        free(storage);
        free(chunk_buf);
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    uint64_t declared = 0;
    char mime[CONTINUITY_MIME_LEN];
    if (envelope_find_uint(meta.payload, meta.length, "bytes", &declared) != 0 ||
        envelope_find_string(meta.payload, meta.length, "mime", mime, sizeof(mime)) != 0) {
        free(storage);
        free(chunk_buf);
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    continuity_frame chunk;
    if (recv_envelope(peer, &chunk, chunk_buf, CONTINUITY_FRAME_MAX_PAYLOAD) != 0 ||
        !(chunk.flags & CONTINUITY_FRAME_FLAG_FINAL) || chunk.length != declared) {
        free(storage);
        free(chunk_buf);
        close(peer);
        close(client);
        close(listener);
        return -1;
    }

    int memfd = (int)syscall(SYS_memfd_create, "synapse-native-tcp", MFD_ALLOW_SEALING);
    if (memfd < 0) {
        free(storage);
        free(chunk_buf);
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    if (write(memfd, chunk.payload, chunk.length) != (ssize_t)chunk.length ||
        fcntl(memfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(memfd);
        free(storage);
        free(chunk_buf);
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    report->sealed_ok = true;

    char check[64];
    if (lseek(memfd, 0, SEEK_SET) < 0) {
        close(memfd);
        free(storage);
        free(chunk_buf);
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    ssize_t n = read(memfd, check, sizeof(check));
    bool content_ok = (n == (ssize_t)payload_len) && (memcmp(check, payload, payload_len) == 0);
    close(memfd);
    free(storage);
    free(chunk_buf);
    close(peer);
    close(client);
    close(listener);
    report->content_ok = content_ok;
    return content_ok ? 0 : -1;
}

int continuity_print_native_transport_tcp_loopback(const continuity_native_transport_loopback_report *report,
                                                   output_format format) {
    if (!report) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.native-tcp-loopback/v1\",\"framed\":%s,\"sealed\":%s,\"content\":%s}\n",
               report->framed_ok ? "true" : "false", report->sealed_ok ? "true" : "false",
               report->content_ok ? "true" : "false");
        return 0;
    }
    printf("native tcp loopback: framed=%s sealed=%s content=%s\n",
           report->framed_ok ? "yes" : "no", report->sealed_ok ? "yes" : "no",
           report->content_ok ? "yes" : "no");
    return 0;
}

/* ---- peer transport: TCP server + client + bounded handshake ---- */

int continuity_native_server_start(int *listen_fd, uint16_t *port) {
    if (!listen_fd || !port) return -1;
    int l = socket(AF_INET, SOCK_STREAM, 0);
    if (l < 0) return -1;
    int one = 1;
    (void)setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001u); /* 127.0.0.1 */
    addr.sin_port = 0;
    if (bind(l, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(l, 2) != 0) {
        close(l);
        return -1;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(l, (struct sockaddr *)&addr, &alen) != 0) {
        close(l);
        return -1;
    }
    *port = ntohs(addr.sin_port);
    *listen_fd = l;
    return 0;
}

int continuity_native_server_start_loopback_port(int *listen_fd, uint16_t port) {
    if (!listen_fd) return -1;
    int l = socket(AF_INET, SOCK_STREAM, 0);
    if (l < 0) return -1;
    int one = 1;
    (void)setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001u); /* 127.0.0.1 only */
    addr.sin_port = htons(port);
    if (bind(l, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(l, 2) != 0) {
        close(l);
        return -1;
    }
    *listen_fd = l;
    return 0;
}

int continuity_native_server_start_lan(int *listen_fd, uint16_t *port) {
    if (!listen_fd || !port) return -1;
    int l = socket(AF_INET, SOCK_STREAM, 0);
    if (l < 0) return -1;
    int one = 1;
    (void)setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY); /* 0.0.0.0: LAN-reachable */
    addr.sin_port = 0;
    if (bind(l, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(l, 2) != 0) {
        close(l);
        return -1;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(l, (struct sockaddr *)&addr, &alen) != 0) {
        close(l);
        return -1;
    }
    *port = ntohs(addr.sin_port);
    *listen_fd = l;
    return 0;
}

int continuity_native_server_start_lan_port(int *listen_fd, uint16_t port) {
    return continuity_native_server_start_addr_port(listen_fd, "0.0.0.0", port);
}

int continuity_native_server_start_addr_port(int *listen_fd, const char *bind_ip, uint16_t port) {
    if (!listen_fd || !bind_ip || !bind_ip[0]) return -1;
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
    memset(&v4, 0, sizeof(v4));
    memset(&v6, 0, sizeof(v6));
    if (inet_pton(AF_INET, bind_ip, &v4.sin_addr) == 1) {
        int l = socket(AF_INET, SOCK_STREAM, 0);
        if (l < 0) return -1;
        int one = 1;
        (void)setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        v4.sin_family = AF_INET;
        v4.sin_port = htons(port);
        if (bind(l, (struct sockaddr *)&v4, sizeof(v4)) != 0 || listen(l, 8) != 0) {
            close(l);
            return -1;
        }
        *listen_fd = l;
        return 0;
    }
    if (inet_pton(AF_INET6, bind_ip, &v6.sin6_addr) == 1) {
        int l = socket(AF_INET6, SOCK_STREAM, 0);
        if (l < 0) return -1;
        int one = 1;
        (void)setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        v6.sin6_family = AF_INET6;
        v6.sin6_port = htons(port);
        if (bind(l, (struct sockaddr *)&v6, sizeof(v6)) != 0 || listen(l, 8) != 0) {
            close(l);
            return -1;
        }
        *listen_fd = l;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

static int native_peer_receive_internal(
    int peer, char *peer_id_out, size_t peer_cap, char *mime_out,
    size_t mime_cap, char *file_name_out, size_t fname_cap,
    char *sha256_out, size_t sha_cap, int *payload_fd, uint64_t *len_out,
    continuity_native_input_request_handler input_handler, void *context,
    bool *input_handled_out) {
    if (input_handled_out) *input_handled_out = false;
    if (file_name_out && fname_cap > 0U) file_name_out[0] = '\0';
    if (sha256_out && sha_cap > 0U) sha256_out[0] = '\0';
    if (!peer_id_out || !mime_out || !payload_fd || !len_out) {
        peer_reason("invalid-output");
        return -1;
    }
    peer_reason("none");
    *payload_fd = -1;
    *len_out = 0;
    peer_id_out[0] = '\0';
    mime_out[0] = '\0';
    set_io_timeouts(peer, CONTINUITY_IO_TIMEOUT_MS);

    uint8_t *storage = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    uint8_t *chunk_buf = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    if (!storage || !chunk_buf) {
        free(storage);
        free(chunk_buf);
        peer_reason("no-memory");
        return -1;
    }

    /* handshake: the peer declares its own opaque identifier, then we answer
     * with ours. The declared identifier is display and correlation data only;
     * it is never treated as verified trust, so origin stays unproven. */
    continuity_frame frame;
    if (recv_envelope(peer, &frame, storage, CONTINUITY_FRAME_MAX_PAYLOAD) != 0) { peer_reason("handshake-frame"); goto fail; }
    if (frame.type != CONTINUITY_MSG_REQUEST || frame.length == 0) { peer_reason("handshake-type"); goto fail; }
    if (envelope_find_string(frame.payload, frame.length, "peerId", peer_id_out, peer_cap) != 0) { peer_reason("handshake-id"); goto fail; }
    /* The declared identifier is never trusted, but it must still be a
     * well-formed identifier before it is echoed, stored or shown. */
    if (!continuity_peer_id_valid(peer_id_out)) { peer_reason("handshake-charset"); goto fail; }
    if (envelope_mentions_key(frame.payload, frame.length, "capability")) {
        char capability[32] = {0};
        bool input_v1 = envelope_find_string(frame.payload, frame.length,
                                             "capability", capability,
                                             sizeof(capability)) == 0 &&
                        strcmp(capability, "input/v1") == 0;
        if (!input_v1) {
            peer_reason("unsupported-capability");
            goto fail;
        }
        if (!input_handler) {
            peer_reason("input-not-armed");
            goto fail;
        }
        if (input_handler(peer, &frame, peer_id_out, context) == 0) {
            if (input_handled_out) *input_handled_out = true;
            free(storage);
            free(chunk_buf);
            return 0;
        }
        if (!g_peer_reason[0] || strcmp(g_peer_reason, "none") == 0)
            peer_reason("input-handler-refused");
        goto fail;
    }

    char self_id[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(self_id, sizeof(self_id)) != 0) { peer_reason("self-identity"); goto fail; }
    /* A peer that declares our own machine identity is a loop: the same seat
     * would offer a payload to itself and then read it back as if it arrived
     * from another machine. Suppress it here, before any payload is accepted,
     * spooled or recorded. */
    if (strcmp(peer_id_out, self_id) == 0) { peer_reason("self-loop"); goto fail; }
    char reply[CONTINUITY_ENVELOPE_MAX];
    if (envelope_build(reply, sizeof(reply), "peerId", self_id, (uint64_t)CONTINUITY_IPC_VERSION, "version") != 0) goto fail;
    if (send_envelope(peer, CONTINUITY_MSG_RESPONSE, frame.seq, false, reply, strlen(reply)) != 0) { peer_reason("handshake-reply"); goto fail; }

    /* metadata: declared MIME and exact byte count */
    if (recv_envelope(peer, &frame, storage, CONTINUITY_FRAME_MAX_PAYLOAD) != 0) { peer_reason("meta-frame"); goto fail; }
    if (frame.type != CONTINUITY_MSG_REQUEST || frame.length == 0) { peer_reason("meta-type"); goto fail; }
    uint64_t declared = 0;
    if (envelope_find_string(frame.payload, frame.length, "mime", mime_out, mime_cap) != 0) { peer_reason("meta-mime"); goto fail; }
    if (!continuity_mime_valid(mime_out)) { peer_reason("meta-charset"); goto fail; }
    if (envelope_find_uint(frame.payload, frame.length, "bytes", &declared) != 0) { peer_reason("meta-bytes"); goto fail; }
    if (declared == 0 || declared > CONTINUITY_NATIVE_MAX_TRANSFER) { peer_reason("meta-size"); goto fail; }
    char declared_fname[CONTINUITY_FILE_NAME_LEN] = "";
    char declared_sha[CONTINUITY_SHA256_HEX_LEN] = "";
    if (envelope_mentions_key(frame.payload, frame.length, "fileName")) {
        if (envelope_find_string(frame.payload, frame.length, "fileName",
                                 declared_fname, sizeof(declared_fname)) != 0 ||
            !continuity_file_name_valid(declared_fname)) {
            peer_reason("meta-filename");
            goto fail;
        }
    }
    if (envelope_mentions_key(frame.payload, frame.length, "sha256")) {
        if (envelope_find_string(frame.payload, frame.length, "sha256",
                                 declared_sha, sizeof(declared_sha)) != 0 ||
            !continuity_sha256_hex_valid(declared_sha)) {
            peer_reason("meta-sha256");
            goto fail;
        }
    }

    int memfd = (int)syscall(SYS_memfd_create, "synapse-peer", MFD_ALLOW_SEALING);
    if (memfd < 0) { peer_reason("memfd"); goto fail; }
    uint64_t received = 0;
    bool saw_final = false;
    for (;;) {
        continuity_frame chunk;
        /* Every exit from this loop names its stage. Without a stage the CLI
         * prints reason=none, which is how a reset connection was being
         * reported: an unexplained transport failure the operator cannot
         * attribute. */
        if (recv_envelope(peer, &chunk, chunk_buf, CONTINUITY_FRAME_MAX_PAYLOAD) != 0) {
            peer_reason("chunk-frame");
            close(memfd);
            goto fail;
        }
        if (chunk.type != CONTINUITY_MSG_REQUEST || chunk.length == 0) {
            peer_reason("chunk-type");
            close(memfd);
            goto fail;
        }
        if (received + chunk.length > declared) {
            close(memfd);
            peer_reason("overflow");
            goto fail;
        }
        if (write(memfd, chunk.payload, chunk.length) != (ssize_t)chunk.length) {
            peer_reason("payload-write");
            close(memfd);
            goto fail;
        }
        received += chunk.length;
        if (chunk.flags & CONTINUITY_FRAME_FLAG_FINAL) {
            saw_final = true;
            break;
        }
    }
    /* A stream that stops early or overshoots the declared count is a failed
     * transfer, never a partial success. */
    if (!saw_final || received != declared) {
        close(memfd);
        peer_reason("short-stream");
        goto fail;
    }
    char computed_sha[CONTINUITY_SHA256_HEX_LEN] = "";
    if (continuity_fd_sha256_hex(memfd, received, computed_sha) != 0) {
        close(memfd);
        peer_reason("sha256-compute");
        goto fail;
    }
    if (declared_sha[0] && strcmp(declared_sha, computed_sha) != 0) {
        close(memfd);
        peer_reason("sha256-mismatch");
        goto fail;
    }
    if (fcntl(memfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(memfd);
        peer_reason("sealing");
        goto fail;
    }
    if (file_name_out && fname_cap > 0U && declared_fname[0])
        snprintf(file_name_out, fname_cap, "%s", declared_fname);
    if (sha256_out && sha_cap > 0U)
        snprintf(sha256_out, sha_cap, "%s", computed_sha);
    *payload_fd = memfd;
    *len_out = received;
    free(storage);
    free(chunk_buf);
    return 0;

fail:
    free(storage);
    free(chunk_buf);
    /* "none" is the untouched initial state, so it has to be replaced too:
     * checking only for an empty buffer left every untagged failure path
     * reporting reason=none. */
    if (g_peer_reason[0] == 0 || strcmp(g_peer_reason, "none") == 0) peer_reason("exchange");
    return -1;
}

int continuity_native_peer_receive(
    int peer, char *peer_id_out, size_t peer_cap, char *mime_out,
    size_t mime_cap, int *payload_fd, uint64_t *len_out) {
    return native_peer_receive_internal(peer, peer_id_out, peer_cap, mime_out,
                                        mime_cap, NULL, 0U, NULL, 0U,
                                        payload_fd, len_out,
                                        NULL, NULL, NULL);
}

int continuity_native_peer_receive_dispatch(
    int peer, char *peer_id_out, size_t peer_cap, char *mime_out,
    size_t mime_cap, int *payload_fd, uint64_t *len_out,
    continuity_native_input_request_handler input_handler, void *context,
    bool *input_handled_out) {
    if (!input_handled_out) {
        peer_reason("invalid-output");
        return -1;
    }
    return native_peer_receive_internal(peer, peer_id_out, peer_cap, mime_out,
                                        mime_cap, NULL, 0U, NULL, 0U,
                                        payload_fd, len_out,
                                        input_handler, context, input_handled_out);
}

int continuity_native_peer_receive_dispatch_meta(
    int peer, char *peer_id_out, size_t peer_cap, char *mime_out,
    size_t mime_cap, char *file_name_out, size_t fname_cap,
    char *sha256_out, size_t sha_cap, int *payload_fd, uint64_t *len_out,
    continuity_native_input_request_handler input_handler, void *context,
    bool *input_handled_out) {
    if (!input_handled_out) {
        peer_reason("invalid-output");
        return -1;
    }
    return native_peer_receive_internal(peer, peer_id_out, peer_cap, mime_out,
                                        mime_cap, file_name_out, fname_cap,
                                        sha256_out, sha_cap,
                                        payload_fd, len_out,
                                        input_handler, context, input_handled_out);
}

static int input_handshake_build(char *out, size_t cap, const char *peer_id,
                                 const char *capability) {
    if (!out || cap == 0 || !continuity_peer_id_valid(peer_id) || !capability) return -1;
    char *document = NULL;
    size_t document_len = 0;
    FILE *stream = open_memstream(&document, &document_len);
    if (!stream) return -1;
    fputc('{', stream);
    synapse_json_string(stream, "peerId");
    fputc(':', stream);
    synapse_json_string(stream, peer_id);
    fprintf(stream, ",\"version\":%u,", (unsigned)CONTINUITY_IPC_VERSION);
    synapse_json_string(stream, "capability");
    fputc(':', stream);
    synapse_json_string(stream, capability);
    fputc('}', stream);
    if (fclose(stream) != 0 || !document) {
        free(document);
        return -1;
    }
    int result = -1;
    if (document_len < cap) {
        memcpy(out, document, document_len);
        out[document_len] = '\0';
        result = 0;
    }
    free(document);
    return result;
}

static int input_handshake_deadline(uint64_t *deadline_out) {
    if (!deadline_out) return -1;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec < 0) return -1;
    uint64_t now_ms = (uint64_t)now.tv_sec * 1000U +
                      (uint64_t)now.tv_nsec / 1000000U;
    if (now_ms > UINT64_MAX - CONTINUITY_INPUT_HANDSHAKE_TIMEOUT_MS) return -1;
    *deadline_out = now_ms + CONTINUITY_INPUT_HANDSHAKE_TIMEOUT_MS;
    return 0;
}

static int input_handshake_wait_until(int fd, short events, uint64_t deadline_ms) {
    for (;;) {
        struct timespec now;
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec < 0) return -1;
        uint64_t now_ms = (uint64_t)now.tv_sec * 1000U +
                          (uint64_t)now.tv_nsec / 1000000U;
        if (now_ms >= deadline_ms) {
            errno = ETIMEDOUT;
            return -1;
        }
        uint64_t remaining = deadline_ms - now_ms;
        int timeout_ms = remaining > (uint64_t)INT_MAX ? INT_MAX : (int)remaining;
        struct pollfd descriptor = {.fd = fd, .events = events, .revents = 0};
        int result = poll(&descriptor, 1, timeout_ms);
        if (result < 0 && errno == EINTR) continue;
        if (result == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        if (result < 0 || (descriptor.revents & POLLNVAL)) return -1;
        if (descriptor.revents & events) return 0;
        if (descriptor.revents & (POLLERR | POLLHUP)) return 0;
        errno = EIO;
        return -1;
    }
}

static int input_handshake_read_until(int fd, uint8_t *buffer, size_t length,
                                      uint64_t deadline_ms) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t count = recv(fd, buffer + offset, length - offset, MSG_DONTWAIT);
        if (count > 0) {
            offset += (size_t)count;
            continue;
        }
        if (count == 0) {
            errno = ECONNRESET;
            return -1;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (input_handshake_wait_until(fd, POLLIN, deadline_ms) == 0) continue;
        }
        return -1;
    }
    return 0;
}

static int input_handshake_write_until(int fd, const uint8_t *buffer, size_t length,
                                       uint64_t deadline_ms) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t count = send(fd, buffer + offset, length - offset,
                             MSG_NOSIGNAL | MSG_DONTWAIT);
        if (count > 0) {
            offset += (size_t)count;
            continue;
        }
        if (count < 0 && errno == EINTR) continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (input_handshake_wait_until(fd, POLLOUT, deadline_ms) == 0) continue;
        }
        return -1;
    }
    return 0;
}

static int input_handshake_send(int peer, uint8_t type, const char *document) {
    if (peer < 0 || !document) return -1;
    size_t document_len = strlen(document);
    uint8_t wire[CONTINUITY_FRAME_HEADER + CONTINUITY_FRAME_MAX_PAYLOAD];
    continuity_frame frame = {
        .type = type,
        .flags = 0,
        .seq = 1U,
        .length = (uint32_t)document_len,
        .payload = (const uint8_t *)document,
    };
    size_t wire_len = 0;
    if (document_len > CONTINUITY_FRAME_MAX_PAYLOAD ||
        continuity_frame_encode(&frame, wire, sizeof(wire), &wire_len) != 0)
        return -1;
    uint64_t deadline = 0;
    if (input_handshake_deadline(&deadline) != 0) return -1;
    return input_handshake_write_until(peer, wire, wire_len, deadline);
}

static int input_handshake_recv_frame(int peer, continuity_frame *frame,
                                      uint8_t *wire, size_t wire_cap) {
    if (peer < 0 || !frame || !wire || wire_cap < CONTINUITY_FRAME_HEADER)
        return -1;
    uint64_t deadline = 0;
    if (input_handshake_deadline(&deadline) != 0) return -1;
    if (input_handshake_read_until(peer, wire, CONTINUITY_FRAME_HEADER, deadline) != 0)
        return -1;
    uint32_t payload_len = (uint32_t)wire[12] | ((uint32_t)wire[13] << 8) |
                          ((uint32_t)wire[14] << 16) | ((uint32_t)wire[15] << 24);
    if (payload_len > CONTINUITY_FRAME_MAX_PAYLOAD ||
        CONTINUITY_FRAME_HEADER + (size_t)payload_len > wire_cap)
        return -1;
    if (input_handshake_read_until(peer, wire + CONTINUITY_FRAME_HEADER,
                                   payload_len, deadline) != 0)
        return -1;
    return continuity_frame_decode(wire, CONTINUITY_FRAME_HEADER + payload_len, frame);
}

static void input_handshake_skip_space(const uint8_t *document, size_t length,
                                       size_t *cursor) {
    while (*cursor < length &&
           (document[*cursor] == ' ' || document[*cursor] == '\t' ||
            document[*cursor] == '\n' || document[*cursor] == '\r'))
        (*cursor)++;
}

static int input_handshake_string(const uint8_t *document, size_t length,
                                  size_t *cursor, char *out, size_t out_cap) {
    if (*cursor >= length || document[(*cursor)++] != '"' || !out || out_cap == 0)
        return -1;
    size_t written = 0;
    while (*cursor < length) {
        uint8_t ch = document[(*cursor)++];
        if (ch == '"') {
            out[written] = '\0';
            return 0;
        }
        if (ch < 0x20U || ch > 0x7EU || ch == '\\' || written + 1U >= out_cap)
            return -1;
        out[written++] = (char)ch;
    }
    return -1;
}

static int input_handshake_document_parse(
    const uint8_t *document, size_t length, char *peer_id, size_t peer_cap,
    char *capability, size_t capability_cap, uint64_t *version) {
    if (!document || !peer_id || peer_cap == 0 || !capability ||
        capability_cap == 0 || !version)
        return -1;
    size_t cursor = 0;
    unsigned fields = 0;
    input_handshake_skip_space(document, length, &cursor);
    if (cursor >= length || document[cursor++] != '{') return -1;
    for (;;) {
        char key[16] = {0};
        input_handshake_skip_space(document, length, &cursor);
        if (input_handshake_string(document, length, &cursor, key, sizeof(key)) != 0)
            return -1;
        input_handshake_skip_space(document, length, &cursor);
        if (cursor >= length || document[cursor++] != ':') return -1;
        input_handshake_skip_space(document, length, &cursor);

        unsigned field = 0;
        if (strcmp(key, "peerId") == 0) {
            field = 1U;
            if (input_handshake_string(document, length, &cursor, peer_id, peer_cap) != 0)
                return -1;
        } else if (strcmp(key, "capability") == 0) {
            field = 2U;
            if (input_handshake_string(document, length, &cursor, capability,
                                       capability_cap) != 0)
                return -1;
        } else if (strcmp(key, "version") == 0) {
            field = 4U;
            if (cursor >= length || document[cursor] < '0' || document[cursor] > '9')
                return -1;
            uint64_t parsed = 0;
            size_t digits = 0;
            while (cursor < length && document[cursor] >= '0' && document[cursor] <= '9') {
                uint64_t digit = (uint64_t)(document[cursor++] - '0');
                if (parsed > (UINT64_MAX - digit) / 10U) return -1;
                parsed = parsed * 10U + digit;
                digits++;
            }
            if (digits > 1U && document[cursor - digits] == '0') return -1;
            *version = parsed;
        } else {
            return -1;
        }
        if ((fields & field) != 0) return -1;
        fields |= field;

        input_handshake_skip_space(document, length, &cursor);
        if (cursor < length && document[cursor] == ',') {
            cursor++;
            continue;
        }
        if (cursor < length && document[cursor] == '}') {
            cursor++;
            break;
        }
        return -1;
    }
    input_handshake_skip_space(document, length, &cursor);
    return cursor == length && fields == 7U ? 0 : -1;
}

static int input_handshake_receive(int peer, uint8_t expected_type,
                                   char *peer_id, size_t peer_cap,
                                   char *capability, size_t capability_cap,
                                   uint64_t *version) {
    size_t wire_cap = CONTINUITY_FRAME_HEADER + CONTINUITY_FRAME_MAX_PAYLOAD;
    uint8_t *storage = malloc(wire_cap);
    if (!storage) {
        peer_reason("input-no-memory");
        return -1;
    }
    continuity_frame frame;
    if (input_handshake_recv_frame(peer, &frame, storage, wire_cap) != 0) {
        peer_reason("input-handshake-frame");
        free(storage);
        return -1;
    }
    uint64_t remote_version = 0;
    if (frame.type != expected_type || frame.flags != 0 || frame.seq != 1U ||
        frame.length == 0 ||
        input_handshake_document_parse(frame.payload, frame.length, peer_id, peer_cap,
                                       capability, capability_cap, &remote_version) != 0 ||
        !continuity_peer_id_valid(peer_id)) {
        peer_reason("input-handshake-fields");
        free(storage);
        return -1;
    }
    free(storage);
    *version = remote_version;
    return 0;
}

int continuity_native_input_handshake_client(int peer, const char *local_peer_id,
                                             const char *selected_peer_id,
                                             char *declared_peer_id_out, size_t peer_cap) {
    peer_reason("none");
    if (peer < 0 || !continuity_peer_id_valid(local_peer_id) ||
        !continuity_peer_id_valid(selected_peer_id) || !declared_peer_id_out ||
        peer_cap < CONTINUITY_PEER_ID_LEN ||
        strcmp(local_peer_id, selected_peer_id) == 0) {
        peer_reason("input-args");
        return -1;
    }
    declared_peer_id_out[0] = '\0';

    char envelope[CONTINUITY_ENVELOPE_MAX];
    if (input_handshake_build(envelope, sizeof(envelope), local_peer_id, "input/v1") != 0 ||
        input_handshake_send(peer, CONTINUITY_MSG_REQUEST, envelope) != 0) {
        peer_reason("input-handshake-send");
        return -1;
    }
    char remote_peer_id[CONTINUITY_PEER_ID_LEN] = {0};
    char capability[32] = {0};
    uint64_t version = 0;
    if (input_handshake_receive(peer, CONTINUITY_MSG_RESPONSE, remote_peer_id,
                                sizeof(remote_peer_id), capability, sizeof(capability),
                                &version) != 0)
        return -1;
    if (version != CONTINUITY_IPC_VERSION || strcmp(capability, "input/v1") != 0) {
        peer_reason("input-cap-refused");
        return -1;
    }
    if (strcmp(remote_peer_id, selected_peer_id) != 0) {
        peer_reason("input-peer-mismatch");
        return -1;
    }
    snprintf(declared_peer_id_out, peer_cap, "%s", remote_peer_id);
    peer_reason("none");
    return 0;
}

static int input_handshake_server_frame_impl(
    int peer, const continuity_frame *request, const char *local_peer_id,
    const char *selected_peer_id, char *declared_peer_id_out, size_t peer_cap) {
    peer_reason("none");
    if (peer < 0 || !request || !continuity_peer_id_valid(local_peer_id) ||
        !continuity_peer_id_valid(selected_peer_id) || !declared_peer_id_out ||
        peer_cap < CONTINUITY_PEER_ID_LEN ||
        strcmp(local_peer_id, selected_peer_id) == 0) {
        peer_reason("input-args");
        return -1;
    }
    declared_peer_id_out[0] = '\0';

    char remote_peer_id[CONTINUITY_PEER_ID_LEN] = {0};
    char capability[32] = {0};
    uint64_t version = 0;
    if (request->type != CONTINUITY_MSG_REQUEST || request->flags != 0 ||
        request->seq != 1U || request->length == 0 ||
        input_handshake_document_parse(request->payload, request->length,
                                       remote_peer_id, sizeof(remote_peer_id),
                                       capability, sizeof(capability), &version) != 0 ||
        !continuity_peer_id_valid(remote_peer_id)) {
        peer_reason("input-handshake-fields");
        return -1;
    }
    if (version != CONTINUITY_IPC_VERSION || strcmp(capability, "input/v1") != 0) {
        peer_reason("input-cap-refused");
        return -1;
    }

    const char *response_capability = "input/v1";
    bool selected = strcmp(remote_peer_id, selected_peer_id) == 0;
    if (!selected) response_capability = "input/refused";
    char envelope[CONTINUITY_ENVELOPE_MAX];
    if (input_handshake_build(envelope, sizeof(envelope), local_peer_id,
                              response_capability) != 0 ||
        input_handshake_send(peer, CONTINUITY_MSG_RESPONSE, envelope) != 0) {
        peer_reason("input-handshake-reply");
        return -1;
    }
    if (!selected) {
        peer_reason("input-peer-mismatch");
        return -1;
    }
    snprintf(declared_peer_id_out, peer_cap, "%s", remote_peer_id);
    peer_reason("none");
    return 0;
}

int continuity_native_input_handshake_server_frame(
    int peer, const continuity_frame *request, const char *local_peer_id,
    const char *selected_peer_id, char *declared_peer_id_out, size_t peer_cap) {
    return input_handshake_server_frame_impl(peer, request, local_peer_id,
                                             selected_peer_id,
                                             declared_peer_id_out, peer_cap);
}

int continuity_native_input_handshake_server(int peer, const char *local_peer_id,
                                             const char *selected_peer_id,
                                             char *declared_peer_id_out, size_t peer_cap) {
    peer_reason("none");
    if (peer < 0 || !continuity_peer_id_valid(local_peer_id) ||
        !continuity_peer_id_valid(selected_peer_id) || !declared_peer_id_out ||
        peer_cap < CONTINUITY_PEER_ID_LEN ||
        strcmp(local_peer_id, selected_peer_id) == 0) {
        peer_reason("input-args");
        return -1;
    }
    declared_peer_id_out[0] = '\0';

    size_t wire_cap = CONTINUITY_FRAME_HEADER + CONTINUITY_FRAME_MAX_PAYLOAD;
    uint8_t *storage = malloc(wire_cap);
    if (!storage) {
        peer_reason("input-no-memory");
        return -1;
    }
    continuity_frame request = {0};
    if (input_handshake_recv_frame(peer, &request, storage, wire_cap) != 0) {
        peer_reason("input-handshake-frame");
        free(storage);
        return -1;
    }
    int result = input_handshake_server_frame_impl(
        peer, &request, local_peer_id, selected_peer_id,
        declared_peer_id_out, peer_cap);
    free(storage);
    return result;
}

int continuity_native_server_accept(int listen_fd, char *peer_id_out, size_t peer_cap, char *mime_out, size_t mime_cap,
                                    int *payload_fd, uint64_t *len_out) {
    if (wait_fd(listen_fd, POLLIN, CONTINUITY_ACCEPT_TIMEOUT_MS) != 0) { peer_reason("accept-timeout"); return -1; }
    int peer = accept(listen_fd, NULL, NULL);
    if (peer < 0) return -1;
    int rc = continuity_native_peer_receive(peer, peer_id_out, peer_cap, mime_out, mime_cap, payload_fd, len_out);
    close(peer);
    return rc;
}

int continuity_native_client_send_fd(const char *host, uint16_t port, const char *peer_id,
                                     int input_fd, uint64_t total, const char *mime,
                                     const char *file_name, const char *sha256_hex) {
    if (!host || input_fd < 0 || !mime || !*mime) return -1;
    peer_reason("none");
    if (total == 0U || total > CONTINUITY_NATIVE_MAX_TRANSFER) {
        peer_reason("input-size-invalid");
        return -1;
    }
    if (file_name && file_name[0] && !continuity_file_name_valid(file_name)) {
        peer_reason("invalid-filename");
        return -1;
    }
    if (sha256_hex && sha256_hex[0] && !continuity_sha256_hex_valid(sha256_hex)) {
        peer_reason("invalid-sha256");
        return -1;
    }
    if (lseek(input_fd, 0, SEEK_SET) < 0) {
        peer_reason("input-lseek");
        return -1;
    }

    union {
        struct sockaddr_in v4;
        struct sockaddr_in6 v6;
    } addr;
    memset(&addr, 0, sizeof(addr));
    socklen_t addr_len = 0;
    int family = AF_INET;
    if (inet_pton(AF_INET, host, &addr.v4.sin_addr) == 1) {
        addr.v4.sin_family = AF_INET;
        addr.v4.sin_port = htons(port);
        addr_len = sizeof(addr.v4);
        family = AF_INET;
    } else if (inet_pton(AF_INET6, host, &addr.v6.sin6_addr) == 1) {
        addr.v6.sin6_family = AF_INET6;
        addr.v6.sin6_port = htons(port);
        addr_len = sizeof(addr.v6);
        family = AF_INET6;
    } else {
        peer_reason("invalid-address");
        return -1;
    }
    if (port == 0) { peer_reason("invalid-port"); return -1; }

    char reason_before[24];
    snprintf(reason_before, sizeof(reason_before), "%s", continuity_native_peer_last_reason());

    int c = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (c < 0) {
        peer_reason("socket-failed");
        return -1;
    }
    if (connect_bounded(c, (struct sockaddr *)&addr, addr_len, CONTINUITY_IO_TIMEOUT_MS) != 0) {
        close(c);
        if (strcmp(continuity_native_peer_last_reason(), reason_before) == 0)
            peer_reason("connect-failed");
        return -1;
    }
    set_io_timeouts(c, CONTINUITY_IO_TIMEOUT_MS);

    char self_id[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(self_id, sizeof(self_id)) != 0) {
        close(c);
        return -1;
    }
    const char *declared = self_id;
    if (peer_id && continuity_peer_id_valid(peer_id)) declared = peer_id;

    char envelope[CONTINUITY_ENVELOPE_MAX];
    if (envelope_build(envelope, sizeof(envelope), "peerId", declared,
                       (uint64_t)CONTINUITY_IPC_VERSION, "version") != 0) {
        peer_reason("handshake-build");
        close(c);
        return -1;
    }
    if (send_envelope(c, CONTINUITY_MSG_REQUEST, 1, false, envelope, strlen(envelope)) != 0) {
        peer_reason("handshake-send");
        close(c);
        return -1;
    }

    uint8_t *storage = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    continuity_frame frame;
    if (!storage) {
        peer_reason("no-memory");
        close(c);
        return -1;
    }
    if (recv_envelope(c, &frame, storage, CONTINUITY_FRAME_MAX_PAYLOAD) != 0) {
        peer_reason(errno == EAGAIN || errno == ETIMEDOUT ? "handshake-timeout" : "peer-refused");
        free(storage);
        close(c);
        return -1;
    }
    if (frame.type != CONTINUITY_MSG_RESPONSE) {
        peer_reason("handshake-type");
        free(storage);
        close(c);
        return -1;
    }
    free(storage);

    char meta[CONTINUITY_ENVELOPE_MAX];
    char *mem = NULL;
    size_t mem_len = 0;
    FILE *stream = open_memstream(&mem, &mem_len);
    if (!stream) {
        close(c);
        return -1;
    }
    fputc('{', stream);
    synapse_json_string(stream, "mime");
    fputc(':', stream);
    synapse_json_string(stream, mime);
    fputs(",\"bytes\":", stream);
    fprintf(stream, "%llu", (unsigned long long)total);
    if (file_name && file_name[0]) {
        fputc(',', stream);
        synapse_json_string(stream, "fileName");
        fputc(':', stream);
        synapse_json_string(stream, file_name);
    }
    if (sha256_hex && sha256_hex[0]) {
        fputc(',', stream);
        synapse_json_string(stream, "sha256");
        fputc(':', stream);
        synapse_json_string(stream, sha256_hex);
    }
    fputc('}', stream);
    if (fclose(stream) != 0 || !mem || mem_len >= sizeof(meta)) {
        free(mem);
        close(c);
        return -1;
    }
    memcpy(meta, mem, mem_len);
    meta[mem_len] = '\0';
    free(mem);
    if (send_envelope(c, CONTINUITY_MSG_REQUEST, 2, false, meta, strlen(meta)) != 0) {
        close(c);
        return -1;
    }

    uint8_t *chunk = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    if (!chunk) {
        close(c);
        return -1;
    }
    uint64_t sent = 0;
    uint32_t seq = 3;
    for (;;) {
        ssize_t n = read(input_fd, chunk, CONTINUITY_FRAME_MAX_PAYLOAD);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(chunk);
            close(c);
            return -1;
        }
        bool final = (uint64_t)sent + (uint64_t)n >= total;
        if (n == 0 && !final) {
            free(chunk);
            close(c);
            return -1;
        }
        if (n > 0) {
            if (send_envelope(c, CONTINUITY_MSG_REQUEST, seq++, final, chunk, (size_t)n) != 0) {
                free(chunk);
                close(c);
                return -1;
            }
            sent += (uint64_t)n;
        }
        if (final) break;
    }
    free(chunk);
    close(c);
    return sent == total ? 0 : -1;
}

int continuity_native_client_send(const char *host, uint16_t port, const char *peer_id, const char *in_path,
                                  const char *mime) {
    if (!host || !in_path || !mime || !*mime) return -1;
    peer_reason("none");
    int input_fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (input_fd < 0) { peer_reason("input-unreadable"); return -1; }
    struct stat info;
    if (fstat(input_fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        close(input_fd);
        peer_reason("input-not-regular");
        return -1;
    }
    if (info.st_size == 0 || (uint64_t)info.st_size > CONTINUITY_NATIVE_MAX_TRANSFER) {
        close(input_fd);
        peer_reason("input-size-invalid");
        return -1;
    }
    uint64_t total = (uint64_t)info.st_size;
    char sha256[CONTINUITY_SHA256_HEX_LEN] = "";
    char fname[CONTINUITY_FILE_NAME_LEN] = "";
    if (continuity_fd_sha256_hex(input_fd, total, sha256) != 0) {
        close(input_fd);
        peer_reason("sha256-compute");
        return -1;
    }
    if (strncmp(mime, "application/x-synapse-", 22) != 0) {
        (void)continuity_file_basename_sanitize(in_path, fname, sizeof(fname));
    }
    int rc = continuity_native_client_send_fd(host, port, peer_id, input_fd, total, mime,
                                              fname[0] ? fname : NULL, sha256);
    close(input_fd);
    return rc;
}

int continuity_native_client_connect(const char *host, uint16_t port, const char *peer_id,
                                     int *payload_fd, uint64_t *len_out) {
    /* peer_id may be NULL: the caller then declares this machine's identity. */
    if (!host || !payload_fd || !len_out) return -1;
    *payload_fd = -1;
    *len_out = 0;

    int c = socket(AF_INET, SOCK_STREAM, 0);
    if (c < 0) return -1;
    union {
        struct sockaddr_in v4;
        struct sockaddr_in6 v6;
    } addr;
    memset(&addr, 0, sizeof(addr));
    socklen_t addr_len = 0;
    if (inet_pton(AF_INET, host, &addr.v4.sin_addr) == 1) {
        addr.v4.sin_family = AF_INET;
        addr.v4.sin_port = htons(port);
        addr_len = sizeof(addr.v4);
    } else if (inet_pton(AF_INET6, host, &addr.v6.sin6_addr) == 1) {
        addr.v6.sin6_family = AF_INET6;
        addr.v6.sin6_port = htons(port);
        addr_len = sizeof(addr.v6);
    } else {
        close(c);
        return -1;
    }
    if (connect_bounded(c, (struct sockaddr *)&addr, addr_len, CONTINUITY_IO_TIMEOUT_MS) != 0) {
        close(c);
        return -1;
    }
    set_io_timeouts(c, CONTINUITY_IO_TIMEOUT_MS);

    char self_id[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(self_id, sizeof(self_id)) != 0) {
        close(c);
        return -1;
    }
    /* Same declared-identity rule as the send path above. */
    const char *declared = self_id;
    if (peer_id && continuity_peer_id_valid(peer_id)) declared = peer_id;
    char envelope[CONTINUITY_ENVELOPE_MAX];
    if (envelope_build(envelope, sizeof(envelope), "peerId", declared, (uint64_t)CONTINUITY_IPC_VERSION, "version") != 0) {
        peer_reason("handshake-build");
        close(c);
        return -1;
    }
    if (send_envelope(c, CONTINUITY_MSG_REQUEST, 1, false, envelope, strlen(envelope)) != 0) {
        peer_reason("handshake-send");
        close(c);
        return -1;
    }
    const char payload[] = "synapse-peer-payload-42";
    char meta[CONTINUITY_ENVELOPE_MAX];
    if (envelope_build(meta, sizeof(meta), "mime", "text/plain", (uint64_t)(sizeof(payload) - 1), "bytes") != 0) {
        close(c);
        return -1;
    }
    if (send_envelope(c, CONTINUITY_MSG_REQUEST, 2, false, meta, strlen(meta)) != 0) {
        close(c);
        return -1;
    }
    if (send_envelope(c, CONTINUITY_MSG_REQUEST, 3, true, payload, sizeof(payload) - 1) != 0) {
        close(c);
        return -1;
    }
    close(c);
    *len_out = sizeof(payload) - 1;
    return 0;
}

int continuity_native_peer_loopback(continuity_native_peer_loopback_report *report) {
    if (!report) return -1;
    memset(report, 0, sizeof(*report));

    int listen_fd = -1;
    uint16_t port = 0;
    if (continuity_native_server_start(&listen_fd, &port) != 0) return -1;

    int payload_fd = -1;
    uint64_t len = 0;
    char peer_id[CONTINUITY_PEER_ID_LEN];
    char mime[CONTINUITY_MIME_LEN];
    uint64_t clen = 0;
    if (continuity_native_client_connect("127.0.0.1", port, "peer-client", &payload_fd, &clen) != 0) {
        close(listen_fd);
        return -1;
    }
    payload_fd = -1;
    if (continuity_native_server_accept(listen_fd, peer_id, sizeof(peer_id), mime, sizeof(mime), &payload_fd, &len) != 0) {
        close(listen_fd);
        return -1;
    }
    report->handshake_ok = peer_id[0] != '\0';

    char check[64];
    if (lseek(payload_fd, 0, SEEK_SET) < 0) {
        close(payload_fd);
        close(listen_fd);
        return -1;
    }
    ssize_t n = read(payload_fd, check, sizeof(check));
    const char expect[] = "synapse-peer-payload-42";
    bool content_ok = (n == (ssize_t)(sizeof(expect) - 1)) && (memcmp(check, expect, sizeof(expect) - 1) == 0);
    close(payload_fd);
    close(listen_fd);
    report->sealed_ok = true;
    report->content_ok = content_ok;
    return content_ok ? 0 : -1;
}

int continuity_native_connect_to_peer(const char *peer_id, int *socket_out,
                                      char *address_out, size_t address_cap,
                                      uint16_t *port_out,
                                      char *reason, size_t reason_cap) {
#define CONNECT_REASON(text) do { \
    if (reason && reason_cap) snprintf(reason, reason_cap, "%s", (text)); \
    if (socket_out) *socket_out = -1; \
    errno = 0; \
    return -1; \
} while (0)
    if (socket_out) *socket_out = -1;
    if (address_out && address_cap) address_out[0] = '\0';
    if (port_out) *port_out = 0;
    if (!peer_id || !socket_out || !continuity_peer_id_valid(peer_id))
        CONNECT_REASON("invalid-peer-id");

    continuity_peer_discovery peers;
    if (continuity_peer_discover(&peers) != 0)
        CONNECT_REASON("discovery-unavailable");
    const continuity_peer_record *found = NULL;
    for (size_t i = 0; i < peers.count; i++) {
        if (strcmp(peers.peers[i].peer_id, peer_id) == 0) {
            found = &peers.peers[i];
            break;
        }
    }
    if (!found) CONNECT_REASON("peer-unknown");
    if (!found->address[0] || found->port == 0)
        CONNECT_REASON("peer-unaddressable");
    if (address_out && address_cap)
        snprintf(address_out, address_cap, "%s", found->address);
    if (port_out) *port_out = found->port;

    union {
        struct sockaddr_in v4;
        struct sockaddr_in6 v6;
    } address;
    memset(&address, 0, sizeof(address));
    socklen_t address_length = 0;
    int family = AF_UNSPEC;
    if (inet_pton(AF_INET, found->address, &address.v4.sin_addr) == 1) {
        family = AF_INET;
        address.v4.sin_family = AF_INET;
        address.v4.sin_port = htons(found->port);
        address_length = sizeof(address.v4);
    } else if (inet_pton(AF_INET6, found->address, &address.v6.sin6_addr) == 1) {
        family = AF_INET6;
        address.v6.sin6_family = AF_INET6;
        address.v6.sin6_port = htons(found->port);
        address_length = sizeof(address.v6);
    } else {
        CONNECT_REASON("invalid-address");
    }
    int peer = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (peer < 0) CONNECT_REASON("socket-failed");
    if (connect_bounded(peer, (struct sockaddr *)&address, address_length,
                        CONTINUITY_IO_TIMEOUT_MS) != 0) {
        int saved_errno = errno;
        if (reason && reason_cap)
            snprintf(reason, reason_cap, "%s", continuity_native_peer_last_reason());
        close(peer);
        errno = saved_errno;
        return -1;
    }
    (void)set_io_timeouts(peer, CONTINUITY_IO_TIMEOUT_MS);
    *socket_out = peer;
    if (reason && reason_cap) snprintf(reason, reason_cap, "none");
#undef CONNECT_REASON
    return 0;
}

/* Resolve a discovered peer's advertised dial target and send to it, so an
 * operator names a peer instead of a host and a port. The identifier is
 * matched against a discovery pass; a peer that was seen but never resolved
 * has no dial target and is reported rather than guessed at. */
int continuity_native_send_to_peer(const char *peer_id, const char *in_path, const char *mime,
                                   char *address_out, size_t address_cap, uint16_t *port_out,
                                   char *reason, size_t reason_cap) {
/* A resolution-stage refusal is not a syscall failure, so it must not inherit
 * whatever errno the avahi client left behind: the CLI prints errno, and a
 * stale EAGAIN would blame the socket for a peer that was simply unknown. */
#define SEND_REASON(text) do { if (reason && reason_cap) snprintf(reason, reason_cap, "%s", (text)); errno = 0; return -1; } while (0)
    if (address_out && address_cap) address_out[0] = '\0';
    if (port_out) *port_out = 0;
    if (!peer_id || !in_path || !mime) SEND_REASON("invalid-arguments");
    if (!continuity_peer_id_valid(peer_id)) SEND_REASON("invalid-peer-id");

    continuity_peer_discovery peers;
    if (continuity_peer_discover(&peers) != 0) SEND_REASON("discovery-unavailable");
    const continuity_peer_record *found = NULL;
    for (size_t i = 0; i < peers.count; i++) {
        if (strcmp(peers.peers[i].peer_id, peer_id) == 0) {
            found = &peers.peers[i];
            break;
        }
    }
    if (!found) SEND_REASON("peer-unknown");
    if (!found->address[0] || found->port == 0) SEND_REASON("peer-unaddressable");
    /* Report the resolved target before dialling, so a failure is still
     * attributable: the operator sees which address was refused. */
    if (address_out && address_cap) snprintf(address_out, address_cap, "%s", found->address);
    if (port_out) *port_out = found->port;

    /* The declared identity stays this machine's own, so a peer that turns out
     * to be us is still suppressed by the receiver. */
    if (continuity_native_client_send(found->address, found->port, NULL, in_path, mime) != 0) {
        const char *why = continuity_native_peer_last_reason();
        if (reason && reason_cap) snprintf(reason, reason_cap, "%s", why[0] ? why : "send-failed");
        return -1;
    }
#undef SEND_REASON
    return 0;
}

int continuity_native_send_fd_to_peer(const char *peer_id, int input_fd, uint64_t total_bytes,
                                      const char *mime, const char *file_name, const char *sha256_hex,
                                      char *address_out, size_t address_cap, uint16_t *port_out,
                                      char *reason, size_t reason_cap) {
#define SEND_FD_REASON(text) do { if (reason && reason_cap) snprintf(reason, reason_cap, "%s", (text)); errno = 0; return -1; } while (0)
    if (address_out && address_cap) address_out[0] = '\0';
    if (port_out) *port_out = 0;
    if (!peer_id || input_fd < 0 || total_bytes == 0U || !mime) SEND_FD_REASON("invalid-arguments");
    if (!continuity_peer_id_valid(peer_id)) SEND_FD_REASON("invalid-peer-id");

    continuity_peer_discovery peers;
    if (continuity_peer_discover(&peers) != 0) SEND_FD_REASON("discovery-unavailable");
    const continuity_peer_record *found = NULL;
    for (size_t i = 0; i < peers.count; i++) {
        if (strcmp(peers.peers[i].peer_id, peer_id) == 0) {
            found = &peers.peers[i];
            break;
        }
    }
    if (!found) SEND_FD_REASON("peer-unknown");
    if (!found->address[0] || found->port == 0) SEND_FD_REASON("peer-unaddressable");
    if (address_out && address_cap) snprintf(address_out, address_cap, "%s", found->address);
    if (port_out) *port_out = found->port;

    if (continuity_native_client_send_fd(found->address, found->port, NULL, input_fd, total_bytes,
                                         mime, file_name, sha256_hex) != 0) {
        const char *why = continuity_native_peer_last_reason();
        if (reason && reason_cap) snprintf(reason, reason_cap, "%s", why[0] ? why : "send-failed");
        return -1;
    }
#undef SEND_FD_REASON
    return 0;
}


int continuity_print_native_peer_loopback(const continuity_native_peer_loopback_report *report, output_format format) {
    if (!report) return -1;
    if (format == OUTPUT_JSON) {
        printf("{\"schema\":\"synapse.continuity.peer-loopback/v1\",\"handshake\":%s,\"sealed\":%s,\"content\":%s}\n",
               report->handshake_ok ? "true" : "false", report->sealed_ok ? "true" : "false",
               report->content_ok ? "true" : "false");
        return 0;
    }
    printf("peer loopback: handshake=%s sealed=%s content=%s\n",
           report->handshake_ok ? "yes" : "no", report->sealed_ok ? "yes" : "no",
           report->content_ok ? "yes" : "no");
    return 0;
}
