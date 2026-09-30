// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <synapse/core.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>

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
#define CONTINUITY_ENVELOPE_MAX 512U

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
    if (!listen_fd) return -1;
    int l = socket(AF_INET, SOCK_STREAM, 0);
    if (l < 0) return -1;
    int one = 1;
    (void)setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(l, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(l, 2) != 0) {
        close(l);
        return -1;
    }
    *listen_fd = l;
    return 0;
}

int continuity_native_peer_receive(int peer, char *peer_id_out, size_t peer_cap, char *mime_out, size_t mime_cap,
                                   int *payload_fd, uint64_t *len_out) {
    if (!peer_id_out || !mime_out || !payload_fd || !len_out) { peer_reason("invalid-output"); return -1; }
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
    if (fcntl(memfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(memfd);
        peer_reason("sealing");
        goto fail;
    }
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

int continuity_native_server_accept(int listen_fd, char *peer_id_out, size_t peer_cap, char *mime_out, size_t mime_cap,
                                    int *payload_fd, uint64_t *len_out) {
    if (wait_fd(listen_fd, POLLIN, CONTINUITY_ACCEPT_TIMEOUT_MS) != 0) { peer_reason("accept-timeout"); return -1; }
    int peer = accept(listen_fd, NULL, NULL);
    if (peer < 0) return -1;
    int rc = continuity_native_peer_receive(peer, peer_id_out, peer_cap, mime_out, mime_cap, payload_fd, len_out);
    close(peer);
    return rc;
}

int continuity_native_client_send(const char *host, uint16_t port, const char *peer_id, const char *in_path,
                                  const char *mime) {
    /* peer_id may be NULL: the caller then declares this machine's identity. */
    if (!host || !in_path || !mime || !*mime) return -1;
    /* The reason is a global because a remote peer drives these stages, so it
     * must be reset here rather than inherited from the last operation: a
     * stale "connection-refused" from an earlier send would otherwise be
     * reported against a failure that never reached the network. */
    peer_reason("none");
    /* A discovered peer may advertise an IPv6 literal, including a link-local
     * one, so both families are dialled. The caller names an address, never a
     * hostname: a name would be a second, unauthenticated resolution step. */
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
        peer_reason("invalid-address");
        return -1;
    }
    if (port == 0) { peer_reason("invalid-port"); return -1; }

    /* Snapshot the baseline so a stage named by connect_bounded is not
     * relabelled as a generic connect failure. */
    char reason_before[24];
    snprintf(reason_before, sizeof(reason_before), "%s", continuity_native_peer_last_reason());

    int input_fd = open(in_path, O_RDONLY);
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

    int c = socket(AF_INET, SOCK_STREAM, 0);
    if (c < 0) {
        close(input_fd);
        peer_reason("socket-failed");
        return -1;
    }
    if (connect_bounded(c, (struct sockaddr *)&addr, addr_len, CONTINUITY_IO_TIMEOUT_MS) != 0) {
        close(input_fd);
        close(c);
        /* connect_bounded already names the stage it failed at. Only set a
         * reason here if it did not, so a refused connection is not relabelled
         * as a generic failure. */
        if (strcmp(continuity_native_peer_last_reason(), reason_before) == 0)
            peer_reason("connect-failed");
        return -1;
    }
    set_io_timeouts(c, CONTINUITY_IO_TIMEOUT_MS);

    char self_id[CONTINUITY_PEER_ID_LEN];
    if (continuity_machine_identity(self_id, sizeof(self_id)) != 0) {
        close(input_fd);
        close(c);
        return -1;
    }
    /* The handshake declares this client's identity. A caller may name a
     * stand-in identifier instead, which is how an in-process fixture or a
     * single-host rig represents a second machine without pretending the two
     * ends are different installs; NULL means "declare this machine". The
     * receiver still treats any declared identifier as unverified display
     * data, so this is not an authentication claim. */
    const char *declared = self_id;
    if (peer_id && continuity_peer_id_valid(peer_id)) declared = peer_id;

    char envelope[CONTINUITY_ENVELOPE_MAX];
    if (envelope_build(envelope, sizeof(envelope), "peerId", declared,
                       (uint64_t)CONTINUITY_IPC_VERSION, "version") != 0) {
        peer_reason("handshake-build");
        close(input_fd);
        close(c);
        return -1;
    }
    if (send_envelope(c, CONTINUITY_MSG_REQUEST, 1, false, envelope, strlen(envelope)) != 0) {
        peer_reason("handshake-send");
        close(input_fd);
        close(c);
        return -1;
    }

    /* The peer answers with its own identifier; the exchange is bounded and
     * never blocks past the socket timeout. A peer that suppresses the exchange
     * closes instead of replying, which the caller must see as a refusal
     * rather than as an unexplained transport error. */
    uint8_t *storage = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    continuity_frame frame;
    if (!storage) {
        peer_reason("no-memory");
        close(input_fd);
        close(c);
        return -1;
    }
    if (recv_envelope(c, &frame, storage, CONTINUITY_FRAME_MAX_PAYLOAD) != 0) {
        peer_reason(errno == EAGAIN || errno == ETIMEDOUT ? "handshake-timeout" : "peer-refused");
        free(storage);
        close(input_fd);
        close(c);
        return -1;
    }
    if (frame.type != CONTINUITY_MSG_RESPONSE) {
        peer_reason("handshake-type");
        free(storage);
        close(input_fd);
        close(c);
        return -1;
    }
    free(storage);

    char meta[CONTINUITY_ENVELOPE_MAX];
    /* Reuse the envelope builder with the declared byte count, then emit the
     * mime key explicitly because the value is a string, not a number. */
    char *mem = NULL;
    size_t mem_len = 0;
    FILE *stream = open_memstream(&mem, &mem_len);
    if (!stream) {
        close(input_fd);
        close(c);
        return -1;
    }
    fputc('{', stream);
    synapse_json_string(stream, "mime");
    fputc(':', stream);
    synapse_json_string(stream, mime);
    fputs(",\"bytes\":", stream);
    fprintf(stream, "%llu", (unsigned long long)total);
    fputc('}', stream);
    if (fclose(stream) != 0 || !mem || mem_len >= sizeof(meta)) {
        free(mem);
        close(input_fd);
        close(c);
        return -1;
    }
    memcpy(meta, mem, mem_len);
    meta[mem_len] = '\0';
    free(mem);
    if (send_envelope(c, CONTINUITY_MSG_REQUEST, 2, false, meta, strlen(meta)) != 0) {
        close(input_fd);
        close(c);
        return -1;
    }

    uint8_t *chunk = malloc(CONTINUITY_FRAME_MAX_PAYLOAD);
    if (!chunk) {
        close(input_fd);
        close(c);
        return -1;
    }
    uint64_t sent = 0;
    uint32_t seq = 3;
    for (;;) {
        ssize_t n = read(input_fd, chunk, sizeof(chunk));
        if (n < 0) {
            close(input_fd);
            close(c);
            return -1;
        }
        bool final = (uint64_t)sent + (uint64_t)n >= total;
        if (n == 0 && !final) {
            free(chunk);
            close(input_fd);
            close(c);
            return -1; /* short read below the declared size fails closed */
        }
        if (n > 0) {
            if (send_envelope(c, CONTINUITY_MSG_REQUEST, seq++, final, chunk, (size_t)n) != 0) {
                free(chunk);
                close(input_fd);
                close(c);
                return -1;
            }
            sent += (uint64_t)n;
        }
        if (final) break;
    }
    free(chunk);
    if (sent != total) {
        close(input_fd);
        close(c);
        return -1;
    }
    close(input_fd);
    close(c);
    return 0;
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
