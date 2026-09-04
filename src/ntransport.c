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
