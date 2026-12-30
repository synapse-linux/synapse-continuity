// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int fail(const char *message, const char *response) {
    fprintf(stderr, "input receiver owner test: %s%s%s\n", message,
            response ? ": " : "", response ? response : "");
    return 1;
}

static int request(const char *socket_path, const char *command,
                   const char *params, int fd, char *response,
                   size_t response_cap) {
    return continuity_client_message(socket_path, command, params, fd,
                                     response, response_cap);
}

static int bool_field(const char *response, const char *field, bool *value) {
    return continuity_msg_bool((const uint8_t *)response, strlen(response),
                               field, value);
}

int main(int argc, char **argv) {
    if (argc != 2) return fail("socket path argument required", NULL);
    const char *socket_path = argv[1];
    int eis_pair[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, eis_pair) != 0)
        return fail("socketpair failed", NULL);

    char response[4096] = {0};
    const char params[] =
        "{\"selectedPeer\":\"peer-owner-test\",\"leaseMs\":5000,"
        "\"consent\":\"portal-approved\"}";
    if (request(socket_path, "input.receive.arm", params, eis_pair[0],
                response, sizeof(response)) != 0) {
        close(eis_pair[0]);
        close(eis_pair[1]);
        return fail("arm request failed", response);
    }
    bool armed = false, owned = false;
    if (bool_field(response, "armed", &armed) != 0 || !armed ||
        bool_field(response, "owned", &owned) != 0 || !owned) {
        close(eis_pair[0]);
        close(eis_pair[1]);
        return fail("arming process must own the receiver", response);
    }

    pid_t child = fork();
    if (child < 0) {
        (void)request(socket_path, "input.receive.stop", NULL, -1,
                      response, sizeof(response));
        close(eis_pair[0]);
        close(eis_pair[1]);
        return fail("fork failed", NULL);
    }
    if (child == 0) {
        close(eis_pair[0]);
        close(eis_pair[1]);
        char child_response[4096] = {0};
        bool child_armed = false, child_owned = true;
        if (request(socket_path, "input.receive.status", NULL, -1,
                    child_response, sizeof(child_response)) != 0 ||
            bool_field(child_response, "armed", &child_armed) != 0 ||
            !child_armed ||
            bool_field(child_response, "owned", &child_owned) != 0 ||
            child_owned)
            _exit(10);
        memset(child_response, 0, sizeof(child_response));
        if (request(socket_path, "input.receive.stop", NULL, -1,
                    child_response, sizeof(child_response)) != 0)
            _exit(11);
        char error[64];
        if (continuity_msg_string((const uint8_t *)child_response,
                                  strlen(child_response), "error", error,
                                  sizeof(error)) != 0 ||
            strcmp(error, "input-receiver-owner-mismatch") != 0)
            _exit(12);
        _exit(0);
    }

    int child_status = 0;
    if (waitpid(child, &child_status, 0) != child ||
        !WIFEXITED(child_status) || WEXITSTATUS(child_status) != 0) {
        (void)request(socket_path, "input.receive.stop", NULL, -1,
                      response, sizeof(response));
        close(eis_pair[0]);
        close(eis_pair[1]);
        return fail("non-owner status/stop isolation failed", NULL);
    }

    memset(response, 0, sizeof(response));
    if (request(socket_path, "input.receive.status", NULL, -1,
                response, sizeof(response)) != 0 ||
        bool_field(response, "armed", &armed) != 0 || !armed ||
        bool_field(response, "owned", &owned) != 0 || !owned) {
        close(eis_pair[0]);
        close(eis_pair[1]);
        return fail("non-owner stop changed the active receiver", response);
    }

    memset(response, 0, sizeof(response));
    if (request(socket_path, "input.receive.stop", NULL, -1,
                response, sizeof(response)) != 0 ||
        bool_field(response, "armed", &armed) != 0 || armed) {
        close(eis_pair[0]);
        close(eis_pair[1]);
        return fail("owner could not stop its receiver", response);
    }
    close(eis_pair[0]);
    close(eis_pair[1]);
    puts("input receiver owner tests: PASS");
    return 0;
}
