// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"
#include "input_session.h"
#include "input_wire.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static unsigned failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #expr, errno); \
        failures++; \
    } \
} while (0)

static int listener_open(uint16_t *port_out) {
    if (!port_out) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(fd, 1) != 0) {
        close(fd);
        return -1;
    }
    socklen_t length = sizeof(address);
    if (getsockname(fd, (struct sockaddr *)&address, &length) != 0) {
        close(fd);
        return -1;
    }
    *port_out = ntohs(address.sin_port);
    return fd;
}

static int send_all(int fd, const uint8_t *bytes, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t written = write(fd, bytes + offset, length - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return -1;
        offset += (size_t)written;
    }
    return 0;
}

static int recv_all(int fd, uint8_t *bytes, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t received = recv(fd, bytes + offset, length - offset, 0);
        if (received < 0 && errno == EINTR) continue;
        if (received <= 0) return -1;
        offset += (size_t)received;
    }
    return 0;
}

static int run_raw_refusal(const char *document) {
    uint16_t port = 0;
    int listener = listener_open(&port);
    CHECK(listener >= 0 && port != 0);
    if (listener < 0) return -1;

    pid_t child = fork();
    CHECK(child >= 0);
    if (child < 0) {
        close(listener);
        return -1;
    }
    if (child == 0) {
        int peer = accept(listener, NULL, NULL);
        close(listener);
        if (peer < 0) _exit(20);
        char declared[CONTINUITY_PEER_ID_LEN] = {0};
        int rc = continuity_native_input_handshake_server(
            peer, "peer-input-receiver", "peer-input-client", declared,
            sizeof(declared));
        close(peer);
        _exit(rc != 0 && declared[0] == '\0' ? 0 : 21);
    }

    close(listener);
    int peer = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(peer >= 0);
    if (peer < 0) {
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    CHECK(connect(peer, (struct sockaddr *)&address, sizeof(address)) == 0);

    continuity_frame frame = {0};
    frame.type = CONTINUITY_MSG_REQUEST;
    frame.seq = 1U;
    frame.length = (uint32_t)strlen(document);
    frame.payload = (const uint8_t *)document;
    uint8_t encoded[CONTINUITY_FRAME_HEADER + CONTINUITY_FRAME_MAX_PAYLOAD];
    size_t encoded_length = 0;
    CHECK(continuity_frame_encode(&frame, encoded, sizeof(encoded), &encoded_length) == 0);
    CHECK(send_all(peer, encoded, encoded_length) == 0);
    close(peer);

    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return 0;
}

static uint64_t monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec < 0) return 0;
    return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

