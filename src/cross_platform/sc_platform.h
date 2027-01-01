// SPDX-License-Identifier: MIT
// Cross-platform OS abstraction for Synapse Continuity (Windows 10/11, macOS, Universal Linux).
#ifndef SYNAPSE_CONTINUITY_SC_PLATFORM_H
#define SYNAPSE_CONTINUITY_SC_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SC_PATH_MAX 2048U
#define SC_CLIPBOARD_MAX_BYTES (16U * 1024U * 1024U)
#define SC_TRANSFER_MAX_BYTES  (64U * 1024U * 1024U)

#if defined(_WIN32)
typedef uintptr_t sc_socket_t;
#define SC_INVALID_SOCKET ((sc_socket_t)(~(uintptr_t)0))
#else
typedef int sc_socket_t;
#define SC_INVALID_SOCKET (-1)
#endif

typedef struct {
    char hostname[64];
    char os[96];
    char os_version[64];
    char kernel[64];
    char arch[32];
    char battery_status[24];
    int battery_percent;  /* -1 when absent (desktop) */
    int ac_online;        /* -1 unknown, 0 battery, 1 mains */
    uint64_t uptime_seconds;
    uint64_t mem_total_kb;
    uint64_t mem_available_kb;
} sc_device_info;

typedef struct {
    const char *id;
    bool installed;
    bool ready;
    const char *state;
    const char *reason;
} sc_provider_info;

typedef struct {
    char peer_id[48];
    char display[128];
    char address[48];
    uint16_t port;
} sc_mdns_peer;

/* Lifecycle & sockets */
bool sc_net_init(void);
void sc_net_cleanup(void);
void sc_socket_close(sc_socket_t s);
void sc_socket_set_timeout_ms(sc_socket_t s, int timeout_ms);
int sc_socket_send_exact(sc_socket_t s, const void *buf, size_t len);
int sc_socket_recv_exact(sc_socket_t s, void *buf, size_t len);
sc_socket_t sc_tcp_connect(const char *host, uint16_t port, int timeout_ms);
sc_socket_t sc_tcp_listen(const char *bind_ip, uint16_t port, uint16_t *bound_port_out);
sc_socket_t sc_tcp_accept(sc_socket_t listener, char *remote_ip_out, size_t ip_cap, int timeout_ms);

/* Paths, files & atomic user-private persistence */
uint64_t sc_now_epoch(void);
uint32_t sc_process_id(void);
bool sc_default_state_dir(char *out, size_t cap);
bool sc_mkdir_private_p(const char *dir);
bool sc_write_file_atomic_private(const char *path, const void *data, size_t len);
uint8_t *sc_read_file_bounded(const char *path, size_t max_bytes, size_t *len_out);
bool sc_remove_file(const char *path);
bool sc_sanitize_basename(const char *path, char *out, size_t cap);

/* Machine identity & OS telemetry */
bool sc_peer_id_valid(const char *id);
bool sc_machine_peer_id(const char *state_dir, char *out, size_t cap);
void sc_probe_device(sc_device_info *out);
size_t sc_probe_providers(sc_provider_info out[4]);

/* Native Clipboard (Win32 / macOS pbcopy-pbpaste / Linux Wayland-X11) */
bool sc_clipboard_probe(char *protocol_out, size_t proto_cap, char *reason_out, size_t reason_cap);
bool sc_clipboard_write(const char *mime, const uint8_t *data, size_t len,
                        char *protocol_out, size_t proto_cap,
                        char *reason_out, size_t reason_cap);
bool sc_clipboard_read(uint8_t **data_out, size_t *len_out,
                       char *mime_out, size_t mime_cap,
                       char *protocol_out, size_t proto_cap,
                       char *reason_out, size_t reason_cap);

/* Handoff URI opener (strictly allowlisted https://, http://, synapse://) */
bool sc_uri_safe_allowlisted(const char *uri);
bool sc_open_allowlisted_uri(const char *uri);

/* Attention Ring & Session Notification */
bool sc_trigger_attention_ring(const char *peer_id, const char *note);
bool sc_trigger_notification(const char *title, const char *body);

/* Cross-OS Deskflow input-sharing helper */
bool sc_find_deskflow_binary(char *out, size_t cap);

/* M09-WIN-05: Cross-platform system media session probe & transport control */
#define SC_MAX_MEDIA_PLAYERS 8U

typedef struct {
    char id[64];
    char identity[64];
    char title[128];
    char playback_status[24];
    bool can_control;
} sc_media_player;

size_t sc_probe_media_players(sc_media_player *out, size_t max_out);
bool sc_media_transport_command(const char *player_id, const char *action,
                                char *reason_out, size_t reason_cap);

/* Optional mDNS discovery/advertisement (macOS Bonjour dns_sd.h / Windows dnssd.dll) */
size_t sc_mdns_browse_peers(uint32_t window_ms, sc_mdns_peer *out, size_t max_peers, bool *available_out);

#ifdef __cplusplus
}
#endif

#endif /* SYNAPSE_CONTINUITY_SC_PLATFORM_H */
