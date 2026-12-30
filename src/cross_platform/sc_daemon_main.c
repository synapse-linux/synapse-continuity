// SPDX-License-Identifier: MIT
// Cross-platform C17 Continuity SYC4 Peer Daemon (synapse-continuityd / synapse-continuityd.exe)
// for Windows 10/11, macOS, and Universal Linux. Accepts authenticated Ed25519 + X25519 +
// ChaCha20-Poly1305 peer connections and records verified transfers, handoffs, rings,
// media snapshots, and device reports into the user-private state directory.

#include "sc_crypto.h"
#include "sc_platform.h"
#include "sc_wire.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile sig_atomic_t g_stop = 0;

static void handle_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

int main(int argc, char **argv) {
    const char *bind_ip = "0.0.0.0";
    uint16_t tcp_port = 52419U;
    bool require_trusted = true;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--version") == 0) {
            puts("synapse-continuityd " SC_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            puts("Usage: synapse-continuityd [--bind <ip>] [--tcp-port <port>] [--crypto required|off]");
            return 0;
        }
        if (strcmp(argv[i], "--bind") == 0 && i + 1 < argc) {
            bind_ip = argv[++i];
        } else if ((strcmp(argv[i], "--tcp-port") == 0 || strcmp(argv[i], "--port") == 0) && i + 1 < argc) {
            long p = strtol(argv[++i], NULL, 10);
            if (p >= 0 && p <= 65535) tcp_port = (uint16_t)p;
        } else if (strcmp(argv[i], "--crypto") == 0 && i + 1 < argc) {
            require_trusted = (strcmp(argv[++i], "off") != 0);
        } else if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            ++i; /* Accepted for CLI compatibility with Linux broker launch flags */
        } else if (strcmp(argv[i], "--mdns") == 0 && i + 1 < argc) {
            ++i;
        }
    }

    char state_dir[SC_PATH_MAX];
    if (!sc_default_state_dir(state_dir, sizeof(state_dir)) ||
        !sc_mkdir_private_p(state_dir)) {
        fprintf(stderr, "synapse-continuityd: failed to initialize state directory\n");
        return 1;
    }

    sc_identity local_id;
    if (!sc_load_or_create_identity(state_dir, &local_id)) {
        fprintf(stderr, "synapse-continuityd: failed to load or create Ed25519 identity\n");
        return 1;
    }

    if (!sc_net_init()) {
        sc_secure_zero(&local_id, sizeof(local_id));
        fprintf(stderr, "synapse-continuityd: network initialization failed\n");
        return 1;
    }

    signal(SIGINT, handle_sig);
    signal(SIGTERM, handle_sig);

    uint16_t bound_port = tcp_port;
    sc_socket_t listener = sc_tcp_listen(bind_ip, tcp_port, &bound_port);
    if (listener == SC_INVALID_SOCKET) {
        sc_secure_zero(&local_id, sizeof(local_id));
        sc_net_cleanup();
        fprintf(stderr, "synapse-continuityd: failed to bind %s:%u\n", bind_ip, (unsigned)tcp_port);
        return 1;
    }

    printf("{\"schema\":\"synapse.continuity.daemon-ready/v1\",\"peerId\":\"%s\","
           "\"pubkeyHex\":\"%s\",\"bind\":\"%s\",\"tcpPort\":%u,\"cryptoRequired\":%s}\n",
           local_id.peer_id, local_id.pub_hex, bind_ip, (unsigned)bound_port,
           require_trusted ? "true" : "false");
    fflush(stdout);
    sc_secure_zero(&local_id, sizeof(local_id));

    while (!g_stop) {
        char remote_ip[48] = {0};
        sc_socket_t client = sc_tcp_accept(listener, remote_ip, sizeof(remote_ip), 500);
        if (client == SC_INVALID_SOCKET) continue;

        char summary[512] = {0}, reason[64] = {0};
        if (sc_syc4_handle_incoming(state_dir, client, remote_ip, require_trusted,
                                    summary, sizeof(summary), reason, sizeof(reason))) {
            puts(summary);
            fflush(stdout);
        } else {
            fprintf(stderr, "synapse-continuityd: rejected peer source=%s reason=%s\n",
                    remote_ip[0] ? remote_ip : "unknown", reason[0] ? reason : "failed");
        }
        sc_socket_close(client);
    }

    sc_socket_close(listener);
    sc_net_cleanup();
    return 0;
}