static int run_stalled_header(void) {
    uint16_t port = 0;
    int listener = listener_open(&port);
    CHECK(listener >= 0 && port != 0);
    if (listener < 0) return -1;
    pid_t child = fork();
    CHECK(child >= 0);
    if (child < 0) {
        close(listener);
        return -1;
    }
    if (child == 0) {
        int accepted = accept(listener, NULL, NULL);
        close(listener);
        if (accepted < 0) _exit(30);
        char declared[CONTINUITY_PEER_ID_LEN] = {0};
        int rc = continuity_native_input_handshake_server(
            accepted, "peer-input-receiver", "peer-input-client", declared,
            sizeof(declared));
        close(accepted);
        _exit(rc != 0 && declared[0] == '\0' ? 0 : 31);
    }

    close(listener);
    int peer = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(peer >= 0);
    if (peer < 0) {
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    CHECK(connect(peer, (struct sockaddr *)&address, sizeof(address)) == 0);
    const uint8_t first_magic_byte = (uint8_t)'S';
    uint64_t before = monotonic_ms();
    CHECK(send_all(peer, &first_magic_byte, sizeof(first_magic_byte)) == 0);

    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    uint64_t after = monotonic_ms();
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(before != 0 && after >= before + 1000U && after < before + 5000U);
    close(peer);
    return 0;
}

static int run_case(const char *client_selected, const char *server_selected,
                    bool expect_client_ok, bool expect_server_ok) {
    uint16_t port = 0;
    int listener = listener_open(&port);
    CHECK(listener >= 0 && port != 0);
    if (listener < 0) return -1;

    pid_t child = fork();
    CHECK(child >= 0);
    if (child < 0) {
        close(listener);
        return -1;
    }
    if (child == 0) {
        int peer = accept(listener, NULL, NULL);
        close(listener);
        if (peer < 0) _exit(10);
        char declared[CONTINUITY_PEER_ID_LEN] = {0};
        int rc = continuity_native_input_handshake_server(
            peer, "peer-input-receiver", server_selected, declared, sizeof(declared));
        close(peer);
        bool ok = rc == 0;
        if (ok != expect_server_ok) _exit(11);
        if (ok && strcmp(declared, "peer-input-client") != 0) _exit(12);
        _exit(0);
    }

    close(listener);
    int peer = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(peer >= 0);
    if (peer < 0) {
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    CHECK(connect(peer, (struct sockaddr *)&address, sizeof(address)) == 0);

    char declared[CONTINUITY_PEER_ID_LEN] = {0};
    int rc = continuity_native_input_handshake_client(
        peer, "peer-input-client", client_selected, declared, sizeof(declared));
    CHECK((rc == 0) == expect_client_ok);
    if (rc == 0) CHECK(strcmp(declared, "peer-input-receiver") == 0);
    else CHECK(declared[0] == '\0');
    close(peer);

    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return 0;
}

static int run_listener_legacy_peer_id(void) {
    uint16_t port = 0;
    int listener = listener_open(&port);
    CHECK(listener >= 0 && port != 0);
    if (listener < 0) return -1;
    pid_t child = fork();
    CHECK(child >= 0);
    if (child < 0) {
        close(listener);
        return -1;
    }
    if (child == 0) {
        int accepted = accept(listener, NULL, NULL);
        close(listener);
        if (accepted < 0) _exit(50);
        char peer_id[CONTINUITY_PEER_ID_LEN] = {0};
        char mime[CONTINUITY_MIME_LEN] = {0};
        int payload_fd = -1;
        uint64_t length = 0;
        int rc = continuity_native_peer_receive(accepted, peer_id, sizeof(peer_id),
                                                mime, sizeof(mime), &payload_fd,
                                                &length);
        const char *reason = continuity_native_peer_last_reason();
        if (payload_fd >= 0) close(payload_fd);
        close(accepted);
        _exit(rc != 0 && strcmp(peer_id, "peer-capability") == 0 && reason &&
              strcmp(reason, "input-not-armed") != 0 ? 0 : 51);
    }

    close(listener);
    int peer = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(peer >= 0);
    if (peer < 0) {
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    CHECK(connect(peer, (struct sockaddr *)&address, sizeof(address)) == 0);

    const char request[] = "{\"peerId\":\"peer-capability\",\"version\":1}";
    continuity_frame request_frame = {
        .type = CONTINUITY_MSG_REQUEST,
        .seq = 1U,
        .length = (uint32_t)(sizeof(request) - 1U),
        .payload = (const uint8_t *)request,
    };
    uint8_t request_wire[CONTINUITY_FRAME_HEADER + sizeof(request)];
    size_t request_wire_len = 0;
    CHECK(continuity_frame_encode(&request_frame, request_wire,
                                  sizeof(request_wire), &request_wire_len) == 0);
    CHECK(send_all(peer, request_wire, request_wire_len) == 0);

    uint8_t reply_wire[CONTINUITY_FRAME_HEADER + CONTINUITY_FRAME_MAX_PAYLOAD] = {0};
    if (recv_all(peer, reply_wire, CONTINUITY_FRAME_HEADER) != 0) {
        CHECK(false);
        close(peer);
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    uint32_t payload_len = (uint32_t)reply_wire[12] |
        ((uint32_t)reply_wire[13] << 8) | ((uint32_t)reply_wire[14] << 16) |
        ((uint32_t)reply_wire[15] << 24);
    if (payload_len == 0 || payload_len > CONTINUITY_FRAME_MAX_PAYLOAD) {
        CHECK(false);
        close(peer);
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    if (recv_all(peer, reply_wire + CONTINUITY_FRAME_HEADER, payload_len) != 0) {
        CHECK(false);
        close(peer);
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    continuity_frame reply = {0};
    CHECK(continuity_frame_decode(reply_wire, CONTINUITY_FRAME_HEADER + payload_len,
                                  &reply) == 0);
    CHECK(reply.type == CONTINUITY_MSG_RESPONSE && reply.seq == 1U);
    close(peer);

    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return 0;
}

typedef struct {
    char declared_peer_id[CONTINUITY_PEER_ID_LEN];
} listener_handshake_context;

static int listener_input_handshake(int peer, const continuity_frame *request,
                                    const char *declared_peer_id, void *userdata) {
    listener_handshake_context *context = userdata;
    if (!context || !declared_peer_id ||
        strcmp(declared_peer_id, "peer-input-client") != 0)
        return -1;
    return continuity_native_input_handshake_server_frame(
        peer, request, "peer-input-receiver", "peer-input-client",
        context->declared_peer_id, sizeof(context->declared_peer_id));
}

static int run_listener_dispatch(void) {
    uint16_t port = 0;
    int listener = listener_open(&port);
    CHECK(listener >= 0 && port != 0);
    if (listener < 0) return -1;
    pid_t child = fork();
    CHECK(child >= 0);
    if (child < 0) {
        close(listener);
        return -1;
    }
    if (child == 0) {
        int accepted = accept(listener, NULL, NULL);
        close(listener);
        if (accepted < 0) _exit(60);
        char peer_id[CONTINUITY_PEER_ID_LEN] = {0};
        char mime[CONTINUITY_MIME_LEN] = {0};
        int payload_fd = -1;
        uint64_t length = 0;
        bool input_handled = false;
        listener_handshake_context context = {0};
        int rc = continuity_native_peer_receive_dispatch(
            accepted, peer_id, sizeof(peer_id), mime, sizeof(mime),
            &payload_fd, &length, listener_input_handshake, &context,
            &input_handled);
        bool valid = rc == 0 && input_handled && payload_fd == -1 &&
                     length == 0 && strcmp(peer_id, "peer-input-client") == 0 &&
                     strcmp(context.declared_peer_id, "peer-input-client") == 0;
        if (payload_fd >= 0) close(payload_fd);
        close(accepted);
        _exit(valid ? 0 : 61);
    }

    close(listener);
    int peer = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(peer >= 0);
    if (peer < 0) {
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    CHECK(connect(peer, (struct sockaddr *)&address, sizeof(address)) == 0);
    char declared[CONTINUITY_PEER_ID_LEN] = {0};
    int rc = continuity_native_input_handshake_client(
        peer, "peer-input-client", "peer-input-receiver", declared,
        sizeof(declared));
    CHECK(rc == 0);
    CHECK(strcmp(declared, "peer-input-receiver") == 0);
    close(peer);

    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return 0;
}

typedef struct {
    bool opened;
    uint8_t session_id[CONTINUITY_INPUT_SESSION_ID_SIZE];
} listener_input_session_context;

static int listener_input_session(int peer, const continuity_frame *request,
                                  const char *declared_peer_id, void *userdata) {
    listener_input_session_context *context = userdata;
    if (!context || !declared_peer_id ||
        strcmp(declared_peer_id, "peer-input-client") != 0)
        return -1;
    char handshake_peer_id[CONTINUITY_PEER_ID_LEN] = {0};
    if (continuity_native_input_handshake_server_frame(
            peer, request, "peer-input-receiver", "peer-input-client",
            handshake_peer_id, sizeof(handshake_peer_id)) != 0 ||
        strcmp(handshake_peer_id, declared_peer_id) != 0)
        return -1;
    uint64_t now = monotonic_ms();
    if (now == 0 || now > UINT64_MAX - 2000U) return -1;
    continuity_input_wire_message open = {0};
    if (continuity_input_wire_receive_until(peer, &open, now + 2000U) != 0 ||
        open.type != CONTINUITY_INPUT_WIRE_OPEN || open.sequence != 1U ||
        open.lease_ms != 5000U)
        return -1;
    continuity_input_wire_message ready = {0};
    ready.type = CONTINUITY_INPUT_WIRE_READY;
    memcpy(ready.session_id, open.session_id, sizeof(ready.session_id));
    ready.sequence = 1U;
    ready.lease_ms = open.lease_ms;
    now = monotonic_ms();
    if (now == 0 || now > UINT64_MAX - 2000U ||
        continuity_input_wire_send_until(peer, &ready, now + 2000U) != 0)
        return -1;
    memcpy(context->session_id, open.session_id, sizeof(context->session_id));
    context->opened = true;
    return 0;
}

static int run_listener_session_dispatch(void) {
    uint16_t port = 0;
    int listener = listener_open(&port);
    CHECK(listener >= 0 && port != 0);
    if (listener < 0) return -1;
    pid_t child = fork();
    CHECK(child >= 0);
    if (child < 0) {
        close(listener);
        return -1;
    }
    if (child == 0) {
        int accepted = accept(listener, NULL, NULL);
        close(listener);
        if (accepted < 0) _exit(70);
        char peer_id[CONTINUITY_PEER_ID_LEN] = {0};
        char mime[CONTINUITY_MIME_LEN] = {0};
        int payload_fd = -1;
        uint64_t length = 0;
        bool input_handled = false;
        listener_input_session_context context = {0};
        int rc = continuity_native_peer_receive_dispatch(
            accepted, peer_id, sizeof(peer_id), mime, sizeof(mime),
            &payload_fd, &length, listener_input_session, &context,
            &input_handled);
        if (rc != 0 || !input_handled || !context.opened || payload_fd != -1 ||
            length != 0 || strcmp(peer_id, "peer-input-client") != 0)
            _exit(71);
        uint64_t now = monotonic_ms();
        if (now == 0 || now > UINT64_MAX - 2000U) _exit(72);
        continuity_input_wire_message input = {0};
        if (continuity_input_wire_receive_until(accepted, &input,
                                                now + 2000U) != 0 ||
            input.type != CONTINUITY_INPUT_WIRE_EVENT || input.sequence != 2U ||
            input.event.type != CONTINUITY_INPUT_EI_KEY ||
            input.event.data.key.code != 30U || !input.event.data.key.pressed ||
            memcmp(input.session_id, context.session_id,
                   sizeof(context.session_id)) != 0)
            _exit(73);
        now = monotonic_ms();
        if (now == 0 || now > UINT64_MAX - 2000U) _exit(74);
        continuity_input_wire_message heartbeat = {0};
        if (continuity_input_wire_receive_until(accepted, &heartbeat,
                                                now + 2000U) != 0 ||
            heartbeat.type != CONTINUITY_INPUT_WIRE_HEARTBEAT ||
            heartbeat.sequence != 3U ||
            memcmp(heartbeat.session_id, context.session_id,
                   sizeof(context.session_id)) != 0)
            _exit(75);
        now = monotonic_ms();
        if (now == 0 || now > UINT64_MAX - 2000U) _exit(76);
        continuity_input_wire_message stop = {0};
        if (continuity_input_wire_receive_until(accepted, &stop,
                                                now + 2000U) != 0 ||
            stop.type != CONTINUITY_INPUT_WIRE_STOP || stop.sequence != 4U ||
            memcmp(stop.session_id, context.session_id,
                   sizeof(context.session_id)) != 0)
            _exit(77);
        close(accepted);
        _exit(0);
    }

    close(listener);
    int peer = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(peer >= 0);
    if (peer < 0) {
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    CHECK(connect(peer, (struct sockaddr *)&address, sizeof(address)) == 0);
    char declared[CONTINUITY_PEER_ID_LEN] = {0};
    CHECK(continuity_native_input_handshake_client(
              peer, "peer-input-client", "peer-input-receiver", declared,
              sizeof(declared)) == 0);
    CHECK(strcmp(declared, "peer-input-receiver") == 0);

    continuity_input_session_result session_result =
        CONTINUITY_INPUT_SESSION_ARGUMENT;
    continuity_input_source *source = continuity_input_source_open(
        peer, "peer-input-receiver", declared, 5000U, true, true,
        &session_result);
    CHECK(source != NULL);
    CHECK(session_result == CONTINUITY_INPUT_SESSION_OK);
    if (source) {
        CHECK(continuity_input_source_wait_ready(source) ==
              CONTINUITY_INPUT_SESSION_OK);
        continuity_input_capture_event captured = {0};
        captured.type = CONTINUITY_INPUT_CAPTURE_INPUT;
        captured.input.type = CONTINUITY_INPUT_EI_KEY;
        captured.input.data.key.code = 30U;
        captured.input.data.key.pressed = true;
        CHECK(continuity_input_source_send_capture(source, &captured) ==
              CONTINUITY_INPUT_SESSION_OK);
        CHECK(continuity_input_source_send_heartbeat(source) ==
              CONTINUITY_INPUT_SESSION_OK);
        captured.type = CONTINUITY_INPUT_CAPTURE_STOPPED;
        CHECK(continuity_input_source_send_capture(source, &captured) ==
              CONTINUITY_INPUT_SESSION_OK);
        continuity_input_source_free(source);
    }
    close(peer);

    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return 0;
}

static int run_listener_refusal(void) {
    uint16_t port = 0;
    int listener = listener_open(&port);
    CHECK(listener >= 0 && port != 0);
    if (listener < 0) return -1;
    pid_t child = fork();
    CHECK(child >= 0);
    if (child < 0) {
        close(listener);
        return -1;
    }
    if (child == 0) {
        int accepted = accept(listener, NULL, NULL);
        close(listener);
        if (accepted < 0) _exit(40);
        char peer_id[CONTINUITY_PEER_ID_LEN] = {0};
        char mime[CONTINUITY_MIME_LEN] = {0};
        int payload_fd = -1;
        uint64_t length = 0;
        int rc = continuity_native_peer_receive(accepted, peer_id, sizeof(peer_id),
                                                mime, sizeof(mime), &payload_fd,
                                                &length);
        const char *reason = continuity_native_peer_last_reason();
        if (payload_fd >= 0) close(payload_fd);
        close(accepted);
        _exit(rc != 0 && payload_fd == -1 && length == 0 && reason &&
              strcmp(reason, "input-not-armed") == 0 ? 0 : 41);
    }

    close(listener);
    int peer = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(peer >= 0);
    if (peer < 0) {
        (void)waitpid(child, NULL, 0);
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    CHECK(connect(peer, (struct sockaddr *)&address, sizeof(address)) == 0);
    char declared[CONTINUITY_PEER_ID_LEN] = {0};
    int rc = continuity_native_input_handshake_client(
        peer, "peer-input-client", "peer-input-receiver", declared,
        sizeof(declared));
    CHECK(rc != 0 && declared[0] == '\0');
    close(peer);

    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return 0;
}

static void test_peer_connect_rejects_invalid_id(void) {
    int peer = 123;
    char reason[64] = {0};
    CHECK(continuity_native_connect_to_peer("invalid", &peer, NULL, 0, NULL,
                                            reason, sizeof(reason)) != 0);
    CHECK(peer == -1);
    CHECK(strcmp(reason, "invalid-peer-id") == 0);
}

int main(void) {
    test_peer_connect_rejects_invalid_id();
    CHECK(run_case("peer-input-receiver", "peer-input-client", true, true) == 0);
    /* A mismatched local selection refuses the exchange; it is not silently
     * replaced with the identity declared by the remote endpoint. */
    CHECK(run_case("peer-other", "peer-input-client", false, true) == 0);
    CHECK(run_case("peer-input-receiver", "peer-other", false, false) == 0);
    CHECK(run_raw_refusal("{\"peerId\":\"peer-input-client\",\"version\":1}") == 0);
    CHECK(run_raw_refusal("{\"peerId\":\"peer-input-client\",\"version\":1,\"capability\":\"input/v2\"}") == 0);
    CHECK(run_raw_refusal("{\"peerId\":\"peer-input-client\",\"peerId\":\"peer-input-client\",\"version\":1,\"capability\":\"input/v1\"}") == 0);
    CHECK(run_raw_refusal("{\"peerId\":\"peer-input-client\",\"version\":1,\"capability\":\"input/v1\",\"extra\":0}") == 0);
    CHECK(run_stalled_header() == 0);
    CHECK(run_listener_refusal() == 0);
    CHECK(run_listener_dispatch() == 0);
    CHECK(run_listener_session_dispatch() == 0);
    CHECK(run_listener_legacy_peer_id() == 0);
    if (failures) {
        fprintf(stderr, "input native handshake tests: %u failure(s)\n", failures);
        return EXIT_FAILURE;
    }
    puts("input native handshake tests: PASS");
    return EXIT_SUCCESS;
}
