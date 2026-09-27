// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_CONTINUITY_INTERNAL_H
#define SYNAPSE_CONTINUITY_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifndef SYNAPSE_PATH_MAX
#define SYNAPSE_PATH_MAX 4096
#endif

#ifndef SYNAPSE_CONTINUITY_VERSION
#define SYNAPSE_CONTINUITY_VERSION "0.1.0-alpha.1"
#endif

#define CONTINUITY_PROVIDER_COUNT 4U
#define CONTINUITY_CAPABILITY_COUNT 8U

typedef enum {
    OUTPUT_TEXT = 0,
    OUTPUT_JSON = 1
} output_format;

typedef struct {
    const char *id;
    bool inventory_supported;
    bool installed;
    bool ready;
    const char *state;
    const char *reason;
} provider_status;

typedef struct {
    provider_status providers[CONTINUITY_PROVIDER_COUNT];
    size_t provider_count;
} continuity_inventory;

typedef struct {
    const char *id;
    const char *state;
} continuity_capability;

extern const continuity_capability continuity_capabilities[CONTINUITY_CAPABILITY_COUNT];

#define CONTINUITY_STATE_MAX_PEERS 16U
#define CONTINUITY_STATE_MAX_LEASES 32U
#define CONTINUITY_STATE_MAX_PLANS 16U
#define CONTINUITY_STATE_MAX_ROUTES 32U
#define CONTINUITY_STATE_MAX_TRANSFERS 16U
#define CONTINUITY_STATE_MAX_MESSAGES 8U
#define CONTINUITY_TRANSFER_MIME_LEN 64U
/* A message is a small text or URL item addressed to the user, not a file.
 * The wire payload is a JSON document under this declared MIME, so the
 * receiver tells an inbox item from a clipboard write or a binary capture
 * without guessing from the content. Bodies beyond this bound are a file
 * transfer, which is the capability that already handles large payloads. */
#define CONTINUITY_MESSAGE_MIME "application/x-synapse-message+v1"
#define CONTINUITY_MESSAGE_KIND_LEN 8U
#define CONTINUITY_MESSAGE_TITLE_LEN 128U
#define CONTINUITY_MESSAGE_BODY_MAX 4096U
/* A received message document is read from the payload file before it becomes
 * a record. The cap is the body bound plus the fixed envelope, so a hostile
 * peer cannot make the broker read an unbounded file into memory. */
#define CONTINUITY_MESSAGE_DOC_MAX (CONTINUITY_MESSAGE_BODY_MAX + 512U)
#define CONTINUITY_PEER_ID_LEN 48U
#define CONTINUITY_FINGERPRINT_LEN 72U
#define CONTINUITY_DISPLAY_LEN 128U
#define CONTINUITY_CAPABILITY_LEN 48U
#define CONTINUITY_DIRECTION_LEN 8U
#define CONTINUITY_ADAPTER_LEN 32U
/* A textual IP literal fits inside a conservative fixed buffer; the family is
 * inferred from the value, never from a hostname. */
#define CONTINUITY_ADDR_LEN 48U

/* State model */
typedef struct {
    char peer_id[CONTINUITY_PEER_ID_LEN];
    char fingerprint[CONTINUITY_FINGERPRINT_LEN];
    char display[CONTINUITY_DISPLAY_LEN];
} continuity_peer;

typedef struct {
    char peer_id[CONTINUITY_PEER_ID_LEN];
    char capability[CONTINUITY_CAPABILITY_LEN];
    char direction[CONTINUITY_DIRECTION_LEN];
    char adapter[CONTINUITY_ADAPTER_LEN];
    bool origin_proven;
    uint64_t revision;
} continuity_lease;

typedef struct {
    char peer_id[CONTINUITY_PEER_ID_LEN];
    char capability[CONTINUITY_CAPABILITY_LEN];
    char direction[CONTINUITY_DIRECTION_LEN];
    char adapter[CONTINUITY_ADAPTER_LEN];
} continuity_route;

