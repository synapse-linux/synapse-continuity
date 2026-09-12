// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>

#ifdef __linux__
#include <linux/memfd.h>
#include <sys/syscall.h>
#endif

int continuity_native_transport_loopback(continuity_native_transport_loopback_report *report) {
    if (!report) return -1;
    memset(report, 0, sizeof(*report));

    /* deterministic in-process transport: socketpair = two native endpoints */
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return -1;

    const char payload[] = "synapse-native-payload-42";
    const size_t payload_len = sizeof(payload) - 1;

    /* sender: frame the payload bytes */
    uint8_t frame_buf[64];
    size_t frame_len = 0;
    continuity_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.type = CONTINUITY_MSG_REQUEST;
    frame.flags = 0;
    frame.seq = 7;
    frame.length = (uint32_t)payload_len;
    frame.payload = (const uint8_t *)payload;
    if (continuity_frame_encode(&frame, frame_buf, sizeof(frame_buf), &frame_len) != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (write(fds[0], frame_buf, frame_len) != (ssize_t)frame_len) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    report->framed_ok = true;

    /* receiver: read the frame, decode, seal the payload into a memfd */
    uint8_t recv_buf[64];
    ssize_t r = read(fds[1], recv_buf, sizeof(recv_buf));
    if (r < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    continuity_frame in;
    memset(&in, 0, sizeof(in));
    if (continuity_frame_decode(recv_buf, (size_t)r, &in) != 0 || in.length != payload_len) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }

    int memfd = (int)syscall(SYS_memfd_create, "synapse-native", MFD_ALLOW_SEALING);
    if (memfd < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (write(memfd, in.payload, in.length) != (ssize_t)in.length ||
        fcntl(memfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(memfd);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    report->sealed_ok = true;

    /* verify content round-trips */
    char check[64];
    if (lseek(memfd, 0, SEEK_SET) < 0) {
        close(memfd);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    ssize_t n = read(memfd, check, sizeof(check));
    bool content_ok = (n == (ssize_t)payload_len) && (memcmp(check, payload, (size_t)payload_len) == 0);
    close(memfd);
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

    /* real TCP transport on localhost: bind listener, connect, accept, exchange */
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) return -1;
    int one = 1;
    (void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001u); /* 127.0.0.1 */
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

    /* sender (client): frame the payload bytes */
    uint8_t frame_buf[64];
    size_t frame_len = 0;
    continuity_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.type = CONTINUITY_MSG_REQUEST;
    frame.flags = 0;
    frame.seq = 9;
    frame.length = (uint32_t)payload_len;
    frame.payload = (const uint8_t *)payload;
    if (continuity_frame_encode(&frame, frame_buf, sizeof(frame_buf), &frame_len) != 0) {
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    if (write(client, frame_buf, frame_len) != (ssize_t)frame_len) {
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    report->framed_ok = true;

    /* receiver (peer): read, decode, seal into memfd, verify */
    uint8_t recv_buf[64];
    ssize_t r = read(peer, recv_buf, sizeof(recv_buf));
    if (r < 0) {
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    continuity_frame in;
    memset(&in, 0, sizeof(in));
    if (continuity_frame_decode(recv_buf, (size_t)r, &in) != 0 || in.length != payload_len) {
        close(peer);
        close(client);
        close(listener);
        return -1;
    }

    int memfd = (int)syscall(SYS_memfd_create, "synapse-native-tcp", MFD_ALLOW_SEALING);
    if (memfd < 0) {
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    if (write(memfd, in.payload, in.length) != (ssize_t)in.length ||
        fcntl(memfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(memfd);
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    report->sealed_ok = true;

    char check[64];
    if (lseek(memfd, 0, SEEK_SET) < 0) {
        close(memfd);
        close(peer);
        close(client);
        close(listener);
        return -1;
    }
    ssize_t n = read(memfd, check, sizeof(check));
    bool content_ok = (n == (ssize_t)payload_len) && (memcmp(check, payload, (size_t)payload_len) == 0);
    close(memfd);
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

#define CONTINUITY_IO_TIMEOUT_MS 5000
#define CONTINUITY_ACCEPT_TIMEOUT_MS 10000
#define CONTINUITY_MAX_PAYLOAD (1024u * 1024u)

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

static int connect_bounded(int fd, const struct sockaddr *addr, socklen_t alen, int timeout_ms) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) return -1;
    int rc = connect(fd, addr, alen);
    if (rc == 0) {
        (void)fcntl(fd, F_SETFL, flags);
        return 0;
    }
    if (errno != EINPROGRESS) {
        (void)fcntl(fd, F_SETFL, flags);
        return -1;
    }
    if (wait_fd(fd, POLLOUT, timeout_ms) != 0) {
        (void)fcntl(fd, F_SETFL, flags);
        return -1;
    }
    int err = 0;
    socklen_t elen = sizeof(err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0) {
        (void)fcntl(fd, F_SETFL, flags);
        return -1;
    }
    (void)fcntl(fd, F_SETFL, flags);
    return err == 0 ? 0 : -1;
}

static int send_frame(int fd, uint8_t type, uint32_t seq, const void *payload, size_t len) {
    uint8_t buf[CONTINUITY_FRAME_HEADER + 256];
    continuity_frame f;
    memset(&f, 0, sizeof(f));
    f.type = type;
    f.flags = 0;
    f.seq = seq;
    f.length = (uint32_t)len;
    f.payload = (const uint8_t *)payload;
    size_t out = 0;
    if (continuity_frame_encode(&f, buf, sizeof(buf), &out) != 0) return -1;
    if (write(fd, buf, out) != (ssize_t)out) return -1;
    return 0;
}

static int recv_frame(int fd, continuity_frame *f, uint8_t *buf, size_t cap) {
    uint8_t hdr[CONTINUITY_FRAME_HEADER];
    ssize_t r = read(fd, hdr, sizeof(hdr));
    if (r != (ssize_t)sizeof(hdr)) return -1;
    if (memcmp(hdr, CONTINUITY_IPC_MAGIC, 4) != 0) return -1;
    if (hdr[4] != CONTINUITY_IPC_VERSION) return -1;
    uint32_t length = (uint32_t)hdr[12] | ((uint32_t)hdr[13] << 8) | ((uint32_t)hdr[14] << 16) | ((uint32_t)hdr[15] << 24);
    if (length > cap) return -1;
    size_t got = 0;
    while (got < length) {
        ssize_t n = read(fd, buf + got, length - got);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    f->type = hdr[5];
    f->flags = (uint16_t)(hdr[6] | ((uint16_t)hdr[7] << 8));
    f->seq = (uint32_t)hdr[8] | ((uint32_t)hdr[9] << 8) | ((uint32_t)hdr[10] << 16) | ((uint32_t)hdr[11] << 24);
    f->length = length;
    f->payload = buf;
    return 0;
}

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

int continuity_native_client_send(const char *host, uint16_t port, const char *peer_id, const char *in_path) {
    if (!host || !peer_id || !in_path) return -1;
    int c = socket(AF_INET, SOCK_STREAM, 0);
    if (c < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr(host);
    addr.sin_port = htons(port);
    if (connect_bounded(c, (struct sockaddr *)&addr, sizeof(addr), CONTINUITY_IO_TIMEOUT_MS) != 0) {
        close(c);
        return -1;
    }
    set_io_timeouts(c, CONTINUITY_IO_TIMEOUT_MS);
    if (send_frame(c, CONTINUITY_MSG_REQUEST, 1, peer_id, strlen(peer_id)) != 0) {
        close(c);
        return -1;
    }
    int ifd = open(in_path, O_RDONLY);
    if (ifd < 0) {
        close(c);
        return -1;
    }
    uint8_t chunk[4096];
    ssize_t n;
    while ((n = read(ifd, chunk, sizeof(chunk))) > 0) {
        if (send_frame(c, CONTINUITY_MSG_REQUEST, 2, chunk, (size_t)n) != 0) {
            close(ifd);
            close(c);
            return -1;
        }
    }
    close(ifd);
    close(c);
    return 0;
}

int continuity_native_peer_receive(int peer, char *peer_id_out, size_t peer_cap, int *payload_fd, uint64_t *len_out) {
    if (!peer_id_out || !payload_fd || !len_out) return -1;
    *payload_fd = -1;
    *len_out = 0;
    peer_id_out[0] = '\0';
    set_io_timeouts(peer, CONTINUITY_IO_TIMEOUT_MS);

    /* handshake: read the client's opaque peer id */
    continuity_frame f;
    memset(&f, 0, sizeof(f));
    uint8_t buf[256];
    if (recv_frame(peer, &f, buf, sizeof(buf)) != 0) return -1;
    if (f.type != CONTINUITY_MSG_REQUEST || f.length == 0) return -1;
    snprintf(peer_id_out, peer_cap, "%.*s", (int)f.length, (const char *)f.payload);

    /* respond with our opaque peer id */
    const char self[] = "peer-self";
    if (send_frame(peer, CONTINUITY_MSG_RESPONSE, f.seq, self, sizeof(self) - 1) != 0) return -1;

    /* receive payload frames until EOF or cap */
    uint8_t payload[CONTINUITY_MAX_PAYLOAD];
    size_t total = 0;
    for (;;) {
        memset(&f, 0, sizeof(f));
        if (recv_frame(peer, &f, buf, sizeof(buf)) != 0) break;
        if (f.length == 0 || total + f.length > sizeof(payload)) break;
        memcpy(payload + total, f.payload, f.length);
        total += f.length;
    }
    if (total == 0) return -1;
    int memfd = (int)syscall(SYS_memfd_create, "synapse-peer", MFD_ALLOW_SEALING);
    if (memfd < 0) return -1;
    if (write(memfd, payload, total) != (ssize_t)total ||
        fcntl(memfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK) != 0) {
        close(memfd);
        return -1;
    }
    *payload_fd = memfd;
    *len_out = total;
    return 0;
}

int continuity_native_server_accept(int listen_fd, char *peer_id_out, size_t peer_cap,
                                    int *payload_fd, uint64_t *len_out) {
    if (wait_fd(listen_fd, POLLIN, CONTINUITY_ACCEPT_TIMEOUT_MS) != 0) return -1;
    int peer = accept(listen_fd, NULL, NULL);
    if (peer < 0) return -1;
    set_io_timeouts(peer, CONTINUITY_IO_TIMEOUT_MS);
    int rc = continuity_native_peer_receive(peer, peer_id_out, peer_cap, payload_fd, len_out);
    close(peer);
    return rc;
}

int continuity_native_client_connect(const char *host, uint16_t port, const char *peer_id,
                                     int *payload_fd, uint64_t *len_out) {
    if (!host || !peer_id || !payload_fd || !len_out) return -1;
    *payload_fd = -1;
    *len_out = 0;

    int c = socket(AF_INET, SOCK_STREAM, 0);
    if (c < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr(host);
    addr.sin_port = htons(port);
    if (connect_bounded(c, (struct sockaddr *)&addr, sizeof(addr), CONTINUITY_IO_TIMEOUT_MS) != 0) {
        close(c);
        return -1;
    }
    set_io_timeouts(c, CONTINUITY_IO_TIMEOUT_MS);

    /* handshake: send our opaque peer id, then the payload frame (no blocking recv) */
    if (send_frame(c, CONTINUITY_MSG_REQUEST, 1, peer_id, strlen(peer_id)) != 0) {
        close(c);
        return -1;
    }
    const char payload[] = "synapse-peer-payload-42";
    if (send_frame(c, CONTINUITY_MSG_REQUEST, 2, payload, sizeof(payload) - 1) != 0) {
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
    int client_fd = -1;
    uint64_t clen = 0;
    /* client connect (in-process); the accept is served by the listener */
    if (continuity_native_client_connect("127.0.0.1", port, "peer-client", &client_fd, &clen) != 0) {
        close(listen_fd);
        return -1;
    }
    if (continuity_native_server_accept(listen_fd, peer_id, sizeof(peer_id), &payload_fd, &len) != 0) {
        close(listen_fd);
        return -1;
    }
    (void)client_fd;
    (void)clen;
    report->handshake_ok = true;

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