typedef struct {
    char id[32];
    char peer[CONTINUITY_PEER_ID_LEN];
    char capability[CONTINUITY_CAPABILITY_LEN];
    char adapter[CONTINUITY_ADAPTER_LEN];
    char direction[CONTINUITY_DIRECTION_LEN];
    bool origin_proven;
    uint64_t revision;
    bool applied;
    uint64_t expires_at;
} continuity_plan;

typedef struct {
    bool applied;
    bool conflict_denied;
    bool stale_denied;
    bool rollback_ok;
    uint64_t leases_after;
} continuity_route_report;

typedef struct {
    char id[32];
    char peer[CONTINUITY_PEER_ID_LEN];
    char mime[CONTINUITY_TRANSFER_MIME_LEN];
    uint64_t bytes;
    char path[SYNAPSE_PATH_MAX];
    /* A remote origin is never presented as verified. The peer transport
     * records origin_proven false with trust "unattested"; only an
     * authenticated transport may change either value. */
    bool origin_proven;
    char trust[16];
} continuity_transfer;

/* A received message: an inbox item addressed to the user. Unlike a transfer
 * it is not consumed by being shown, because reading a message does not remove
 * it; it survives until dismissed, like a notification. The body is data, not
 * a command: nothing in this record is executed, opened or written into a
 * clipboard merely because a new message arrived. */
typedef struct {
    char id[32];
    char peer[CONTINUITY_PEER_ID_LEN];
    char kind[CONTINUITY_MESSAGE_KIND_LEN];
    char title[CONTINUITY_MESSAGE_TITLE_LEN];
    char body[CONTINUITY_MESSAGE_BODY_MAX + 1];
    uint64_t bytes;
    bool origin_proven;
    char trust[16];
} continuity_message;

typedef struct {
    uint64_t revision;
    bool mutation_enabled;
    continuity_peer peers[CONTINUITY_STATE_MAX_PEERS];
    size_t peer_count;
    continuity_lease leases[CONTINUITY_STATE_MAX_LEASES];
    size_t lease_count;
    continuity_plan plans[CONTINUITY_STATE_MAX_PLANS];
    size_t plan_count;
    continuity_route routes[CONTINUITY_STATE_MAX_ROUTES];
    size_t route_count;
    continuity_transfer transfers[CONTINUITY_STATE_MAX_TRANSFERS];
    size_t transfer_count;
    continuity_message messages[CONTINUITY_STATE_MAX_MESSAGES];
    size_t message_count;
} continuity_state;

/* IPC framing */
#define CONTINUITY_IPC_MAGIC "SC1\0"
#define CONTINUITY_IPC_VERSION 1U
#define CONTINUITY_IPC_MAX_LENGTH (16U * 1024U * 1024U)
#define CONTINUITY_FRAME_HEADER 16U
/* Payload chunk carried by a native transfer frame. Must stay below the
 * CONTINUITY_IPC_MAX_LENGTH transport cap and above the metadata envelope. */
#define CONTINUITY_FRAME_MAX_PAYLOAD (64U * 1024U)
#define CONTINUITY_NATIVE_MAX_TRANSFER (8U * 1024U * 1024U)
#define CONTINUITY_MIME_LEN 64U

typedef enum {
    CONTINUITY_MSG_REQUEST = 1,
    CONTINUITY_MSG_RESPONSE = 2,
    CONTINUITY_MSG_EVENT = 3
} continuity_msg_type;

typedef struct {
    uint8_t type;
    uint16_t flags; /* bit0 = has_fd, bit1 = final */
    uint32_t seq;
    uint32_t length;
    const uint8_t *payload;
} continuity_frame;

/* Loopback adapter */
#define CONTINUITY_LOOPBACK_MIME_LEN 16U
#define CONTINUITY_LOOPBACK_BYTE_LIMIT (256U * 1024U)

typedef struct {
    char peer_id[CONTINUITY_PEER_ID_LEN];
    char mime_class[CONTINUITY_LOOPBACK_MIME_LEN];
    uint64_t byte_count;
    uint64_t mono_us;
    uint8_t hop_budget;
    uint64_t hmac[2];
    bool explicit_user;
    bool denied;
    const char *deny_reason;
} continuity_event;

typedef struct {
    uint64_t accepted;
    uint64_t suppressed;
    uint64_t denied;
    uint64_t pulls;
    bool paused;
    char peer_id[CONTINUITY_PEER_ID_LEN];
    char fingerprint[CONTINUITY_FINGERPRINT_LEN];
    char capability[CONTINUITY_CAPABILITY_LEN];
    char adapter[CONTINUITY_ADAPTER_LEN];
} continuity_loopback_report;

typedef struct {
    bool ready;
    /* retained is true only when a peer actually requested the payload during
     * the offering window. Without retention the compositor forgets the
     * selection as soon as this client leaves, so it is not a success. */
    bool retained;
    char protocol[32];
    char reason[32];
} continuity_clipboard_status;

/* Peer identity */
int continuity_machine_identity(char *out, size_t cap);

/* Shared validators for untrusted peer identifiers and declared MIME types. */
bool continuity_peer_id_valid(const char *id);
bool continuity_mime_valid(const char *mime);

typedef struct {
    bool sealed_ok;
    bool copy_ok;
    bool content_ok;
} continuity_clipboard_loopback_report;

int continuity_clipboard_probe(continuity_clipboard_status *out);
int continuity_clipboard_write(const char *mime, int payload_fd, uint64_t payload_len,
                               continuity_clipboard_status *out);
int continuity_clipboard_read(const char *mime, int *payload_fd, uint64_t *len_out, char *mime_out,
                              size_t mime_cap, continuity_clipboard_status *out);
int continuity_clipboard_load_file(const char *path, int *fd_out, uint64_t *len_out);
int continuity_clipboard_copy(int src, uint64_t len, int dst);
int continuity_clipboard_loopback(continuity_clipboard_loopback_report *report);
int continuity_print_clipboard_loopback(const continuity_clipboard_loopback_report *report, output_format format);

typedef struct {
    char peer_id[CONTINUITY_PEER_ID_LEN];
    /* The resolved mDNS host name: reachability data, not identity. */
    char transport[64];
    /* The service instance name: the label an operator recognises. */
    char display[CONTINUITY_DISPLAY_LEN];
    char adapter[CONTINUITY_ADAPTER_LEN];
    /* The advertised dial target. A peer with no address or port was seen but
     * cannot be called, which the CLI reports instead of dialling a guess. */
    char address[CONTINUITY_ADDR_LEN];
    uint16_t port;
    bool reachable;
} continuity_peer_record;

typedef struct {
    continuity_peer_record peers[16];
    size_t count;
    bool enabled;
    char reason[32];
} continuity_peer_discovery;

typedef struct {
    bool committed;
    uint16_t port;
    char reason[32];
} continuity_native_advertise_report;

typedef struct {
    void *sp;
    void *client;
    void *group;
    /* Heap callback context. The entry-group callback keeps a pointer to it for
     * the whole lifetime of the advertisement, so it must outlive the function
     * that started it. */
    void *ctx;
    bool committed;
} continuity_native_advertise_handle;

/* Stable, transport-independent Synapse peer identity carried in the mDNS TXT
 * record. The hostname is display-only and never establishes identity. */
#define CONTINUITY_TXT_ID "id="
#define CONTINUITY_TXT_VERSION "version="

typedef struct {
    bool framed_ok;
    bool sealed_ok;
    bool content_ok;
} continuity_native_transport_loopback_report;

typedef struct {
    bool handshake_ok;
    bool sealed_ok;
    bool content_ok;
} continuity_native_peer_loopback_report;

void continuity_inventory_probe(continuity_inventory *inventory);
int continuity_parse_format(int argc, char **argv, int start, output_format *format);
int continuity_print_status(const continuity_inventory *inventory, output_format format);
int continuity_print_providers(const continuity_inventory *inventory, output_format format);
int continuity_print_capabilities(output_format format);
int continuity_peer_discover(continuity_peer_discovery *out);
int continuity_native_peer_discover(continuity_peer_discovery *out);
int continuity_native_advertise(continuity_native_advertise_report *out);
int continuity_native_advertise_port(continuity_native_advertise_report *out, uint16_t port);
int continuity_native_advertise_window(continuity_native_advertise_report *out, uint16_t port, int seconds);
int continuity_native_advertise_start(continuity_native_advertise_handle *h, uint16_t port);

/* Which advertisement stage failed last, for explicit broker diagnostics. */
const char *continuity_native_advertise_last_reason(void);
int continuity_native_advertise_iterate(continuity_native_advertise_handle *h);
void continuity_native_advertise_stop(continuity_native_advertise_handle *h);
int continuity_print_native_advertise(const continuity_native_advertise_report *out, output_format format);
int continuity_native_transport_loopback(continuity_native_transport_loopback_report *report);
int continuity_print_native_transport_loopback(const continuity_native_transport_loopback_report *report, output_format format);
int continuity_native_transport_tcp_loopback(continuity_native_transport_loopback_report *report);
int continuity_print_native_transport_tcp_loopback(const continuity_native_transport_loopback_report *report, output_format format);
int continuity_native_server_start(int *listen_fd, uint16_t *port);
int continuity_native_server_start_lan(int *listen_fd, uint16_t *port);
int continuity_native_server_start_lan_port(int *listen_fd, uint16_t port);
int continuity_native_server_start_loopback_port(int *listen_fd, uint16_t port);
int continuity_native_server_accept(int listen_fd, char *peer_id_out, size_t peer_cap, char *mime_out, size_t mime_cap, int *payload_fd, uint64_t *len_out);

/* Which stage of the peer exchange failed, for explicit diagnostics. */
const char *continuity_native_peer_last_reason(void);
int continuity_native_peer_receive(int peer, char *peer_id_out, size_t peer_cap, char *mime_out, size_t mime_cap, int *payload_fd, uint64_t *len_out);
int continuity_native_client_connect(const char *host, uint16_t port, const char *peer_id, int *payload_fd, uint64_t *len_out);
int continuity_native_client_send(const char *host, uint16_t port, const char *peer_id, const char *in_path, const char *mime);
/* Resolve a discovered peer's advertised dial target and send to it, so a
 * caller names a peer instead of a host and a port. The resolved target is
 * reported back even when the dial fails, so a refusal stays attributable. */
int continuity_native_send_to_peer(const char *peer_id, const char *in_path, const char *mime,
                                   char *address_out, size_t address_cap, uint16_t *port_out,
                                   char *reason, size_t reason_cap);
int continuity_native_peer_loopback(continuity_native_peer_loopback_report *report);
int continuity_print_native_peer_loopback(const continuity_native_peer_loopback_report *report, output_format format);
int continuity_print_peers_discovery(const continuity_peer_discovery *out, output_format format);
int continuity_print_routes(output_format format);

/* Runtime overrides for test rigs: SYNAPSE_CONTINUITY_STATE_DIR isolates the
 * canonical state document, SYNAPSE_CONTINUITY_SOCKET isolates the daemon
 * socket. Both must be absolute paths; they never fall back to a implicit
 * default when the override is malformed. */
#define SYNAPSE_STATE_DIR_ENV "SYNAPSE_CONTINUITY_STATE_DIR"
#define SYNAPSE_SOCKET_ENV "SYNAPSE_CONTINUITY_SOCKET"
int continuity_state_path(char *buf, size_t cap);
int continuity_pending_path(char *buf, size_t cap, const char *token);
int continuity_socket_path(char *buf, size_t cap);
int continuity_state_bump_revision(continuity_state *state);
int continuity_state_load_or_init(continuity_state *state, const char *path);
int continuity_state_sync_peers(continuity_state *state, const continuity_peer_discovery *discovery);
int continuity_state_add_transfer(continuity_state *state, const char *id, const char *peer, const char *mime,
                                  uint64_t bytes, const char *path);
int continuity_state_find_transfer(const continuity_state *state, const char *id, continuity_transfer *out);
/* Message queue: the same bounded, escaping-checked persistence as transfers.
 * A message is added with its origin honesty flags carried from the transport
 * (origin proven false, trust unattested) and removed only by explicit
 * dismissal. */
int continuity_state_add_message(continuity_state *state, const char *id, const char *peer, const char *kind,
                                 const char *title, const char *body, uint64_t bytes, bool origin_proven,
                                 const char *trust);
int continuity_state_find_message(const continuity_state *state, const char *id, continuity_message *out);
int continuity_state_remove_message(continuity_state *state, const char *id);
int continuity_state_remove_transfer(continuity_state *state, const char *id);
/* Copy a captured payload to an operator-chosen destination without consuming
 * the pending record. */
int continuity_transfer_save(const char *id, const char *dest, uint64_t *written_out, char *reason,
                             size_t reason_cap);
int continuity_state_load(continuity_state *state, const char *path);
int continuity_state_save(const continuity_state *state, const char *path);
int continuity_print_state(const continuity_state *state, output_format format);

int continuity_frame_encode(const continuity_frame *frame, uint8_t *buf, size_t cap, size_t *out_len);
int continuity_frame_decode(const uint8_t *buf, size_t len, continuity_frame *frame);
int continuity_sealed_memfd(size_t size);
int continuity_selftest(void);

/* ---- broker message envelope ----
 * A daemon request is a versioned message document plus, optionally, one
 * payload descriptor. Payload bytes never appear in the document: they ride on
 * the descriptor, which must be a sealed memfd. */
#define CONTINUITY_MSG_SCHEMA "synapse.continuity.message/v1"
#define CONTINUITY_MSG_FLAG_HAS_FD 0x0001u

/* Send one frame, optionally attaching a single descriptor via SCM_RIGHTS. */
int continuity_ipc_send(int conn, const continuity_frame *frame, int fd);
/* Receive one frame into buf (frame->payload points into buf). *fd_out is -1
 * when no descriptor arrived. A descriptor without the flag, or a flag without
 * a descriptor, fails closed. */
int continuity_ipc_recv(int conn, uint8_t *buf, size_t cap, continuity_frame *frame, int *fd_out);

/* Read a string field from a message document, honouring insignificant
 * whitespace. Returns 0 on success. */
int continuity_msg_string(const uint8_t *payload, size_t len, const char *key, char *out, size_t cap);
int continuity_msg_bool(const uint8_t *payload, size_t len, const char *key, bool *value);
/* Scan a JSON document for a string field, tolerating insignificant whitespace
 * and rejecting a malformed document. Exported so a received message document
 * is parsed under exactly the envelope rules, not a second parser. */
int continuity_scan_string(const uint8_t *doc, size_t len, const char *key, char *out, size_t cap);

/* A descriptor handed to the broker must be a bounded, write-sealed memfd.
 * Regular files, directories, sockets and pipes are refused. */
int continuity_validate_payload_fd(int fd, uint64_t *len_out);
/* Copy a payload file into a fresh sealed memfd (client-side handoff). */
int continuity_payload_fd_from_path(const char *path, uint64_t *len_out);

int continuity_loopback_run(continuity_loopback_report *report);
int continuity_print_loopback(const continuity_loopback_report *report, output_format format);

int continuity_route_plan(const char *peer, const char *capability, const char *adapter, const char *direction,
                          bool origin_proven, continuity_plan *out);
void continuity_route_set_state_path(const char *path);
int continuity_route_apply(const char *plan_id, uint64_t revision, continuity_plan *out);
int continuity_route_rollback(const char *plan_id);
int continuity_print_routes_model(output_format format);
int continuity_print_plan(const continuity_plan *plan, output_format format);
int continuity_route_scenario(continuity_route_report *report);
int continuity_print_route_scenario(const continuity_route_report *report, output_format format);

int continuity_client_request(const char *path, const char *command, char *out, size_t cap);
/* A message request with parameters and an optional payload descriptor. */
int continuity_client_message(const char *path, const char *command, const char *params_json,
                              int payload_fd, char *out, size_t cap);
bool continuity_socket_live(const char *path);

int continuity_clipboard_probe(continuity_clipboard_status *out);
int continuity_print_clipboard(const continuity_clipboard_status *out, output_format format);

void continuity_usage(FILE *out);

#endif
