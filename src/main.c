// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "continuity_internal.h"
#include "capability_registry.h"
#include "pairing_grants.h"
#include "input_topology_v2.h"
#include "agent_automation_v1.h"
#include "clipboard_sync_v2.h"
#include "synapse/continuity_handoff_sdk.h"
#include "file_stream_v2.h"
#include <dirent.h>
#include "input_capture_ei.h"
#include "input_capture_portal.h"
#include "input_lease.h"
#include "input_portal.h"
#include "input_session.h"
#include "trust.h"
#include "crypto_channel.h"
#include "peer_suite.h"
#include "touch_display.h"
#include "touch_adapter.h"
#include "touch_dashboard.h"

#include <synapse/core.h>
#include <json-c/json.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <signal.h>
#include <poll.h>
#include <sys/syscall.h>
#ifdef __linux__
#include <linux/memfd.h>
#endif

static void save_peer_endpoint_json(const char *state_dir, const char *peer_id,
                                    const char *host, uint16_t port) {
    if (!state_dir || !state_dir[0] || !peer_id || !peer_id[0] || !host || !host[0] || port == 0U) return;
    char path[SYNAPSE_PATH_MAX], tmp_path[SYNAPSE_PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/endpoints.json", state_dir) >= (int)sizeof(path)) return;
    if (snprintf(tmp_path, sizeof(tmp_path), "%s/endpoints.json.tmp.%ld", state_dir, (long)getpid()) >= (int)sizeof(tmp_path)) return;

    struct json_object *root = json_object_from_file(path);
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        root = json_object_new_object();
        json_object_object_add(root, "schema", json_object_new_string("synapse.continuity.endpoints/v1"));
    }
    struct json_object *eps = NULL;
    if (!json_object_object_get_ex(root, "endpoints", &eps) || !json_object_is_type(eps, json_type_array)) {
        eps = json_object_new_array();
        json_object_object_add(root, "endpoints", eps);
    }
    size_t n = json_object_array_length(eps);
    bool updated = false;
    for (size_t i = 0; i < n; ++i) {
        struct json_object *it = json_object_array_get_idx(eps, i);
        struct json_object *pid = NULL;
        if (it && json_object_object_get_ex(it, "peerId", &pid) &&
            json_object_is_type(pid, json_type_string) &&
            strcmp(json_object_get_string(pid), peer_id) == 0) {
            json_object_object_add(it, "host", json_object_new_string(host));
            json_object_object_add(it, "port", json_object_new_int((int)port));
            updated = true;
            break;
        }
    }
    if (!updated) {
        struct json_object *it = json_object_new_object();
        json_object_object_add(it, "peerId", json_object_new_string(peer_id));
        json_object_object_add(it, "host", json_object_new_string(host));
        json_object_object_add(it, "port", json_object_new_int((int)port));
        json_object_array_add(eps, it);
    }
    const char *serialized = json_object_to_json_string_ext(root, JSON_C_TO_STRING_PLAIN);
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd >= 0 && serialized) {
        size_t len = strlen(serialized);
        ssize_t w1 = write(fd, serialized, len);
        ssize_t w2 = write(fd, "\n", 1);
        close(fd);
        if (w1 == (ssize_t)len && w2 == 1) {
            (void)rename(tmp_path, path);
        } else {
            (void)unlink(tmp_path);
        }
    } else if (fd >= 0) {
        close(fd);
        (void)unlink(tmp_path);
    }
    json_object_put(root);
}

static int load_peer_endpoint_json(const char *state_dir, const char *peer_id,
                                   char *host_out, size_t host_cap, uint16_t *port_out) {
    if (!state_dir || !state_dir[0] || !peer_id || !peer_id[0]) return -1;
    char path[SYNAPSE_PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/endpoints.json", state_dir) >= (int)sizeof(path)) return -1;
    struct json_object *root = json_object_from_file(path);
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        return -1;
    }
    struct json_object *eps = NULL;
    int rc = -1;
    if (json_object_object_get_ex(root, "endpoints", &eps) && json_object_is_type(eps, json_type_array)) {
        size_t n = json_object_array_length(eps);
        for (size_t i = 0; i < n; ++i) {
            struct json_object *it = json_object_array_get_idx(eps, i);
            struct json_object *pid = NULL, *h = NULL, *p = NULL;
            if (!it || !json_object_object_get_ex(it, "peerId", &pid) ||
                !json_object_is_type(pid, json_type_string) ||
                strcmp(json_object_get_string(pid), peer_id) != 0) {
                continue;
            }
            if (json_object_object_get_ex(it, "host", &h) && json_object_is_type(h, json_type_string) &&
                json_object_object_get_ex(it, "port", &p) && json_object_is_type(p, json_type_int)) {
                int pv = json_object_get_int(p);
                const char *hv = json_object_get_string(h);
                if (hv && hv[0] && pv > 0 && pv <= 65535) {
                    if (host_out && host_cap) snprintf(host_out, host_cap, "%s", hv);
                    if (port_out) *port_out = (uint16_t)pv;
                    rc = 0;
                    break;
                }
            }
        }
    }
    json_object_put(root);
    return rc;
}

static int cli_dispatch_command(int argc, char **argv);
static bool parse_u64_strict(const char *s, uint64_t *out);

static const char *opt_value_after(int argc, char **argv, int start, const char *key) {
    for (int i = start; i + 1 < argc; ++i) {
        if (strcmp(argv[i], key) == 0) return argv[i + 1];
    }
    return NULL;
}

static bool opt_known_only(int argc, char **argv, int start, const char *const *keys, size_t nkeys) {
    for (int i = start; i < argc; ++i) {
        bool ok = false;
        for (size_t k = 0; k < nkeys; ++k) {
            if (strcmp(argv[i], keys[k]) == 0 && i + 1 < argc) {
                ok = true;
                ++i;
                break;
            }
        }
        if (!ok) return false;
    }
    return true;
}

/* M04: `trust invite` emits a pairing URI (+ optional QR); `trust accept-uri` imports
 * one after local confirmation, records default capability grants and prints the SAS. */
static int run_trust_invite_or_accept(const char *state_dir, const char *sub,
                                      int argc, char **argv, output_format fmt) {
    continuity_identity_key local_id;
    if (continuity_trust_load_or_create_identity(state_dir, &local_id) != 0) {
        fputs("synapse-continuity: identity unavailable\n", stderr);
        return 2;
    }
    if (strcmp(sub, "invite") == 0) {
        static const char *const keys[] = {"--host", "--port", "--label", "--qr", "--format"};
        if (!opt_known_only(argc, argv, 3, keys, sizeof(keys) / sizeof(keys[0]))) {
            continuity_trust_wipe_identity(&local_id);
            fputs("synapse-continuity: invalid trust invite arguments\n", stderr);
            return 2;
        }
        const char *host = opt_value_after(argc, argv, 3, "--host");
        const char *port_s = opt_value_after(argc, argv, 3, "--port");
        const char *label = opt_value_after(argc, argv, 3, "--label");
        const char *qr = opt_value_after(argc, argv, 3, "--qr");
        uint64_t port = 0U;
        if (port_s && (!parse_u64_strict(port_s, &port) || port == 0U || port > 65535U)) {
            continuity_trust_wipe_identity(&local_id);
            fputs("synapse-continuity: invalid --port\n", stderr);
            return 2;
        }
        if (qr && strcmp(qr, "svg") != 0 && strcmp(qr, "utf8") != 0 && strcmp(qr, "none") != 0) {
            continuity_trust_wipe_identity(&local_id);
            fputs("synapse-continuity: --qr accepts svg|utf8|none\n", stderr);
            return 2;
        }
        char uri[CONTINUITY_PAIR_URI_MAX];
        int brc = continuity_pair_uri_build(local_id.peer_id, local_id.pub, host, (uint16_t)port,
                                            label, uri, sizeof(uri));
        char fingerprint[CONTINUITY_FINGERPRINT_LEN];
        snprintf(fingerprint, sizeof(fingerprint), "%s", local_id.fingerprint);
        char peer_id[64];
        snprintf(peer_id, sizeof(peer_id), "%s", local_id.peer_id);
        continuity_trust_wipe_identity(&local_id);
        if (brc != 0) {
            fputs("synapse-continuity: invite build failed\n", stderr);
            return 2;
        }
        uint8_t modules[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE];
        int dim = continuity_qr_encode_bytes((const uint8_t *)uri, strlen(uri), modules);
        if (fmt == OUTPUT_TEXT) {
            printf("pairing invite for %s (%s)\n%s\n", peer_id, fingerprint, uri);
            if (dim > 0 && (!qr || strcmp(qr, "none") != 0)) (void)continuity_qr_render_utf8(modules, dim, stdout);
            return 0;
        }
        fputs("{\"schema\":\"" CONTINUITY_PAIR_URI_SCHEMA "\",\"peerId\":", stdout);
        synapse_json_string(stdout, peer_id);
        fputs(",\"fingerprint\":", stdout);
        synapse_json_string(stdout, fingerprint);
        fputs(",\"uri\":", stdout);
        synapse_json_string(stdout, uri);
        printf(",\"qrModules\":%d", dim > 0 ? dim : 0);
        if (qr && strcmp(qr, "svg") == 0 && dim > 0) {
            static char svg[96 * 1024];
            if (continuity_qr_render_svg(modules, dim, svg, sizeof(svg)) == 0) {
                fputs(",\"qrSvg\":", stdout);
                synapse_json_string(stdout, svg);
            }
        }
        fputs("}\n", stdout);
        return 0;
    }

    static const char *const akeys[] = {"--uri", "--label", "--format"};
    const char *uri = opt_value_after(argc, argv, 3, "--uri");
    const char *label_override = opt_value_after(argc, argv, 3, "--label");
    if (!uri || !opt_known_only(argc, argv, 3, akeys, sizeof(akeys) / sizeof(akeys[0]))) {
        continuity_trust_wipe_identity(&local_id);
        fputs("synapse-continuity: trust accept-uri requires --uri <synapse://pair/v1?...>\n", stderr);
        return 2;
    }
    continuity_pair_invite inv;
    char reason[64] = {0};
    if (continuity_pair_uri_parse(uri, local_id.peer_id, &inv, reason, sizeof(reason)) != 0 ||
        !continuity_peer_id_valid(inv.peer_id)) {
        continuity_trust_wipe_identity(&local_id);
        if (fmt == OUTPUT_JSON) {
            printf("{\"schema\":\"synapse.continuity.trust-mutation/v1\",\"action\":\"accept-uri\","
                   "\"status\":\"rejected\",\"reason\":\"%s\"}\n", reason[0] ? reason : "invalid-uri");
        } else {
            fprintf(stderr, "synapse-continuity: pairing URI rejected: %s\n", reason[0] ? reason : "invalid-uri");
        }
        return 2;
    }
    continuity_trusted_peer added;
    char sas[CONTINUITY_SAS_LEN];
    const char *lbl = label_override ? label_override : inv.label;
    if (continuity_trust_peer_add(state_dir, inv.peer_id, inv.pub_hex, lbl, &added) != 0 ||
        !continuity_trust_compute_sas(local_id.peer_id, local_id.pub, added.peer_id, added.pub, sas)) {
        continuity_trust_wipe_identity(&local_id);
        fputs("synapse-continuity: trust accept-uri rejected\n", stderr);
        return 2;
    }
    continuity_trust_wipe_identity(&local_id);
    (void)continuity_grants_init_peer_defaults(state_dir, added.peer_id, (uint64_t)time(NULL));
    if (inv.host[0] && inv.port > 0U) {
        save_peer_endpoint_json(state_dir, added.peer_id, inv.host, inv.port);
    }
    if (fmt == OUTPUT_TEXT) {
        printf("trusted %s (%s) sas=%s endpoint=%s:%u\n", added.peer_id, added.fingerprint, sas,
               inv.host[0] ? inv.host : "-", (unsigned)inv.port);
        return 0;
    }
    fputs("{\"schema\":\"synapse.continuity.trust-mutation/v1\",\"action\":\"accept-uri\","
          "\"status\":\"trusted\",\"peerId\":", stdout);
    synapse_json_string(stdout, added.peer_id);
    fputs(",\"fingerprint\":", stdout);
    synapse_json_string(stdout, added.fingerprint);
    fputs(",\"sas\":", stdout);
    synapse_json_string(stdout, sas);
    fputs(",\"host\":", stdout);
    synapse_json_string(stdout, inv.host);
    printf(",\"port\":%u}\n", (unsigned)inv.port);
    return 0;
}

/* M04: `grants list [--peer id]`, `grants set --peer id --scope s --allow|--deny [--ttl sec]`,
 * `grants revoke --peer id`. */
static int run_grants_cli(int argc, char **argv) {
    char state_dir[SYNAPSE_PATH_MAX];
    if (continuity_trust_state_dir(state_dir, sizeof(state_dir)) != 0) {
        fputs("synapse-continuity: state dir failed\n", stderr);
        return 2;
    }
    const char *sub = argc >= 3 ? argv[2] : "list";
    output_format fmt = OUTPUT_TEXT;
    const char *peer = NULL, *scope_s = NULL, *ttl_s = NULL;
    int decision = -1;
    for (int i = 3; i < argc; ++i) {
        if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "json") == 0) fmt = OUTPUT_JSON;
            else if (strcmp(f, "text") != 0) return 2;
        } else if (strcmp(argv[i], "--peer") == 0 && i + 1 < argc) peer = argv[++i];
        else if (strcmp(argv[i], "--scope") == 0 && i + 1 < argc) scope_s = argv[++i];
        else if (strcmp(argv[i], "--ttl") == 0 && i + 1 < argc) ttl_s = argv[++i];
        else if (strcmp(argv[i], "--allow") == 0) decision = 1;
        else if (strcmp(argv[i], "--deny") == 0) decision = 0;
        else {
            fputs("synapse-continuity: invalid grants arguments\n", stderr);
            return 2;
        }
    }
    uint64_t now = (uint64_t)time(NULL);
    if (strcmp(sub, "list") == 0) {
        continuity_grants_store store;
        if (continuity_grants_load(state_dir, &store) != 0) {
            fputs("synapse-continuity: grants store corrupt\n", stderr);
            return 2;
        }
        return (fmt == OUTPUT_JSON ? continuity_grants_write_json(stdout, &store, peer, now)
                                   : continuity_grants_write_text(stdout, &store, peer, now)) == 0 ? 0 : 2;
    }
    if (!peer || !continuity_peer_id_valid(peer)) {
        fputs("synapse-continuity: grants requires a valid --peer\n", stderr);
        return 2;
    }
    if (strcmp(sub, "set") == 0) {
        continuity_grant_scope scope;
        uint64_t ttl = 0U;
        if (!scope_s || !continuity_grant_scope_parse(scope_s, &scope) || decision < 0 ||
            (ttl_s && (!parse_u64_strict(ttl_s, &ttl) || ttl > 31536000ULL))) {
            fputs("synapse-continuity: grants set requires --scope <name> --allow|--deny [--ttl sec]\n", stderr);
            return 2;
        }
        if (continuity_grants_set(state_dir, peer, scope, decision == 1, ttl, now) != 0) {
            fputs("synapse-continuity: grants set failed\n", stderr);
            return 2;
        }
    } else if (strcmp(sub, "revoke") == 0) {
        if (continuity_grants_revoke_all(state_dir, peer, now) != 0) {
            fputs("synapse-continuity: grants revoke failed\n", stderr);
            return 2;
        }
    } else {
        fputs("synapse-continuity: unknown grants subcommand\n", stderr);
        return 2;
    }
    continuity_grants_store store;
    if (continuity_grants_load(state_dir, &store) != 0) return 2;
    return (fmt == OUTPUT_JSON ? continuity_grants_write_json(stdout, &store, peer, now)
                               : continuity_grants_write_text(stdout, &store, peer, now)) == 0 ? 0 : 2;
}

static uint64_t now_epoch_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0 && ts.tv_sec > 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    return (uint64_t)time(NULL) * 1000ULL;
}

static int run_capabilities_v2_cli(const char *selected_peer, output_format format) {
    continuity_inventory inv;
    continuity_inventory_probe(&inv);

    bool clip_ready = false, input_ready = false;
    for (size_t i = 0; i < inv.provider_count; ++i) {
        if (strcmp(inv.providers[i].id, "clipboard-wayland") == 0 && inv.providers[i].ready)
            clip_ready = true;
        if (strcmp(inv.providers[i].id, "deskflow") == 0 && inv.providers[i].installed)
            input_ready = true;
    }
#ifdef __linux__
    /* Native libei + XDG portal support is compiled into this binary */
    input_ready = true;
#endif
    bool media_ready = (getenv("DBUS_SESSION_BUS_ADDRESS") != NULL);

    char sdir[SYNAPSE_PATH_MAX] = {0};
    bool has_id = false;
    size_t trusted_count = 0U;
    bool sel_trusted = false;
    char sel_os[64] = {0};
    bool touch_cfg = false;
    bool touch_lease = false;
    bool ring_armed = false;

    if (continuity_trust_state_dir(sdir, sizeof(sdir)) == 0) {
        continuity_identity_key idk;
        if (continuity_trust_load_or_create_identity(sdir, &idk) == 0) {
            has_id = true;
            continuity_trust_wipe_identity(&idk);
        }
        continuity_trust_store store;
        if (continuity_trust_store_load(sdir, &store) == 0) {
            for (size_t i = 0; i < store.count; ++i) {
                if (!store.peers[i].revoked) {
                    ++trusted_count;
                    if (selected_peer && selected_peer[0] &&
                        strcmp(store.peers[i].peer_id, selected_peer) == 0) {
                        sel_trusted = true;
                    }
                }
            }
        }
        continuity_touch_display tds;
        if (continuity_touch_display_load(sdir, &tds) == 0) {
            touch_cfg = tds.configured;
            touch_lease = (tds.lease_expires_at > (uint64_t)time(NULL)) &&
                          (tds.pointer_enabled || tds.keyboard_enabled);
        }
        ring_armed = continuity_ring_is_armed(sdir, (uint64_t)time(NULL));
    }
    char spath[SYNAPSE_PATH_MAX] = {0};
    if (selected_peer && selected_peer[0] && continuity_state_path(spath, sizeof(spath)) == 0) {
        continuity_state st;
        if (continuity_state_load_or_init(&st, spath) == 0) {
            for (size_t i = 0; i < st.peer_status_count; ++i) {
                if (strcmp(st.peer_status[i].peer, selected_peer) == 0) {
                    snprintf(sel_os, sizeof(sel_os), "%s", st.peer_status[i].os);
                    break;
                }
            }
        }
    }

    continuity_capability_probe probe = {
        .platform_id = "linux-synapse",
        .has_crypto_identity = has_id,
        .trusted_peer_count = trusted_count,
        .clipboard_ready = clip_ready,
        .input_ready = input_ready,
        .media_ready = media_ready,
        .touch_display_configured = touch_cfg,
        .ring_armed = ring_armed,
        .input_session_active = false,
        .touch_lease_active = touch_lease,
        .clipboard_sync_active = false,
        .selected_peer_id = selected_peer,
        .selected_peer_trusted = sel_trusted,
        .selected_peer_os = sel_os,
    };
    continuity_capability_entry entries[CONTINUITY_REGISTRY_COUNT];
    size_t n = continuity_capability_registry_evaluate(&probe, entries);
    if (format == OUTPUT_TEXT) {
        return continuity_capability_registry_write_text(stdout, &probe, entries, n) == 0 ? 0 : 2;
    }
    return continuity_capability_registry_write_json(stdout, &probe, entries, n) == 0 ? 0 : 2;
}

static char *capture_inproc_json(int cap_fd, int sub_argc, char **sub_argv) {
    fflush(stdout);
    int saved_out = dup(STDOUT_FILENO);
    int saved_err = dup(STDERR_FILENO);
    if (saved_out < 0) {
        if (saved_err >= 0) close(saved_err);
        return NULL;
    }
    int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (ftruncate(cap_fd, 0) < 0 || lseek(cap_fd, 0, SEEK_SET) < 0) {
        if (devnull >= 0) close(devnull);
        close(saved_out);
        if (saved_err >= 0) close(saved_err);
        return NULL;
    }

    if (dup2(cap_fd, STDOUT_FILENO) < 0) {
        if (devnull >= 0) close(devnull);
        close(saved_out);
        if (saved_err >= 0) close(saved_err);
        return NULL;
    }
    if (devnull >= 0 && saved_err >= 0) {
        (void)dup2(devnull, STDERR_FILENO);
    }

    int rc = cli_dispatch_command(sub_argc, sub_argv);
    fflush(stdout);
    fflush(stderr);

    (void)dup2(saved_out, STDOUT_FILENO);
    close(saved_out);
    if (saved_err >= 0) {
        (void)dup2(saved_err, STDERR_FILENO);
        close(saved_err);
    }
    if (devnull >= 0) close(devnull);

    if (rc != 0) return NULL;
    off_t sz = lseek(cap_fd, 0, SEEK_END);
    if (sz <= 0 || sz > 256 * 1024) return NULL;
    (void)lseek(cap_fd, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 1U);
    if (!buf) return NULL;
    ssize_t got = read(cap_fd, buf, (size_t)sz);
    if (got <= 0) {
        free(buf);
        return NULL;
    }
    while (got > 0 && (buf[got - 1] == '\n' || buf[got - 1] == '\r' || buf[got - 1] == ' ')) {
        --got;
    }
    buf[got] = '\0';
    if (got < 2 || buf[0] != '{') {
        free(buf);
        return NULL;
    }
    return buf;
}

static void emit_snapshot_field(FILE *out, int cap_fd, const char *key,
                                int sub_argc, char **sub_argv, bool comma_before) {
    if (comma_before) fputc(',', out);
    synapse_json_string(out, key);
    fputc(':', out);
    char *raw = capture_inproc_json(cap_fd, sub_argc, sub_argv);
    if (raw) {
        fputs(raw, out);
        free(raw);
    } else {
        fputs("null", out);
    }
}

static int emit_aggregated_snapshot_json(uint64_t seq, const char *proc_name,
                                         const char *win_title, const char *sel_peer) {
    int cap_fd = (int)syscall(SYS_memfd_create, "synapse-snap-cap", MFD_CLOEXEC);
    if (cap_fd < 0) return 2;

    printf("{\"schema\":\"synapse.continuity.snapshot/v1\",\"seq\":%llu,\"generatedAtMs\":%llu,",
           (unsigned long long)seq, (unsigned long long)now_epoch_ms());

    char *a_disp[] = {"synapse-continuity", "display", "status", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "display", 5, a_disp, false);

    char *a_dash[] = {"synapse-continuity", "display", "dashboard", "list", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "dashboards", 6, a_dash, true);

    char *a_res[11];
    int n_res = 0;
    a_res[n_res++] = "synapse-continuity";
    a_res[n_res++] = "display";
    a_res[n_res++] = "dashboard";
    a_res[n_res++] = "resolve";
    if (proc_name && proc_name[0]) { a_res[n_res++] = "--process"; a_res[n_res++] = (char *)proc_name; }
    if (win_title && win_title[0]) { a_res[n_res++] = "--title"; a_res[n_res++] = (char *)win_title; }
    a_res[n_res++] = "--format";
    a_res[n_res++] = "json";
    a_res[n_res] = NULL;
    emit_snapshot_field(stdout, cap_fd, "dashboardResolve", n_res, a_res, true);

    char *a_id[] = {"synapse-continuity", "identity", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "identity", 4, a_id, true);

    char *a_dev[] = {"synapse-continuity", "device", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "device", 4, a_dev, true);

    char *a_prov[] = {"synapse-continuity", "providers", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "providers", 4, a_prov, true);

    char *a_tr[] = {"synapse-continuity", "trust", "list", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "trust", 5, a_tr, true);

    char *a_ps[] = {"synapse-continuity", "peers", "status", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "peersStatus", 5, a_ps, true);

    char *a_pend[] = {"synapse-continuity", "transfer", "pending", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "transfers", 5, a_pend, true);

    char *a_msg[] = {"synapse-continuity", "messages", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "messages", 4, a_msg, true);

    char *a_ho[] = {"synapse-continuity", "handoff", "list", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "handoffs", 5, a_ho, true);

    char *a_act[] = {"synapse-continuity", "handoff", "activities", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "activitiesV2", 5, a_act, true);

    char *a_fst[] = {"synapse-continuity", "file", "streams", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "fileStreamsV2", 5, a_fst, true);

    char *a_pm[] = {"synapse-continuity", "peers", "media", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "peerMedia", 5, a_pm, true);

    char *a_rs[] = {"synapse-continuity", "ring", "status", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "ringStatus", 5, a_rs, true);

    char *a_rl[] = {"synapse-continuity", "ring", "list", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "rings", 5, a_rl, true);

    char *a_lm[] = {"synapse-continuity", "media", "players", "--format", "json", NULL};
    emit_snapshot_field(stdout, cap_fd, "localMedia", 5, a_lm, true);

    char *a_cap[8];
    int n_cap = 0;
    a_cap[n_cap++] = "synapse-continuity";
    a_cap[n_cap++] = "capabilities";
    a_cap[n_cap++] = "registry";
    if (sel_peer && sel_peer[0]) { a_cap[n_cap++] = "--peer"; a_cap[n_cap++] = (char *)sel_peer; }
    a_cap[n_cap++] = "--format";
    a_cap[n_cap++] = "json";
    a_cap[n_cap] = NULL;
    emit_snapshot_field(stdout, cap_fd, "capabilityRegistry", n_cap, a_cap, true);

    fputs("}\n", stdout);
    fflush(stdout);
    close(cap_fd);
    return 0;
}

static uint64_t hash_state_dir_files(void) {
    static const char *const files[] = {
        "state.json",
        "trusted-peers.json",
        "activity-handoffs.json",
        "activity-handoffs-v2.json",
        "activity-handlers.json",
        "file-streams-v2.json",
        "find-ring.json",
        "peer-media.json",
        "touch-display.json",
        "endpoints.json",
    };
    char sdir[SYNAPSE_PATH_MAX] = {0};
    if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0) return 0ULL;
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        char p[SYNAPSE_PATH_MAX];
        if (snprintf(p, sizeof(p), "%s/%s", sdir, files[i]) >= (int)sizeof(p)) continue;
        struct stat st;
        uint64_t v1 = 0ULL, v2 = 0ULL, v3 = 0ULL;
        if (stat(p, &st) == 0) {
            v1 = (uint64_t)st.st_size;
            v2 = (uint64_t)st.st_mtim.tv_sec;
            v3 = (uint64_t)st.st_mtim.tv_nsec;
        }
        h ^= v1 + (i + 1U); h *= 1099511628211ULL;
        h ^= v2; h *= 1099511628211ULL;
        h ^= v3; h *= 1099511628211ULL;
    }
    return h;
}

#define CLI_MIME_DEFAULT "text/plain;charset=utf-8"

static const char *route_arg(int argc, char **argv, int start, const char *key) {
    for (int i = start; i + 1 < argc; i++)
        if (strcmp(argv[i], key) == 0) return argv[i + 1];
    return NULL;
}

static bool route_flag(int argc, char **argv, int start, const char *key) {
    for (int i = start; i < argc; i++)
        if (strcmp(argv[i], key) == 0) return true;
    return false;
}

static volatile sig_atomic_t input_receive_stop_requested;
static volatile sig_atomic_t input_share_stop_requested;

static void input_receive_signal(int signum) {
    (void)signum;
    input_receive_stop_requested = 1;
}

static void input_share_signal(int signum) {
    (void)signum;
    input_share_stop_requested = 1;
}

static int parse_input_lease(const char *text, uint32_t *lease_ms_out) {
    if (!text || !*text || !lease_ms_out) return -1;
    uint64_t value = 0;
    for (size_t i = 0; text[i]; i++) {
        if (text[i] < '0' || text[i] > '9') return -1;
        unsigned digit = (unsigned)(text[i] - '0');
        if (value > (UINT32_MAX - digit) / 10U) return -1;
        value = value * 10U + digit;
    }
    if (value < CONTINUITY_INPUT_LEASE_MIN_MS ||
        value > CONTINUITY_INPUT_LEASE_MAX_MS) return -1;
    *lease_ms_out = (uint32_t)value;
    return 0;
}

static int input_receive_status(const char *socket_path, char *response,
                                size_t response_cap, bool *armed, bool *ready,
                                bool *active, bool *owned) {
    if (!socket_path || !response || response_cap == 0 || !armed || !ready ||
        !active || !owned)
        return -1;
    if (continuity_client_message(socket_path, "input.receive.status", NULL, -1,
                                  response, response_cap) != 0)
        return -1;
    size_t length = strnlen(response, response_cap);
    if (length == response_cap ||
        continuity_msg_bool((const uint8_t *)response, length, "armed", armed) != 0 ||
        continuity_msg_bool((const uint8_t *)response, length, "ready", ready) != 0 ||
        continuity_msg_bool((const uint8_t *)response, length, "active", active) != 0 ||
        continuity_msg_bool((const uint8_t *)response, length, "owned", owned) != 0)
        return -1;
    return 0;
}

static int input_receive_stop_owned(const char *socket_path, char *response,
                                    size_t response_cap) {
    if (!socket_path || !response || response_cap == 0) return -1;
    if (continuity_client_message(socket_path, "input.receive.stop", NULL, -1,
                                  response, response_cap) != 0)
        return -1;
    size_t length = strnlen(response, response_cap);
    if (length == response_cap) return -1;
    char error[64];
    if (continuity_msg_string((const uint8_t *)response, length, "error",
                              error, sizeof(error)) == 0)
        return -1;
    bool armed = true;
    if (continuity_msg_bool((const uint8_t *)response, length, "armed",
                            &armed) != 0 || armed)
        return -1;
    return 0;
}

static int input_receive_run(const char *selected_peer_id, uint32_t lease_ms) {
    if (!continuity_peer_id_valid(selected_peer_id)) {
        fputs("synapse-continuity: invalid selected peer ID\n", stderr);
        return 2;
    }
    char socket_path[SYNAPSE_PATH_MAX];
    if (continuity_socket_path(socket_path, sizeof(socket_path)) != 0) {
        fputs("synapse-continuity: cannot resolve daemon socket\n", stderr);
        return 2;
    }
    continuity_input_portal_result portal_result = CONTINUITY_INPUT_PORTAL_FAILURE;
    continuity_input_portal_session *portal =
        continuity_input_portal_open(&portal_result);
    if (!portal) {
        fprintf(stderr, "synapse-continuity: local input portal did not authorize a session (result=%u)\n",
                (unsigned)portal_result);
        return 2;
    }
    int portal_fd = continuity_input_portal_take_eis_fd(portal);
    if (portal_fd < 0) {
        continuity_input_portal_close(portal);
        fputs("synapse-continuity: portal did not provide an EIS descriptor\n", stderr);
        return 2;
    }

    char params[256];
    int params_len = snprintf(params, sizeof(params),
        "{\"selectedPeer\":\"%s\",\"leaseMs\":%u,\"consent\":\"portal-approved\"}",
        selected_peer_id, (unsigned)lease_ms);
    char response[4096] = {0};
    int rc = params_len < 0 || (size_t)params_len >= sizeof(params) ? -1 :
        continuity_client_message(socket_path, "input.receive.arm", params,
                                   portal_fd, response, sizeof(response));
    close(portal_fd);
    if (rc != 0) {
        continuity_input_portal_close(portal);
        fputs("synapse-continuity: daemon could not arm input receiver\n", stderr);
        return 2;
    }
    bool armed = false, owned = false;
    size_t response_len = strnlen(response, sizeof(response));
    if (response_len == sizeof(response) ||
        continuity_msg_bool((const uint8_t *)response, response_len,
                            "armed", &armed) != 0 || !armed ||
        continuity_msg_bool((const uint8_t *)response, response_len,
                            "owned", &owned) != 0 || !owned) {
        fputs(response, stdout);
        continuity_input_portal_close(portal);
        return 2;
    }
    fputs(response, stdout);
    fflush(stdout);

    struct sigaction action = {0};
    struct sigaction previous_int = {0};
    struct sigaction previous_term = {0};
    action.sa_handler = input_receive_signal;
    sigemptyset(&action.sa_mask);
    input_receive_stop_requested = 0;
    if (sigaction(SIGINT, &action, &previous_int) != 0) {
        fputs("synapse-continuity: cannot install receiver stop handler\n", stderr);
        (void)input_receive_stop_owned(socket_path, response, sizeof(response));
        continuity_input_portal_close(portal);
        return 2;
    }
    if (sigaction(SIGTERM, &action, &previous_term) != 0) {
        fputs("synapse-continuity: cannot install receiver stop handler\n", stderr);
        (void)sigaction(SIGINT, &previous_int, NULL);
        (void)input_receive_stop_owned(socket_path, response, sizeof(response));
        continuity_input_portal_close(portal);
        return 2;
    }

    bool last_ready = false;
    bool last_active = false;
    int exit_code = 0;
    while (!input_receive_stop_requested) {
        bool ready = false;
        bool active = false;
        bool owned = false;
        if (input_receive_status(socket_path, response, sizeof(response),
                                 &armed, &ready, &active, &owned) != 0) {
            fputs("synapse-continuity: input receiver status unavailable\n", stderr);
            exit_code = 2;
            break;
        }
        if (!armed) {
            fputs(response, stdout);
            fflush(stdout);
            break;
        }
        if (!owned) {
            fputs("synapse-continuity: receiver ownership changed; leaving the other operation untouched\n",
                  stderr);
            exit_code = 2;
            break;
        }
        if (ready != last_ready || active != last_active) {
            fputs(response, stdout);
            fflush(stdout);
            last_ready = ready;
            last_active = active;
        }
        (void)poll(NULL, 0, 500);
    }
    if (input_receive_stop_requested) {
        if (input_receive_stop_owned(socket_path, response, sizeof(response)) == 0) {
            fputs(response, stdout);
            fflush(stdout);
        } else {
            fputs("synapse-continuity: could not stop the owned input receiver\n",
                  stderr);
            exit_code = 2;
        }
    }
    (void)sigaction(SIGINT, &previous_int, NULL);
    (void)sigaction(SIGTERM, &previous_term, NULL);
    continuity_input_portal_close(portal);
    return exit_code;
}

static int parse_input_edge(const char *text,
                            continuity_input_capture_edge *edge_out) {
    if (!text || !edge_out) return -1;
    if (strcmp(text, "left") == 0)
        *edge_out = CONTINUITY_INPUT_CAPTURE_EDGE_LEFT;
    else if (strcmp(text, "right") == 0)
        *edge_out = CONTINUITY_INPUT_CAPTURE_EDGE_RIGHT;
    else if (strcmp(text, "top") == 0)
        *edge_out = CONTINUITY_INPUT_CAPTURE_EDGE_TOP;
    else if (strcmp(text, "bottom") == 0)
        *edge_out = CONTINUITY_INPUT_CAPTURE_EDGE_BOTTOM;
    else
        return -1;
    return 0;
}

static int input_share_peer_preflight(const char *selected_peer_id) {
    if (!selected_peer_id || !continuity_peer_id_valid(selected_peer_id)) return -1;
    continuity_peer_discovery peers;
    if (continuity_peer_discover(&peers) != 0) return -1;
    for (size_t i = 0; i < peers.count; i++) {
        if (strcmp(peers.peers[i].peer_id, selected_peer_id) == 0 &&
            peers.peers[i].address[0] && peers.peers[i].port != 0)
            return 0;
    }
    return -1;
}

static uint64_t input_share_now_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec < 0) return 0;
    return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

static int input_share_capture_activation_state(
    const continuity_input_capture_portal *portal,
    const continuity_input_ei_capture *capture) {
    if (!continuity_input_capture_portal_active(portal) ||
        !continuity_input_ei_capture_ready(capture) ||
        !continuity_input_ei_capture_active(capture))
        return 0;
    uint32_t activation_id = 0;
    if (continuity_input_capture_portal_activation_id(portal, &activation_id) &&
        !continuity_input_ei_capture_active_sequence_matches(capture, activation_id))
        return -1;
    return 1;
}

static int input_share_service_local(
    continuity_input_capture_portal *portal,
    continuity_input_ei_capture *capture, int network_fd, int timeout_ms,
    bool *portal_ended, bool *network_failed) {
    if (!portal || !capture || !portal_ended || !network_failed) return -1;
    *portal_ended = false;
    *network_failed = false;
    int bus_fd = continuity_input_capture_portal_bus_fd(portal);
    int bus_events = continuity_input_capture_portal_bus_events(portal);
    int ei_fd = continuity_input_ei_capture_fd(capture);
    if (bus_fd < 0 || bus_events < 0 || ei_fd < 0) return -1;
    struct pollfd descriptors[3] = {
        {.fd = bus_fd, .events = (short)bus_events, .revents = 0},
        {.fd = ei_fd, .events = POLLIN, .revents = 0},
        {.fd = network_fd, .events = network_fd >= 0 ? POLLIN : 0, .revents = 0},
    };
    nfds_t count = network_fd >= 0 ? 3U : 2U;
    int polled = poll(descriptors, count, timeout_ms);
    if (polled < 0) return errno == EINTR ? 0 : -1;

    if (descriptors[0].revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
    if (descriptors[0].revents & descriptors[0].events) {
        if (continuity_input_capture_portal_dispatch(portal) !=
            CONTINUITY_INPUT_CAPTURE_PORTAL_OK)
            return -1;
    }
    if (descriptors[1].revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
    if (descriptors[1].revents & POLLIN) {
        if (continuity_input_ei_capture_dispatch(capture) !=
            CONTINUITY_INPUT_CAPTURE_OK)
            return -1;
    }
    if (network_fd >= 0 && descriptors[2].revents != 0) {
        if (descriptors[2].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            *network_failed = true;
        } else if (descriptors[2].revents & POLLIN) {
            uint8_t unexpected = 0;
            ssize_t received = recv(network_fd, &unexpected, sizeof(unexpected),
                                    MSG_PEEK | MSG_DONTWAIT);
            if (received == 0 || received > 0 ||
                (received < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                 errno != EINTR))
                *network_failed = true;
        }
    }
    if (continuity_input_capture_portal_failed(portal) ||
        continuity_input_ei_capture_fd(capture) < 0)
        return -1;

    continuity_input_capture_portal_event event;
    while (continuity_input_capture_portal_pop(portal, &event)) {
        if (event.type == CONTINUITY_INPUT_CAPTURE_PORTAL_DEACTIVATED ||
            event.type == CONTINUITY_INPUT_CAPTURE_PORTAL_DISABLED ||
            event.type == CONTINUITY_INPUT_CAPTURE_PORTAL_CLOSED)
            *portal_ended = true;
    }
    return 0;
}

static void input_share_print_event(output_format format, const char *event,
                                    const char *peer_id, uint32_t lease_ms,
                                    const char *reason) {
    if (format == OUTPUT_TEXT) {
        if (strcmp(event, "ready") == 0)
            printf("input share ready with %s for %u ms\n", peer_id,
                   (unsigned)lease_ms);
        else
            printf("input share ended with %s: %s\n", peer_id,
                   reason ? reason : "unspecified");
        return;
    }
    fputs("{\"schema\":\"synapse.continuity.input-share/v1\",\"event\":", stdout);
    synapse_json_string(stdout, event);
    fputs(",\"peerId\":", stdout);
    synapse_json_string(stdout, peer_id);
    if (strcmp(event, "ready") == 0) {
        printf(",\"leaseMs\":%u}\n", (unsigned)lease_ms);
    } else {
        fputs(",\"reason\":", stdout);
        synapse_json_string(stdout, reason ? reason : "unspecified");
        puts("}");
    }
    fflush(stdout);
}

static int input_share_wait_capture_active(
    continuity_input_capture_portal *portal,
    continuity_input_ei_capture *capture) {
    while (!input_share_stop_requested) {
        if (continuity_input_capture_portal_failed(portal) ||
            continuity_input_ei_capture_fd(capture) < 0)
            return -1;
        int activation_state =
            input_share_capture_activation_state(portal, capture);
        if (activation_state > 0) return 0;
        if (activation_state < 0) return -1;
        bool portal_ended = false;
        bool network_failed = false;
        if (input_share_service_local(portal, capture, -1, 500,
                                      &portal_ended, &network_failed) != 0 ||
            portal_ended)
            return -1;
    }
    return 1;
}

static int input_share_heartbeat_if_due(continuity_input_source *source,
                                        uint64_t *heartbeat_at,
                                        const char **reason_out) {
    if (!source || !heartbeat_at || !reason_out) return -1;
    uint64_t now = input_share_now_ms();
    if (now == 0) {
        *reason_out = "clock-failed";
        return -1;
    }
    if (now < *heartbeat_at) return 0;
    continuity_input_session_result heartbeat =
        continuity_input_source_send_heartbeat(source);
    if (heartbeat == CONTINUITY_INPUT_SESSION_EXPIRED) {
        *reason_out = "lease-expired";
        return 1;
    }
    if (heartbeat != CONTINUITY_INPUT_SESSION_OK) {
        *reason_out = "heartbeat-failed";
        return -1;
    }
    now = input_share_now_ms();
    if (now == 0 || now > UINT64_MAX - 500U) {
        *reason_out = "clock-failed";
        return -1;
    }
    *heartbeat_at = now + 500U;
    return 0;
}

static int input_share_session_loop(
    continuity_input_source *source,
    continuity_input_capture_portal *portal,
    continuity_input_ei_capture *capture, const char **reason_out) {
    if (!source || !portal || !capture || !reason_out) return -1;
    *reason_out = "session-error";
    uint64_t heartbeat_at = input_share_now_ms();
    if (heartbeat_at == 0 || heartbeat_at > UINT64_MAX - 500U) return -1;
    heartbeat_at += 500U;

    while (!input_share_stop_requested) {
        int activation_state =
            input_share_capture_activation_state(portal, capture);
        if (activation_state != 1) {
            *reason_out = activation_state < 0
                ? "activation-sequence-mismatch" : "capture-ended";
            return activation_state < 0 ? -1 : 0;
        }
        uint64_t now = input_share_now_ms();
        if (now == 0) {
            *reason_out = "clock-failed";
            return -1;
        }
        int heartbeat_result = input_share_heartbeat_if_due(
            source, &heartbeat_at, reason_out);
        if (heartbeat_result != 0) return heartbeat_result > 0 ? 0 : -1;
        now = input_share_now_ms();
        if (now == 0) {
            *reason_out = "clock-failed";
            return -1;
        }
        uint64_t until_heartbeat = heartbeat_at > now ? heartbeat_at - now : 0U;
        int timeout_ms = until_heartbeat > 250U ? 250 : (int)until_heartbeat;
        bool portal_ended = false;
        bool network_failed = false;
        if (input_share_service_local(portal, capture,
                continuity_input_source_network_fd(source), timeout_ms,
                &portal_ended, &network_failed) != 0) {
            *reason_out = "capture-failed";
            return -1;
        }
        if (network_failed) {
            *reason_out = "peer-closed-or-protocol-error";
            return -1;
        }
        activation_state = input_share_capture_activation_state(portal, capture);
        if (portal_ended || activation_state != 1) {
            *reason_out = activation_state < 0
                ? "activation-sequence-mismatch" : "capture-ended";
            return activation_state < 0 ? -1 : 0;
        }
        continuity_input_capture_event event;
        while (continuity_input_ei_capture_pop(capture, &event)) {
            heartbeat_result = input_share_heartbeat_if_due(
                source, &heartbeat_at, reason_out);
            if (heartbeat_result != 0)
                return heartbeat_result > 0 ? 0 : -1;
            if (event.type == CONTINUITY_INPUT_CAPTURE_INPUT) {
                activation_state =
                    input_share_capture_activation_state(portal, capture);
                if (activation_state != 1) {
                    *reason_out = activation_state < 0
                        ? "activation-sequence-mismatch" : "capture-ended";
                    return activation_state < 0 ? -1 : 0;
                }
            }
            continuity_input_session_result sent =
                continuity_input_source_send_capture(source, &event);
            if (sent == CONTINUITY_INPUT_SESSION_EXPIRED) {
                *reason_out = "lease-expired";
                return 0;
            }
            if (sent != CONTINUITY_INPUT_SESSION_OK) {
                *reason_out = "input-send-failed";
                return -1;
            }
            if (event.type == CONTINUITY_INPUT_CAPTURE_STOPPED) {
                *reason_out = "capture-stopped";
                return 0;
            }
        }
    }
    *reason_out = "local-stop";
    return 0;
}

static int connect_direct_tcp_endpoint(const char *host, uint16_t port, int *fd_out) {
    if (!host || !host[0] || port == 0U || !fd_out) return -1;
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
    memset(&v4, 0, sizeof(v4));
    memset(&v6, 0, sizeof(v6));
    int fd = -1;
    if (inet_pton(AF_INET, host, &v4.sin_addr) == 1) {
        v4.sin_family = AF_INET;
        v4.sin_port = htons(port);
        fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0 || connect(fd, (struct sockaddr *)&v4, sizeof(v4)) != 0) {
            if (fd >= 0) close(fd);
            return -1;
        }
        *fd_out = fd;
        return 0;
    }
    if (inet_pton(AF_INET6, host, &v6.sin6_addr) == 1) {
        v6.sin6_family = AF_INET6;
        v6.sin6_port = htons(port);
        fd = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0 || connect(fd, (struct sockaddr *)&v6, sizeof(v6)) != 0) {
            if (fd >= 0) close(fd);
            return -1;
        }
        *fd_out = fd;
        return 0;
    }
    return -1;
}

static int input_share_run(const char *selected_peer_id,
                           continuity_input_capture_edge edge,
                           uint32_t lease_ms, output_format format,
                           const char *explicit_host, uint16_t explicit_port,
                           bool require_crypto) {
    if (!continuity_peer_id_valid(selected_peer_id)) {
        fputs("synapse-continuity: invalid selected peer ID\n", stderr);
        return 2;
    }
    char local_peer_id[CONTINUITY_PEER_ID_LEN] = {0};
    if (continuity_machine_identity(local_peer_id, sizeof(local_peer_id)) != 0 ||
        strcmp(local_peer_id, selected_peer_id) == 0) {
        fputs("synapse-continuity: selected peer ID must not be this machine's ID\n", stderr);
        return 2;
    }
    int exit_code = 2;
    int peer_fd = -1;
    continuity_input_capture_portal *portal = NULL;
    continuity_input_ei_capture *capture = NULL;
    continuity_input_source *source = NULL;
    struct sigaction action = {0};
    struct sigaction previous_int = {0};
    struct sigaction previous_term = {0};
    bool handlers_installed = false;
    bool ready_announced = false;
    const char *reason = "setup-failed";

    if (!(explicit_host && explicit_host[0] && explicit_port > 0U) &&
        input_share_peer_preflight(selected_peer_id) != 0) {
        fputs("synapse-continuity: selected peer is not currently discoverable or addressable\n", stderr);
        return 2;
    }
    action.sa_handler = input_share_signal;
    sigemptyset(&action.sa_mask);
    input_share_stop_requested = 0;
    if (sigaction(SIGINT, &action, &previous_int) != 0) {
        fputs("synapse-continuity: cannot install input-share signal handlers\n", stderr);
        goto cleanup;
    }
    if (sigaction(SIGTERM, &action, &previous_term) != 0) {
        (void)sigaction(SIGINT, &previous_int, NULL);
        fputs("synapse-continuity: cannot install input-share signal handlers\n", stderr);
        goto cleanup;
    }
    handlers_installed = true;

    continuity_input_capture_portal_result portal_result =
        CONTINUITY_INPUT_CAPTURE_PORTAL_FAILURE;
    portal = continuity_input_capture_portal_open(edge, &portal_result);
    if (!portal) {
        fprintf(stderr, "synapse-continuity: InputCapture portal did not authorize a local session (result=%u)\n",
                (unsigned)portal_result);
        reason = "portal-refused";
        goto cleanup;
    }
    int portal_fd = continuity_input_capture_portal_take_eis_fd(portal);
    if (portal_fd < 0) {
        fputs("synapse-continuity: InputCapture portal did not provide an EIS descriptor\n", stderr);
        reason = "portal-fd-missing";
        goto cleanup;
    }
    continuity_input_capture_result capture_result = CONTINUITY_INPUT_CAPTURE_FAILURE;
    capture = continuity_input_ei_capture_new(portal_fd, &capture_result);
    if (!capture) {
        fprintf(stderr, "synapse-continuity: cannot connect to portal EIS capture (result=%u)\n",
                (unsigned)capture_result);
        reason = "capture-unavailable";
        goto cleanup;
    }

    fputs("synapse-continuity: waiting for local InputCapture activation at the selected edge\n",
          stderr);
    int active = input_share_wait_capture_active(portal, capture);
    if (active != 0) {
        reason = active > 0 ? "local-stop" : "capture-not-ready";
        exit_code = active > 0 ? 0 : 2;
        goto cleanup;
    }

    char connect_reason[64] = {0};
    if (explicit_host && explicit_host[0] && explicit_port > 0U) {
        if (connect_direct_tcp_endpoint(explicit_host, explicit_port, &peer_fd) != 0) {
            snprintf(connect_reason, sizeof(connect_reason), "direct-connect-failed");
            fprintf(stderr, "synapse-continuity: cannot connect to %s:%u (%s)\n",
                    explicit_host, (unsigned)explicit_port, connect_reason);
            reason = "peer-unreachable";
            goto cleanup;
        }
    } else if (continuity_native_connect_to_peer(selected_peer_id, &peer_fd,
            NULL, 0, NULL, connect_reason, sizeof(connect_reason)) != 0) {
        fprintf(stderr, "synapse-continuity: cannot connect to selected peer (%s)\n",
                connect_reason[0] ? connect_reason : "connect-failed");
        reason = "peer-unreachable";
        goto cleanup;
    }
    bool portal_ended = false;
    bool network_failed = false;
    if (input_share_service_local(portal, capture, -1, 0, &portal_ended,
                                  &network_failed) != 0) {
        reason = "capture-failed-before-handshake";
        goto cleanup;
    }
    int activation_state = input_share_capture_activation_state(portal, capture);
    if (portal_ended || activation_state != 1) {
        reason = activation_state < 0
            ? "activation-sequence-mismatch-before-handshake"
            : "capture-ended-before-handshake";
        goto cleanup;
    }

    char declared_peer_id[CONTINUITY_PEER_ID_LEN] = {0};
    if (require_crypto) {
        char sdir[SYNAPSE_PATH_MAX] = {0};
        char stream_reason[64] = {0};
        int stream_fd = -1;
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
            continuity_crypto_input_stream_open_fd(peer_fd, sdir, selected_peer_id,
                                                   &stream_fd, declared_peer_id,
                                                   sizeof(declared_peer_id),
                                                   stream_reason, sizeof(stream_reason)) != 0) {
            fprintf(stderr, "synapse-continuity: encrypted SYC4 input stream refused (%s)\n",
                    stream_reason[0] ? stream_reason : "crypto-handshake-failed");
            reason = "handshake-refused";
            goto cleanup;
        }
        /* peer_fd is now owned by the detached SYC4 AEAD pump; replace with local stream_fd. */
        peer_fd = stream_fd;
    } else if (continuity_native_input_handshake_client(
            peer_fd, local_peer_id, selected_peer_id, declared_peer_id,
            sizeof(declared_peer_id)) != 0) {
        fprintf(stderr, "synapse-continuity: input/v1 handshake refused (%s)\n",
                continuity_native_peer_last_reason());
        reason = "handshake-refused";
        goto cleanup;
    }
    if (input_share_service_local(portal, capture, -1, 0, &portal_ended,
                                  &network_failed) != 0) {
        reason = "capture-failed-before-session";
        goto cleanup;
    }
    activation_state = input_share_capture_activation_state(portal, capture);
    if (portal_ended || activation_state != 1) {
        reason = activation_state < 0
            ? "activation-sequence-mismatch-before-session"
            : "capture-ended-before-session";
        goto cleanup;
    }

    continuity_input_session_result session_result = CONTINUITY_INPUT_SESSION_ARGUMENT;
    source = continuity_input_source_open(peer_fd, selected_peer_id,
        declared_peer_id, lease_ms, activation_state == 1,
        continuity_input_capture_portal_active(portal), &session_result);
    if (!source) {
        fprintf(stderr, "synapse-continuity: input session could not open (result=%u)\n",
                (unsigned)session_result);
        reason = "session-open-failed";
        goto cleanup;
    }
    if (continuity_input_source_wait_ready(source) !=
        CONTINUITY_INPUT_SESSION_OK) {
        fputs("synapse-continuity: selected peer did not accept the input lease\n", stderr);
        reason = "session-refused";
        goto cleanup;
    }
    input_share_print_event(format, "ready", selected_peer_id, lease_ms, NULL);
    ready_announced = true;
    if (input_share_service_local(portal, capture, -1, 0, &portal_ended,
                                  &network_failed) != 0) {
        reason = "capture-failed-after-ready";
        exit_code = 2;
        goto cleanup;
    }
    activation_state = input_share_capture_activation_state(portal, capture);
    if (portal_ended || activation_state != 1) {
        reason = activation_state < 0
            ? "activation-sequence-mismatch-after-ready"
            : "capture-ended-after-ready";
        exit_code = activation_state < 0 ? 2 : 0;
        goto cleanup;
    }

    exit_code = input_share_session_loop(source, portal, capture, &reason) == 0
        ? 0 : 2;

cleanup:
    if (source) {
        (void)continuity_input_source_stop(source);
        continuity_input_source_free(source);
    }
    if (portal && continuity_input_capture_portal_enabled(portal))
        (void)continuity_input_capture_portal_disable(portal);
    if (capture) continuity_input_ei_capture_free(capture);
    if (portal) continuity_input_capture_portal_close(portal);
    if (peer_fd >= 0) close(peer_fd);
    if (handlers_installed) {
        (void)sigaction(SIGINT, &previous_int, NULL);
        (void)sigaction(SIGTERM, &previous_term, NULL);
    }
    if (ready_announced)
        input_share_print_event(format, "ended", selected_peer_id, lease_ms,
                                reason);
    return exit_code;
}

/* --format is a machine contract: an unrecognised value must fail closed
 * instead of silently falling back to JSON, for every subcommand. */
static void enforce_format(int argc, char **argv) {
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--format") != 0) continue;
        if (i + 1 >= argc || (strcmp(argv[i + 1], "text") != 0 && strcmp(argv[i + 1], "json") != 0)) {
            fputs("synapse-continuity: --format accepts text or json\n", stderr);
            exit(2);
        }
    }
}

static int arg_index(int argc, char **argv, int start, const char *key) {
    for (int i = start; i < argc; i++)
        if (strcmp(argv[i], key) == 0) return i;
    return -1;
}

static output_format format_after(int argc, char **argv, int start) {
    int index = arg_index(argc, argv, start, "--format");
    if (index < 0) return OUTPUT_JSON;
    if (index + 1 >= argc) return OUTPUT_JSON;
    if (strcmp(argv[index + 1], "text") == 0) return OUTPUT_TEXT;
    return OUTPUT_JSON;
}

/* A pending-transfer token becomes a path component and a state key, so it is
 * validated against a conservative identifier charset before it is used. */
static bool token_ok(const char *token) {
    if (!token || !*token) return false;
    size_t len = strnlen(token, 64);
    if (len == 0 || len >= 64) return false;
    for (size_t i = 0; i < len; i++) {
        char ch = token[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.')) return false;
        if (ch == '.' && (i == 0 || token[i - 1] == '.' || (i + 1 < len && token[i + 1] == '.'))) return false;
    }
    return strncmp(token, "transfer-", 9) == 0;
}

/* A message token is its own namespace. The transfer validator above is not
 * widened: a dismissal token must never reach a transfer apply or save path,
 * so the two prefixes are checked by separate rules and the only shared part
 * is the character filter. */
static bool message_token_ok(const char *token) {
    if (!token || !*token) return false;
    size_t len = strnlen(token, 64);
    if (len == 0 || len >= 64) return false;
    for (size_t i = 0; i < len; i++) {
        char ch = token[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.')) return false;
        if (ch == '.' && (i == 0 || token[i - 1] == '.' || (i + 1 < len && token[i + 1] == '.'))) return false;
    }
    return strncmp(token, "message-", 8) == 0;
}

static int resolve_dial_target(int argc, char **argv, int start,
                               const char **peer_out, char *host_out, size_t host_cap,
                               uint16_t *port_out) {
    const char *peer = route_arg(argc, argv, start, "--peer");
    if (peer_out) *peer_out = peer;
    if (host_out && host_cap) host_out[0] = '\0';
    if (port_out) *port_out = 0;
    if (peer) {
        if (!continuity_peer_id_valid(peer)) return -1;
        return 0;
    }
    for (int k = start; k + 1 < argc; ++k) {
        if (argv[k][0] == '-') {
            if (strcmp(argv[k], "--format") == 0 || strcmp(argv[k], "--mime") == 0 ||
                strcmp(argv[k], "--file") == 0 || strcmp(argv[k], "--app") == 0 ||
                strcmp(argv[k], "--uri") == 0 || strcmp(argv[k], "--title") == 0 ||
                strcmp(argv[k], "--ttl") == 0 || strcmp(argv[k], "--note") == 0) {
                ++k;
            }
            continue;
        }
        unsigned long raw_p = strtoul(argv[k + 1], NULL, 10);
        if (raw_p == 0 || raw_p > 65535 || argv[k + 1][0] == '0') return -1;
        if (host_out && host_cap) snprintf(host_out, host_cap, "%s", argv[k]);
        if (port_out) *port_out = (uint16_t)raw_p;
        return 0;
    }
    return -1;
}

static int resolve_peer_for_crypto(const char *peer_id, char *host_out, size_t host_cap,
                                   uint16_t *port_out) {
    continuity_peer_discovery disc;
    if (continuity_peer_discover(&disc) == 0) {
        for (size_t i = 0; i < disc.count; ++i) {
            if (strcmp(disc.peers[i].peer_id, peer_id) == 0 &&
                disc.peers[i].address[0] && disc.peers[i].port > 0) {
                snprintf(host_out, host_cap, "%s", disc.peers[i].address);
                *port_out = disc.peers[i].port;
                return 0;
            }
        }
    }
    char sdir[SYNAPSE_PATH_MAX] = {0};
    if (continuity_trust_state_dir(sdir, sizeof(sdir)) == 0) {
        return load_peer_endpoint_json(sdir, peer_id, host_out, host_cap, port_out);
    }
    return -1;
}

static bool launch_xdg_open_safe(const char *uri) {
    if (!continuity_handoff_uri_valid(uri)) return false;
    if (strncmp(uri, "https://", 8) != 0 && strncmp(uri, "http://", 7) != 0) return false;
    if (access("/usr/bin/xdg-open", X_OK) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        char *const args[] = {(char *)"/usr/bin/xdg-open", (char *)uri, NULL};
        execv("/usr/bin/xdg-open", args);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool try_ring_sound_bell(void) {
    if (access("/usr/bin/canberra-gtk-play", X_OK) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        char *const args[] = {(char *)"/usr/bin/canberra-gtk-play",
                              (char *)"-i", (char *)"bell", NULL};
        execv("/usr/bin/canberra-gtk-play", args);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int print_message_copy(const char *id, size_t bytes, const char *actor,
                              output_format format) {
    if (format == OUTPUT_TEXT) {
        printf("Message %s copied to clipboard (%zu bytes retained; %s).\n", id, bytes, actor);
        return 0;
    }
    fputs("{\"schema\":\"synapse.continuity.message-copy/v1\",\"id\":", stdout);
    synapse_json_string(stdout, id);
    fputs(",\"copied\":true,\"retained\":true,\"mime\":", stdout);
    synapse_json_string(stdout, CLI_MIME_DEFAULT);
    printf(",\"bytes\":%zu,\"copiedBy\":", bytes);
    synapse_json_string(stdout, actor);
    fputs("}\n", stdout);
    return 0;
}

static int copy_message_command(const char *token, output_format format) {
    if (!message_token_ok(token)) {
        fputs("synapse-continuity: invalid message token\n", stderr);
        return 2;
    }
    char state_path[SYNAPSE_PATH_MAX];
    if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
        fputs("synapse-continuity: message copy cannot resolve state\n", stderr);
        return 2;
    }
    continuity_state state;
    if (continuity_state_load_or_init(&state, state_path) != 0) {
        fputs("synapse-continuity: message copy state load failed\n", stderr);
        return 2;
    }
    continuity_message message;
    if (continuity_state_find_message(&state, token, &message) != 0) {
        fputs("synapse-continuity: unknown message\n", stderr);
        return 2;
    }
    if (strcmp(message.kind, "text") != 0 && strcmp(message.kind, "url") != 0) {
        fputs("synapse-continuity: message kind is invalid\n", stderr);
        return 2;
    }
    size_t body_len = strnlen(message.body, sizeof(message.body));
    if (body_len == 0 || body_len > CONTINUITY_MESSAGE_BODY_MAX ||
        (message.bytes != 0 && message.bytes != (uint64_t)body_len)) {
        fputs("synapse-continuity: message body is invalid\n", stderr);
        return 2;
    }

    fprintf(stderr,
            "synapse-continuity: copy %s message %s (%zu bytes; trust %s) "
            "to the local clipboard? [y/N]: ",
            message.kind, token, body_len,
            message.trust[0] ? message.trust : "unattested");
    char answer[8];
    if (fgets(answer, sizeof(answer), stdin) == NULL) {
        fputs("synapse-continuity: consent unavailable\n", stderr);
        return 2;
    }
    if (answer[0] != 'y' && answer[0] != 'Y') {
        fputs("synapse-continuity: declined\n", stderr);
        return 2;
    }

    char socket_path[SYNAPSE_PATH_MAX];
    if (continuity_socket_path(socket_path, sizeof(socket_path)) == 0 &&
        continuity_socket_live(socket_path)) {
        char params[192];
        snprintf(params, sizeof(params), "{\"id\":\"%s\",\"consent\":\"confirmed\"}", token);
        char *response = malloc(1U * 1024U * 1024U);
        if (!response) {
            fputs("synapse-continuity: out of memory\n", stderr);
            return 2;
        }
        if (continuity_client_message(socket_path, "message.copy", params, -1, response,
                                      1U * 1024U * 1024U) != 0) {
            free(response);
            fputs("synapse-continuity: broker unavailable for message copy\n", stderr);
            return 2;
        }
        bool copied = false, retained = false;
        char schema[64] = {0}, response_id[64] = {0}, actor[32] = {0};
        char mime[96] = {0}, reason[64] = {0};
        size_t response_len = strlen(response);
        bool valid = continuity_msg_string((const uint8_t *)response, response_len,
                                           "schema", schema, sizeof(schema)) == 0 &&
                     strcmp(schema, "synapse.continuity.message-copy/v1") == 0 &&
                     continuity_msg_string((const uint8_t *)response, response_len,
                                           "id", response_id, sizeof(response_id)) == 0 &&
                     strcmp(response_id, token) == 0 &&
                     continuity_msg_bool((const uint8_t *)response, response_len,
                                         "copied", &copied) == 0 && copied &&
                     continuity_msg_bool((const uint8_t *)response, response_len,
                                         "retained", &retained) == 0 && retained &&
                     continuity_msg_string((const uint8_t *)response, response_len,
                                           "mime", mime, sizeof(mime)) == 0 &&
                     strcmp(mime, CLI_MIME_DEFAULT) == 0 &&
                     continuity_msg_string((const uint8_t *)response, response_len,
                                           "copiedBy", actor, sizeof(actor)) == 0 &&
                     strcmp(actor, "broker") == 0;
        if (!valid) {
            if (continuity_msg_string((const uint8_t *)response, strlen(response),
                                      "error", reason, sizeof(reason)) != 0 || !reason[0])
                snprintf(reason, sizeof(reason), "%s", "copy-refused");
            fprintf(stderr, "synapse-continuity: broker refused message copy: %s\n", reason);
            free(response);
            return 2;
        }
        free(response);
        return print_message_copy(token, body_len, "broker", format);
    }

    continuity_clipboard_status clipboard = {0};
    int rc = continuity_clipboard_write_bytes(CLI_MIME_DEFAULT, message.body, body_len,
                                              &clipboard);
    if (rc != 0 || !clipboard.ready || !clipboard.retained) {
        fprintf(stderr, "synapse-continuity: message copy failed reason=%s\n",
                clipboard.reason[0] ? clipboard.reason : "not-retained");
        return 2;
    }
    return print_message_copy(token, body_len, "direct", format);
}

static bool mime_ok(const char *mime) {
    /* One validator for both ends: what the CLI refuses, the peer transport
     * refuses too. */
    return continuity_mime_valid(mime);
}

static int load_payload(const char *path, int *fd_out, uint64_t *len_out) {
    struct stat info;
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) return -1;
    if (info.st_size == 0) return -1;
    return continuity_clipboard_load_file(path, fd_out, len_out);
}

/* Build a message document from a bounded body. The body never comes from
 * argv: a command-line argument is visible in /proc/<pid>/cmdline to any local
 * process and lands in the user's persistent shell history, which is exactly
 * the leak class the payload rule exists for. The caller names a file or
 * stdin, the same discipline as a file transfer. The title is a short
 * presentation label, not the payload, so it may be typed. */
static int message_body_read(const char *file, char *body, size_t cap, size_t *len_out) {
    if (!file || !body || !len_out || cap == 0) return -1;
    body[0] = '\0';
    int fd = 0;
    int close_fd = 0;
    if (strcmp(file, "-") == 0) {
        fd = STDIN_FILENO;
    } else {
        fd = open(file, O_RDONLY);
        if (fd < 0) return -1;
        close_fd = 1;
    }
    size_t len = 0;
    while (len < cap) {
        ssize_t n = read(fd, body + len, cap - len);
        if (n == 0) break;
        if (n < 0) {
            if (close_fd) close(fd);
            return -1;
        }
        len += (size_t)n;
    }
    if (close_fd) close(fd);
    if (len == 0 || len >= cap) return -1; /* empty or oversized: not a message */
    body[len] = '\0';
    /* Reject a body that cannot survive one line of presentation without
     * becoming a second record: NUL is impossible after the read bound, and
     * control characters other than tab and newline are hostile. */
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)body[i];
        if (ch == 0 || (ch < 0x20u && ch != '\n' && ch != '\t')) return -1;
    }
    *len_out = len;
    return 0;
}

/* Write a document to a private spool and return its path. The transport reads
 * a path, so anything that starts in memory has to land in a file first; it is
 * created with mode 0600 in the caller's runtime directory and removed by the
 * caller once the send is done. */
static int spool_write(const char *contents, char *path, size_t path_cap) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) dir = "/tmp";
    char tmpl[SYNAPSE_PATH_MAX];
    if (snprintf(tmpl, sizeof(tmpl), "%s/synapse-continuity-spool-XXXXXX", dir) >=
        (int)sizeof(tmpl))
        return -1;
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        unlink(tmpl);
        return -1;
    }
    FILE *stream = fdopen(fd, "w");
    if (!stream) {
        close(fd);
        unlink(tmpl);
        return -1;
    }
    /* Written as two statements on purpose: a || would short-circuit and skip
     * fclose when fputs failed, leaking the stream exactly when the error
     * path matters. */
    int write_failed = (fputs(contents, stream) == EOF);
    int close_failed = (fclose(stream) != 0);
    int rc = (write_failed || close_failed) ? -1 : 0;
    if (rc != 0) unlink(tmpl);
    if (path && path_cap) {
        if (snprintf(path, path_cap, "%s", tmpl) >= (int)path_cap) return -1;
    }
    return rc;
}

/* Write the message document to a private spool and return its path. The file
 * is created in the caller's runtime directory with mode 0600 and removed by
 * the caller after the send, because the transport reads a path. */
static int message_spool_write(const char *kind, const char *title, const char *body, char *path,
                               size_t path_cap) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) dir = "/tmp";
    char tmpl[SYNAPSE_PATH_MAX];
    if (snprintf(tmpl, sizeof(tmpl), "%s/synapse-continuity-msg-XXXXXX", dir) >= (int)sizeof(tmpl))
        return -1;
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        unlink(tmpl);
        return -1;
    }
    FILE *stream = fdopen(fd, "w");
    if (!stream) {
        close(fd);
        unlink(tmpl);
        return -1;
    }
    /* synapse_json_string writes the surrounding quotes itself, so a field is
     * emitted as key, colon, value with no quoting of our own: an extra quote
     * here made every body and title start with a stray character. */
    fputs("{\"kind\":\"", stream);
    fputs(kind, stream);
    fputs("\",\"title\":", stream);
    synapse_json_string(stream, title ? title : "");
    fputs(",\"body\":", stream);
    synapse_json_string(stream, body);
    fputs("}\n", stream);
    int close_failed = (fclose(stream) != 0);
    int rc = close_failed ? -1 : 0;
    if (rc != 0) unlink(tmpl);
    if (path && path_cap) {
        if (snprintf(path, path_cap, "%s", tmpl) >= (int)path_cap) return -1;
    }
    return rc;
}

static bool parse_u64_strict(const char *s, uint64_t *out) {
    if (!s || !*s || s[0] == '-' || s[0] == '+' || !out) return false;
    errno = 0;
    char *end = NULL;
    unsigned long long val = strtoull(s, &end, 10);
    if (errno != 0 || !end || *end != '\0') return false;
    *out = (uint64_t)val;
    return true;
}

static bool parse_bool_strict(const char *s, bool *out) {
    if (!s || !out) return false;
    if (strcmp(s, "true") == 0) { *out = true; return true; }
    if (strcmp(s, "false") == 0) { *out = false; return true; }
    return false;
}

int main(int argc, char **argv) {
    return cli_dispatch_command(argc, argv);
}

static volatile sig_atomic_t g_watch_stop = 0;
static void watch_sig_handler(int sig) {
    (void)sig;
    g_watch_stop = 1;
}

static int cli_dispatch_command(int argc, char **argv) {
    uint32_t mdns_major = synapse_mdns_api_major();
    if (mdns_major != SYNAPSE_MDNS_API_MAJOR) {
        fprintf(stderr, "synapse-continuity: unsupported libsynapse-mdns API major=%u (expected=1)\n",
                (unsigned)mdns_major);
        return 2;
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        printf("synapse-continuity %s\n", SYNAPSE_CONTINUITY_VERSION);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) {
        if (continuity_selftest() != 0) {
            fputs("synapse-continuity: self-test failed\n", stderr);
            return 2;
        }
        puts("{\"schema\":\"synapse.continuity.selftest/v1\",\"framing\":\"pass\",\"memfd\":\"pass\"}");
        return 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "help") == 0)) {
        continuity_usage(stdout);
        return 0;
    }
    if (argc < 2) {
        continuity_usage(stderr);
        return 2;
    }
    enforce_format(argc, argv);

    if (strcmp(argv[1], "daemon") == 0) {
        if (argc < 3) {
            fputs("synapse-continuity: daemon requires a command\n", stderr);
            return 2;
        }
        char path[SYNAPSE_PATH_MAX];
        if (continuity_socket_path(path, sizeof(path)) != 0) {
            fputs("synapse-continuity: cannot resolve daemon socket\n", stderr);
            return 2;
        }
        char *response = malloc(1U * 1024U * 1024U);
        if (!response) {
            fputs("synapse-continuity: out of memory\n", stderr);
            return 2;
        }
        /* A command may carry its parameters as a versioned envelope body:
         * `daemon <command> <params-json>`. Parameters are machine fields
         * (identifiers, consent, ports), never payload content, so passing
         * them here does not put payload bytes in argv. Without this form the
         * apply commands would be reachable only from the CLI's own paths. */
        const char *params = (argc >= 4) ? argv[3] : NULL;
        int rc = params ? continuity_client_message(path, argv[2], params, -1, response,
                                                     1U * 1024U * 1024U)
                        : continuity_client_request(path, argv[2], response, 1U * 1024U * 1024U);
        if (rc != 0) {
            free(response);
            fputs("synapse-continuity: daemon unavailable\n", stderr);
            return 2;
        }
        fputs(response, stdout);
        free(response);
        return 0;
    }

    if (strcmp(argv[1], "input") == 0) {
        if (argc >= 3 && strcmp(argv[2], "topology") == 0) {
            char sdir[SYNAPSE_PATH_MAX];
            if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0) {
                fputs("{\"error\":\"state-dir\"}\n", stderr);
                return 2;
            }
            const char *sub = (argc >= 4) ? argv[3] : "show";
            if (strcmp(sub, "show") == 0) {
                synapse_input_topology topo;
                synapse_input_topo_load(sdir, &topo);
                return synapse_input_topo_write_json(stdout, &topo) == 0 ? 0 : 2;
            }
            if (strcmp(sub, "place") == 0) {
                const char *peer = route_arg(argc, argv, 4, "--peer");
                const char *label = route_arg(argc, argv, 4, "--label");
                const char *edge_s = route_arg(argc, argv, 4, "--edge");
                const char *w_s = route_arg(argc, argv, 4, "--width");
                const char *h_s = route_arg(argc, argv, 4, "--height");
                const char *dpi_s = route_arg(argc, argv, 4, "--dpi");
                const char *layout = route_arg(argc, argv, 4, "--layout");
                synapse_topo_edge edge = SYNAPSE_TOPO_EDGE_RIGHT;
                if (!peer || !edge_s || !synapse_topo_edge_parse(edge_s, &edge)) {
                    fputs("{\"error\":\"invalid-arguments\"}\n", stderr);
                    return 2;
                }
                int32_t w = w_s ? (int32_t)strtol(w_s, NULL, 10) : 1920;
                int32_t h = h_s ? (int32_t)strtol(h_s, NULL, 10) : 1080;
                double dpi = dpi_s ? strtod(dpi_s, NULL) : 1.0;
                char reason[64] = "";
                if (synapse_input_topo_place_relative(sdir, peer, label, edge, w, h, dpi, layout,
                                                      (uint64_t)time(NULL), reason, sizeof(reason)) != 0) {
                    fprintf(stderr, "{\"error\":\"%s\"}\n", reason[0] ? reason : "place-failed");
                    return 2;
                }
                synapse_input_topology topo;
                synapse_input_topo_load(sdir, &topo);
                return synapse_input_topo_write_json(stdout, &topo) == 0 ? 0 : 2;
            }
            if (strcmp(sub, "remove-device") == 0) {
                const char *peer = route_arg(argc, argv, 4, "--peer");
                if (!peer || synapse_input_topo_remove_device(sdir, peer) != 0) {
                    fputs("{\"error\":\"not-found\"}\n", stderr);
                    return 2;
                }
                synapse_input_topology topo;
                synapse_input_topo_load(sdir, &topo);
                return synapse_input_topo_write_json(stdout, &topo) == 0 ? 0 : 2;
            }
            if (strcmp(sub, "set-hotkey") == 0) {
                const char *chord = route_arg(argc, argv, 4, "--chord");
                if (!chord || synapse_input_topo_set_hotkey(sdir, chord, (uint64_t)time(NULL)) != 0) {
                    fputs("{\"error\":\"invalid-hotkey\"}\n", stderr);
                    return 2;
                }
                synapse_input_topology topo;
                synapse_input_topo_load(sdir, &topo);
                return synapse_input_topo_write_json(stdout, &topo) == 0 ? 0 : 2;
            }
            if (strcmp(sub, "resolve") == 0) {
                const char *from = route_arg(argc, argv, 4, "--from");
                const char *edge_s = route_arg(argc, argv, 4, "--edge");
                const char *pos_s = route_arg(argc, argv, 4, "--pos");
                const char *drag = route_arg(argc, argv, 4, "--drag-file");
                synapse_topo_edge edge = SYNAPSE_TOPO_EDGE_RIGHT;
                if (!edge_s || !synapse_topo_edge_parse(edge_s, &edge)) {
                    fputs("{\"error\":\"invalid-edge\"}\n", stderr);
                    return 2;
                }
                double pos = pos_s ? strtod(pos_s, NULL) : 0.0;
                synapse_input_topology topo;
                synapse_input_topo_load(sdir, &topo);
                synapse_topo_crossing_result res;
                synapse_input_topo_resolve_crossing(&topo, from ? from : "local", edge, pos, &res);
                return synapse_input_topo_write_crossing_json(stdout, &res, drag) == 0 ? 0 : 2;
            }
            if (strcmp(sub, "emergency-return") == 0) {
                printf("{\"schema\":\"%s\",\"releasedAll\":true,\"state\":\"local\"}\n",
                       SYNAPSE_INPUT_TOPO_SCHEMA_V2);
                return 0;
            }
            fputs("{\"error\":\"unknown-topology-subcommand\"}\n", stderr);
            return 2;
        }
        if (argc < 3 || (strcmp(argv[2], "receive") != 0 &&
                         strcmp(argv[2], "share") != 0)) {
            fputs("synapse-continuity: input requires receive or share\n", stderr);
            return 2;
        }
        const char *selected_peer_id = route_arg(argc, argv, 3, "--peer");
        const char *lease_text = route_arg(argc, argv, 3, "--lease-ms");
        uint32_t lease_ms = 60000U;
        if (!selected_peer_id) {
            fputs("synapse-continuity: input command requires --peer\n", stderr);
            return 2;
        }
        if (lease_text && parse_input_lease(lease_text, &lease_ms) != 0) {
            fputs("synapse-continuity: --lease-ms must be 1000 through 300000\n", stderr);
            return 2;
        }
        if (strcmp(argv[2], "receive") == 0)
            return input_receive_run(selected_peer_id, lease_ms);
        const char *edge_text = route_arg(argc, argv, 3, "--edge");
        const char *host_text = route_arg(argc, argv, 3, "--host");
        const char *port_text = route_arg(argc, argv, 3, "--port");
        bool require_crypto = arg_index(argc, argv, 3, "--crypto") >= 0;
        uint16_t explicit_port = 0U;
        if (port_text) {
            long p = strtol(port_text, NULL, 10);
            if (p <= 0 || p > 65535) {
                fputs("synapse-continuity: --port must be 1 through 65535\n", stderr);
                return 2;
            }
            explicit_port = (uint16_t)p;
        }
        continuity_input_capture_edge edge;
        if (!edge_text || parse_input_edge(edge_text, &edge) != 0) {
            fputs("synapse-continuity: input share requires --edge left|right|top|bottom\n", stderr);
            return 2;
        }
        return input_share_run(selected_peer_id, edge, lease_ms,
                               format_after(argc, argv, 3),
                               host_text, explicit_port, require_crypto);
    }

    if (strcmp(argv[1], "route") == 0) {
        if (argc < 3) {
            fputs("synapse-continuity: route requires a subcommand\n", stderr);
            return 2;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) == 0) {
            continuity_route_set_state_path(state_path);
        } else {
            continuity_route_set_state_path(NULL);
        }
        if (strcmp(argv[2], "list") == 0) return continuity_print_routes_model(format_after(argc, argv, 3));
        if (strcmp(argv[2], "scenario") == 0) {
            continuity_route_report report;
            if (continuity_route_scenario(&report) != 0) {
                fputs("synapse-continuity: route scenario failed\n", stderr);
                return 2;
            }
            return continuity_print_route_scenario(&report, format_after(argc, argv, 3));
        }
        if (strcmp(argv[2], "plan") == 0) {
            const char *peer = route_arg(argc, argv, 3, "--peer");
            const char *capability = route_arg(argc, argv, 3, "--capability");
            const char *adapter = route_arg(argc, argv, 3, "--adapter");
            const char *direction = route_arg(argc, argv, 3, "--direction");
            bool origin = route_flag(argc, argv, 3, "--origin-proven");
            if (!peer || !capability || !adapter || !direction) {
                fputs("synapse-continuity: route plan requires --peer --capability --adapter --direction\n", stderr);
                return 2;
            }
            continuity_plan plan;
            if (continuity_route_plan(peer, capability, adapter, direction, origin, &plan) != 0) {
                fputs("synapse-continuity: invalid route plan\n", stderr);
                return 2;
            }
            return continuity_print_plan(&plan, format_after(argc, argv, 3));
        }
        if (strcmp(argv[2], "apply") == 0) {
            const char *plan_id = route_arg(argc, argv, 3, "--plan");
            const char *revision = route_arg(argc, argv, 3, "--revision");
            if (!plan_id || !revision) {
                fputs("synapse-continuity: route apply requires --plan --revision\n", stderr);
                return 2;
            }
            continuity_plan plan;
            if (continuity_route_apply(plan_id, (uint64_t)strtoull(revision, NULL, 10), &plan) != 0) {
                fputs("synapse-continuity: route apply failed (conflict, stale revision or missing plan)\n", stderr);
                return 2;
            }
            return continuity_print_plan(&plan, format_after(argc, argv, 3));
        }
        if (strcmp(argv[2], "rollback") == 0) {
            const char *plan_id = route_arg(argc, argv, 3, "--plan");
            if (!plan_id) {
                fputs("synapse-continuity: route rollback requires --plan\n", stderr);
                return 2;
            }
            if (continuity_route_rollback(plan_id) != 0) {
                fputs("synapse-continuity: route rollback failed\n", stderr);
                return 2;
            }
            puts("{\"schema\":\"synapse.continuity.rollback/v1\",\"ok\":true}");
            return 0;
        }
        fputs("synapse-continuity: unknown route subcommand\n", stderr);
        return 2;
    }

    if (strcmp(argv[1], "clipboard") == 0 && argc >= 3 && strcmp(argv[2], "loopback") == 0) {
        continuity_clipboard_loopback_report report;
        if (continuity_clipboard_loopback(&report) != 0) {
            fputs("synapse-continuity: clipboard loopback failed\n", stderr);
            return 2;
        }
        return continuity_print_clipboard_loopback(&report, format_after(argc, argv, 3));
    }
    if (strcmp(argv[1], "advertise") == 0) {
        const char *port_arg = route_arg(argc, argv, 2, "--port");
        const char *seconds_arg = route_arg(argc, argv, 2, "--seconds");
        uint16_t port = 0;
        if (port_arg) {
            unsigned long parsed = strtoul(port_arg, NULL, 10);
            if (parsed == 0 || parsed > 65535) {
                fputs("synapse-continuity: --port requires a real TCP port\n", stderr);
                return 2;
            }
            port = (uint16_t)parsed;
        }
        int seconds = seconds_arg ? (int)strtol(seconds_arg, NULL, 10) : 4;
        continuity_native_advertise_report report;
        if (continuity_native_advertise_port(&report, port) != 0) {
            fputs("synapse-continuity: advertise failed\n", stderr);
            return 2;
        }
        (void)seconds;
        return continuity_print_native_advertise(&report, format_after(argc, argv, 2));
    }
    if (argc >= 2 && strcmp(argv[1], "capabilities") == 0 &&
        ((argc >= 3 && (strcmp(argv[2], "registry") == 0 || strcmp(argv[2], "--v2") == 0)) ||
         arg_index(argc, argv, 2, "--v2") >= 0 || arg_index(argc, argv, 2, "--peer") >= 0)) {
        const char *sel_peer = route_arg(argc, argv, 2, "--peer");
        return run_capabilities_v2_cli(sel_peer, format_after(argc, argv, 2));
    }

    if (argc >= 2 && strcmp(argv[1], "snapshot") == 0) {
        const char *proc_name = route_arg(argc, argv, 2, "--process");
        const char *win_title = route_arg(argc, argv, 2, "--title");
        const char *sel_peer = route_arg(argc, argv, 2, "--peer");
        return emit_aggregated_snapshot_json(1ULL, proc_name, win_title, sel_peer);
    }

    if (argc >= 2 && strcmp(argv[1], "watch") == 0) {
        const char *proc_name = route_arg(argc, argv, 2, "--process");
        const char *win_title = route_arg(argc, argv, 2, "--title");
        const char *sel_peer = route_arg(argc, argv, 2, "--peer");
        const char *iv_str = route_arg(argc, argv, 2, "--interval-ms");
        const char *hb_str = route_arg(argc, argv, 2, "--heartbeat-ms");
        const char *max_ev_str = route_arg(argc, argv, 2, "--max-events");
        long iv_ms = iv_str ? strtol(iv_str, NULL, 10) : 400L;
        long hb_ms = hb_str ? strtol(hb_str, NULL, 10) : 5000L;
        long max_ev = max_ev_str ? strtol(max_ev_str, NULL, 10) : 0L;
        if (iv_ms < 100L) iv_ms = 100L;
        if (iv_ms > 10000L) iv_ms = 10000L;
        if (hb_ms < 500L) hb_ms = 500L;

        g_watch_stop = 0;
        struct sigaction sa = {0};
        sa.sa_handler = watch_sig_handler;
        (void)sigaction(SIGINT, &sa, NULL);
        (void)sigaction(SIGTERM, &sa, NULL);

        uint64_t seq = 1ULL;
        uint64_t prev_hash = hash_state_dir_files();
        (void)emit_aggregated_snapshot_json(seq, proc_name, win_title, sel_peer);
        long emitted = 1L;
        uint64_t last_hb_ms = now_epoch_ms();

        while (!g_watch_stop && (max_ev <= 0L || emitted < max_ev)) {
            struct pollfd pfd = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
            int pr = poll(&pfd, 1, (int)iv_ms);
            if (g_watch_stop) break;
            bool force_refresh = false;
            if (pr > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
                char cmd_buf[256] = {0};
                ssize_t nr = read(STDIN_FILENO, cmd_buf, sizeof(cmd_buf) - 1U);
                if (nr <= 0) {
                    if (pfd.revents & POLLHUP) break;
                } else if (strstr(cmd_buf, "quit") != NULL) {
                    break;
                } else if (strstr(cmd_buf, "refresh") != NULL) {
                    force_refresh = true;
                }
            }
            uint64_t cur_hash = hash_state_dir_files();
            if (force_refresh || cur_hash != prev_hash) {
                if (!force_refresh) {
                    /* Coalesce rapid multi-file atomic writes (80 ms debounce) */
                    struct timespec debounce = {.tv_sec = 0, .tv_nsec = 80000000L};
                    nanosleep(&debounce, NULL);
                    cur_hash = hash_state_dir_files();
                }
                prev_hash = cur_hash;
                ++seq;
                (void)emit_aggregated_snapshot_json(seq, proc_name, win_title, sel_peer);
                ++emitted;
                last_hb_ms = now_epoch_ms();
                continue;
            }
            uint64_t now_m = now_epoch_ms();
            if (now_m >= last_hb_ms + (uint64_t)hb_ms) {
                ++seq;
                printf("{\"schema\":\"synapse.continuity.watch-heartbeat/v1\",\"seq\":%llu,\"timestampMs\":%llu}\n",
                       (unsigned long long)seq, (unsigned long long)now_m);
                fflush(stdout);
                ++emitted;
                last_hb_ms = now_m;
            }
        }
        return 0;
    }

    if (strcmp(argv[1], "messages") == 0 && argc >= 2) {
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: messages failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: messages failed\n", stderr);
            return 2;
        }
        output_format format = format_after(argc, argv, 2);
        if (format == OUTPUT_TEXT) {
            printf("messages: %zu\n", state.message_count);
            for (size_t i = 0; i < state.message_count; i++) {
                /* The body is printed as received data on one line; a newline
                 * inside it would look like a new record to a human reader, so
                 * text output folds it. JSON keeps the exact string escaped. */
                printf("  %s %s %s", state.messages[i].id, state.messages[i].peer,
                       state.messages[i].kind);
                if (state.messages[i].title[0]) printf(" \"%s\"", state.messages[i].title);
                printf(" %llu bytes", (unsigned long long)state.messages[i].bytes);
                if (state.messages[i].notified_at)
                    printf(" notified %u", (unsigned)state.messages[i].notify_id);
                fputc('\n', stdout);
                for (const char *c = state.messages[i].body; *c; c++) {
                    if (*c == '\n') fputc(' ', stdout);
                    else fputc(*c, stdout);
                }
                fputc('\n', stdout);
            }
            return 0;
        }
        printf("{\"schema\":\"synapse.continuity.messages/v1\",\"count\":%zu,\"messages\":[",
               state.message_count);
        for (size_t i = 0; i < state.message_count; i++) {
            if (i) fputc(',', stdout);
            fputc('{', stdout);
            synapse_json_string(stdout, "id");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].id);
            fputc(',', stdout);
            /* The remote peer identifier is untrusted display data. */
            synapse_json_string(stdout, "peer");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].peer);
            fputc(',', stdout);
            synapse_json_string(stdout, "kind");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].kind);
            fputc(',', stdout);
            synapse_json_string(stdout, "title");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].title);
            fputc(',', stdout);
            synapse_json_string(stdout, "body");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].body);
            printf(",\"bytes\":%llu,", (unsigned long long)state.messages[i].bytes);
            printf("\"originProven\":%s,", state.messages[i].origin_proven ? "true" : "false");
            synapse_json_string(stdout, "trust");
            fputc(':', stdout);
            synapse_json_string(stdout, state.messages[i].trust[0] ? state.messages[i].trust : "unattested");
            printf(",\"notifiedAt\":%llu,\"notifyId\":%u",
                   (unsigned long long)state.messages[i].notified_at,
                   (unsigned)state.messages[i].notify_id);
            fputc('}', stdout);
        }
        printf("]}\n");
        return 0;
    }
    if (strcmp(argv[1], "message") == 0 && argc >= 4 && strcmp(argv[2], "copy") == 0) {
        output_format copy_fmt;
        if (continuity_parse_format(argc, argv, 4, &copy_fmt) != 0) {
            fputs("synapse-continuity: message copy accepts only [--format text|json]\n", stderr);
            return 2;
        }
        if (argc == 4) copy_fmt = OUTPUT_JSON;
        return copy_message_command(argv[3], copy_fmt);
    }
    if (strcmp(argv[1], "message") == 0 && argc >= 4 && strcmp(argv[2], "dismiss") == 0) {
        const char *token = argv[3];
        if (!message_token_ok(token)) {
            fputs("synapse-continuity: invalid message token\n", stderr);
            return 2;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: message dismiss failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: message dismiss load failed\n", stderr);
            return 2;
        }
        continuity_message msg;
        if (continuity_state_find_message(&state, token, &msg) != 0) {
            fprintf(stderr, "synapse-continuity: unknown message %s\n", token);
            return 2;
        }
        /* Dismissing destroys an inbox item the user may still want to read, so
         * it is consented like an apply. The body is shown, not summarised: an
         * operator cannot confirm the removal of something they cannot see. */
        fprintf(stderr,
                "synapse-continuity: dismiss %s message %s from %s (trust %s, origin proven %s)? [y/N]: ",
                msg.kind, token, msg.peer, msg.trust[0] ? msg.trust : "unattested",
                msg.origin_proven ? "yes" : "no");
        if (msg.body[0]) fprintf(stderr, "synapse-continuity: body: %s\n", msg.body);
        char answer[8];
        if (fgets(answer, sizeof(answer), stdin) == NULL) {
            fputs("synapse-continuity: consent unavailable\n", stderr);
            return 2;
        }
        if (answer[0] != 'y' && answer[0] != 'Y') {
            fputs("synapse-continuity: declined\n", stderr);
            return 2;
        }
        /* Same discipline as transfer accept: the broker owns the state
         * document, so a live broker that refuses is final and the direct path
         * is only for a session without a broker. */
        char sock_path[SYNAPSE_PATH_MAX];
        if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 &&
            continuity_socket_live(sock_path)) {
            char params[192];
            snprintf(params, sizeof(params), "{\"id\":\"%s\",\"consent\":\"confirmed\"}", token);
            char *resp = malloc(1U * 1024U * 1024U);
            if (!resp) {
                fputs("synapse-continuity: out of memory\n", stderr);
                return 2;
            }
            if (continuity_client_message(sock_path, "message.dismiss", params, -1, resp,
                                         1U * 1024U * 1024U) != 0) {
                free(resp);
                fputs("synapse-continuity: broker unavailable for message dismiss\n", stderr);
                return 2;
            }
            char dismissed_by[32];
            int ok = continuity_msg_string((const uint8_t *)resp, strlen(resp), "dismissedBy",
                                           dismissed_by, sizeof(dismissed_by)) == 0 &&
                     strcmp(dismissed_by, "broker") == 0;
            if (!ok) {
                char err[64];
                err[0] = '\0';
                if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "code", err,
                                         sizeof(err)) == 0 && err[0])
                    fprintf(stderr, "synapse-continuity: broker refused message dismiss: %s\n", err);
                else
                    fputs("synapse-continuity: broker refused message dismiss\n", stderr);
                free(resp);
                return 2;
            }
            output_format fmt_broker = OUTPUT_JSON;
            for (int k = 4; k < argc; k++)
                if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                    fmt_broker = OUTPUT_TEXT;
            if (fmt_broker == OUTPUT_TEXT) printf("message %s dismissed by broker\n", token);
            else printf("{\"schema\":\"synapse.continuity.message-dismiss/v1\",\"id\":\"%s\","
                        "\"dismissed\":true,\"dismissedBy\":\"broker\"}\n", token);
            free(resp);
            return 0;
        }
        if (continuity_state_remove_message(&state, token) != 0) {
            fputs("synapse-continuity: message dismiss remove failed\n", stderr);
            return 2;
        }
        if (continuity_state_save(&state, state_path) != 0) {
            fputs("synapse-continuity: message dismiss save failed\n", stderr);
            return 2;
        }
        output_format fmt_direct = OUTPUT_JSON;
        for (int k = 4; k < argc; k++)
            if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                fmt_direct = OUTPUT_TEXT;
        if (fmt_direct == OUTPUT_TEXT) printf("message %s dismissed\n", token);
        else printf("{\"schema\":\"synapse.continuity.message-dismiss/v1\",\"id\":\"%s\","
                    "\"dismissed\":true,\"dismissedBy\":\"direct\"}\n", token);
        return 0;
    }
    if (strcmp(argv[1], "transfer") == 0 && argc >= 3 && strcmp(argv[2], "pending") == 0) {
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: transfer pending failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: transfer pending failed\n", stderr);
            return 2;
        }
        output_format format = format_after(argc, argv, 3);
        if (format == OUTPUT_TEXT) {
            printf("transfers: %zu\n", state.transfer_count);
            for (size_t i = 0; i < state.transfer_count; i++) {
                printf("  %s %s %s %llu bytes",
                       state.transfers[i].id, state.transfers[i].peer,
                       state.transfers[i].mime, (unsigned long long)state.transfers[i].bytes);
                if (state.transfers[i].file_name[0])
                    printf(" (%s)", state.transfers[i].file_name);
                putchar('\n');
            }
            return 0;
        }
        printf("{\"schema\":\"synapse.continuity.transfers/v1\",\"count\":%zu,\"transfers\":[", state.transfer_count);
        for (size_t i = 0; i < state.transfer_count; i++) {
            if (i) fputc(',', stdout);
            fputc('{', stdout);
            synapse_json_string(stdout, "id");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].id);
            fputc(',', stdout);
            /* The remote peer identifier is untrusted display data. */
            synapse_json_string(stdout, "peer");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].peer);
            fputc(',', stdout);
            synapse_json_string(stdout, "mime");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].mime);
            printf(",\"bytes\":%llu,", (unsigned long long)state.transfers[i].bytes);
            synapse_json_string(stdout, "path");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].path);
            fputc(',', stdout);
            synapse_json_string(stdout, "fileName");
            fputc(':', stdout);
            if (state.transfers[i].file_name[0])
                synapse_json_string(stdout, state.transfers[i].file_name);
            else
                fputs("null", stdout);
            fputc(',', stdout);
            synapse_json_string(stdout, "sha256");
            fputc(':', stdout);
            if (state.transfers[i].sha256[0])
                synapse_json_string(stdout, state.transfers[i].sha256);
            else
                fputs("null", stdout);
            printf(",\"originProven\":%s,", state.transfers[i].origin_proven ? "true" : "false");
            synapse_json_string(stdout, "trust");
            fputc(':', stdout);
            synapse_json_string(stdout, state.transfers[i].trust[0] ? state.transfers[i].trust : "unattested");
            fputc('}', stdout);
        }
        printf("]}\n");
        return 0;
    }
    if (strcmp(argv[1], "transfer") == 0 && argc >= 4 && strcmp(argv[2], "accept") == 0) {
        const char *token = argv[3];
        if (!token_ok(token)) {
            fputs("synapse-continuity: invalid transfer token\n", stderr);
            return 2;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: transfer accept failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: transfer accept failed\n", stderr);
            return 2;
        }
        continuity_transfer trx;
        if (continuity_state_find_transfer(&state, token, &trx) != 0) {
            fprintf(stderr, "synapse-continuity: unknown transfer %s\n", token);
            return 2;
        }
        fprintf(stderr, "synapse-continuity: apply %llu-byte %s transfer %s from %s (trust %s, origin proven %s)? [y/N]: ",
                (unsigned long long)trx.bytes, trx.mime, token, trx.peer,
                trx.trust[0] ? trx.trust : "unattested", trx.origin_proven ? "yes" : "no");
        char answer[8];
        if (fgets(answer, sizeof(answer), stdin) == NULL) {
            fputs("synapse-continuity: consent unavailable\n", stderr);
            return 2;
        }
        if (answer[0] != 'y' && answer[0] != 'Y') {
            fputs("synapse-continuity: declined\n", stderr);
            return 2;
        }
        /* The broker owns the state document and the payload spool, so an
         * apply goes through it whenever it is running. Falling back to the
         * direct path after a broker failure would let a client bypass the
         * broker's retention gate, so a live broker that refuses is final. */
        char sock_path[SYNAPSE_PATH_MAX];
        if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 &&
            continuity_socket_live(sock_path)) {
            char params[192];
            snprintf(params, sizeof(params), "{\"id\":\"%s\",\"consent\":\"confirmed\"}", token);
            char *resp = malloc(1U * 1024U * 1024U);
            if (!resp) {
                fputs("synapse-continuity: out of memory\n", stderr);
                return 2;
            }
            if (continuity_client_message(sock_path, "transfer.accept", params, -1, resp,
                                         1U * 1024U * 1024U) != 0) {
                free(resp);
                fputs("synapse-continuity: broker unavailable for transfer accept\n", stderr);
                return 2;
            }
            char applied_by[32];
            if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "appliedBy",
                                      applied_by, sizeof(applied_by)) == 0 &&
                strcmp(applied_by, "broker") == 0) {
                output_format fmt = OUTPUT_JSON;
                for (int k = 4; k < argc; k++)
                    if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                        fmt = OUTPUT_TEXT;
                if (fmt == OUTPUT_TEXT) {
                    printf("transfer %s applied by broker (retained)\n", token);
                } else {
                    printf("{\"schema\":\"synapse.continuity.transfer-accept/v1\",\"id\":\"%s\","
                           "\"applied\":true,\"retained\":true,\"appliedBy\":\"broker\"}\n", token);
                }
                free(resp);
                return 0;
            }
            char reason[64];
            if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "error",
                                      reason, sizeof(reason)) == 0) {
                fprintf(stderr, "synapse-continuity: broker refused transfer accept: %s\n", reason);
            } else {
                fputs("synapse-continuity: broker refused transfer accept\n", stderr);
            }
            free(resp);
            return 2;
        }
        int pfd = -1;
        uint64_t len = 0;
        if (load_payload(trx.path, &pfd, &len) != 0) {
            fputs("synapse-continuity: transfer accept load failed\n", stderr);
            return 2;
        }
        continuity_clipboard_status status;
        if (continuity_clipboard_write(trx.mime, pfd, len, &status) != 0) {
            /* The payload stays untouched so the operator can retry or inspect
             * what failed; a rejected transfer is never consumed silently. */
            close(pfd);
            fputs("synapse-continuity: transfer accept apply failed\n", stderr);
            if (!status.reason[0]) snprintf(status.reason, sizeof(status.reason), "%s", "apply-failed");
            fprintf(stderr, "synapse-continuity: %s\n", status.reason);
            return 2;
        }
        if (!status.retained) {
            close(pfd);
            fputs("synapse-continuity: transfer accept not retained by the compositor\n", stderr);
            return 2;
        }
        close(pfd);
        if (continuity_state_remove_transfer(&state, token) != 0) {
            fputs("synapse-continuity: transfer accept remove failed\n", stderr);
            return 2;
        }
        if (continuity_state_save(&state, state_path) != 0) {
            fputs("synapse-continuity: transfer accept save failed\n", stderr);
            return 2;
        }
        unlink(trx.path);
        printf("{\"schema\":\"synapse.continuity.transfer-accept/v1\",\"id\":\"%s\",\"applied\":true,"
               "\"retained\":true,\"appliedBy\":\"direct\"}\n", token);
        return 0;
    }
    if (strcmp(argv[1], "transfer") == 0 && argc >= 4 && strcmp(argv[2], "save") == 0) {
        const char *token = argv[3];
        const char *dest = route_arg(argc, argv, 4, "--out");
        if (!token_ok(token)) {
            fputs("synapse-continuity: invalid transfer token\n", stderr);
            return 2;
        }
        if (!dest || !dest[0]) {
            fputs("synapse-continuity: transfer save requires --out <path>\n", stderr);
            return 2;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: transfer save failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: transfer save failed\n", stderr);
            return 2;
        }
        continuity_transfer trx;
        if (continuity_state_find_transfer(&state, token, &trx) != 0) {
            fprintf(stderr, "synapse-continuity: unknown transfer %s\n", token);
            return 2;
        }
        /* A captured file has no clipboard surface on the seat, so saving it to
         * disk is the honest destination. The operator still has to approve
         * writing bytes that arrived from an unattested peer. */
        fprintf(stderr,
                "synapse-continuity: save %llu-byte %s transfer %s from %s (trust %s, origin proven %s) to %s? [y/N]: ",
                (unsigned long long)trx.bytes, trx.mime, token, trx.peer,
                trx.trust[0] ? trx.trust : "unattested", trx.origin_proven ? "yes" : "no", dest);
        fflush(stderr);
        char answer[8];
        if (fgets(answer, sizeof(answer), stdin) == NULL) {
            fputs("synapse-continuity: consent unavailable\n", stderr);
            return 2;
        }
        if (answer[0] != 'y' && answer[0] != 'Y') {
            fputs("synapse-continuity: declined\n", stderr);
            return 2;
        }

        char sock_path[SYNAPSE_PATH_MAX];
        if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 && continuity_socket_live(sock_path)) {
            /* Same rule as accept: the broker owns the payload, so a live broker
             * answers and a refusal by it is final. */
            char escaped_dest[SYNAPSE_PATH_MAX * 2];
            size_t w = 0;
            for (const char *c = dest; *c && w + 2 < sizeof(escaped_dest); c++) {
                if (*c == '"' || *c == '\\') escaped_dest[w++] = '\\';
                escaped_dest[w++] = *c;
            }
            escaped_dest[w] = '\0';
            char params[SYNAPSE_PATH_MAX * 2 + 128];
            snprintf(params, sizeof(params), "{\"id\":\"%s\",\"consent\":\"confirmed\",\"path\":\"%s\"}",
                     token, escaped_dest);
            char *resp = malloc(1U * 1024U * 1024U);
            if (!resp) {
                fputs("synapse-continuity: out of memory\n", stderr);
                return 2;
            }
            if (continuity_client_message(sock_path, "transfer.save", params, -1, resp,
                                         1U * 1024U * 1024U) != 0) {
                free(resp);
                fputs("synapse-continuity: broker unavailable for transfer save\n", stderr);
                return 2;
            }
            bool saved = false;
            (void)continuity_msg_bool((const uint8_t *)resp, strlen(resp), "saved", &saved);
            if (saved) {
                output_format fmt = OUTPUT_JSON;
                for (int k = 4; k < argc; k++)
                    if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                        fmt = OUTPUT_TEXT;
                if (fmt == OUTPUT_TEXT) {
                    printf("transfer %s saved to %s by broker\n", token, dest);
                } else {
                    printf("{\"schema\":\"synapse.continuity.transfer-save/v1\",\"id\":\"%s\","
                           "\"saved\":true,\"bytes\":%llu,\"path\":",
                           token, (unsigned long long)trx.bytes);
                    synapse_json_string(stdout, dest);
                    printf(",\"savedBy\":\"broker\"}\n");
                }
                free(resp);
                return 0;
            }
            char reason[64];
            if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "error", reason,
                                      sizeof(reason)) == 0) {
                fprintf(stderr, "synapse-continuity: broker refused transfer save: %s\n", reason);
            } else {
                fputs("synapse-continuity: broker refused transfer save\n", stderr);
            }
            free(resp);
            return 2;
        }

        uint64_t written = 0;
        char reason[64];
        if (continuity_transfer_save(token, dest, &written, reason, sizeof(reason)) != 0) {
            fprintf(stderr, "synapse-continuity: transfer save failed: %s\n",
                    reason[0] ? reason : "save-failed");
            return 2;
        }
        printf("{\"schema\":\"synapse.continuity.transfer-save/v1\",\"id\":\"%s\","
               "\"saved\":true,\"bytes\":%llu,\"path\":",
               token, (unsigned long long)written);
        synapse_json_string(stdout, dest);
        printf(",\"savedBy\":\"direct\"}\n");
        return 0;
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "loopback") == 0) {
        continuity_native_transport_loopback_report report;
        if (continuity_native_transport_loopback(&report) != 0) {
            fputs("synapse-continuity: ntransport loopback failed\n", stderr);
            return 2;
        }
        return continuity_print_native_transport_loopback(&report, format_after(argc, argv, 3));
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "tcploopback") == 0) {
        continuity_native_transport_loopback_report report;
        if (continuity_native_transport_tcp_loopback(&report) != 0) {
            fputs("synapse-continuity: ntransport tcploopback failed\n", stderr);
            return 2;
        }
        return continuity_print_native_transport_tcp_loopback(&report, format_after(argc, argv, 3));
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "peerloop") == 0) {
        continuity_native_peer_loopback_report report;
        if (continuity_native_peer_loopback(&report) != 0) {
            fputs("synapse-continuity: ntransport peerloop failed\n", stderr);
            return 2;
        }
        return continuity_print_native_peer_loopback(&report, format_after(argc, argv, 3));
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "cryptoloop") == 0) {
        continuity_crypto_loopback_report report;
        int rc = continuity_crypto_loopback_run(&report);
        output_format fmt = format_after(argc, argv, 3);
        if (fmt == OUTPUT_TEXT) {
            printf("cryptoloop: handshake=%s trust=%s encrypted=%s sealed=%s content=%s tamper_rejected=%s unknown_rejected=%s revoked_rejected=%s sas=%s\n",
                   report.handshake_ok ? "true" : "false",
                   report.trust_verified ? "verified" : "unattested",
                   report.encrypted_ok ? "true" : "false",
                   report.sealed_ok ? "true" : "false",
                   report.content_ok ? "true" : "false",
                   report.tamper_rejected ? "true" : "false",
                   report.unknown_rejected ? "true" : "false",
                   report.revoked_rejected ? "true" : "false",
                   report.sas);
        } else {
            printf("{\"schema\":\"synapse.continuity.crypto-loopback/v1\",\"handshake\":%s,"
                   "\"trust\":\"%s\",\"originProven\":%s,\"encrypted\":%s,\"sealed\":%s,"
                   "\"content\":%s,\"tamperRejected\":%s,\"unknownRejected\":%s,"
                   "\"revokedRejected\":%s,\"remotePeerId\":\"%s\","
                   "\"remoteFingerprint\":\"%s\",\"sas\":\"%s\"}\n",
                   report.handshake_ok ? "true" : "false",
                   report.trust_verified ? "verified" : "unattested",
                   report.trust_verified ? "true" : "false",
                   report.encrypted_ok ? "true" : "false",
                   report.sealed_ok ? "true" : "false",
                   report.content_ok ? "true" : "false",
                   report.tamper_rejected ? "true" : "false",
                   report.unknown_rejected ? "true" : "false",
                   report.revoked_rejected ? "true" : "false",
                   report.remote_peer_id,
                   report.remote_fingerprint,
                   report.sas);
        }
        return rc == 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "identity") == 0) {
        char state_dir[SYNAPSE_PATH_MAX];
        continuity_identity_key id;
        if (continuity_trust_state_dir(state_dir, sizeof(state_dir)) != 0 ||
            continuity_trust_load_or_create_identity(state_dir, &id) != 0) {
            fputs("synapse-continuity: identity load failed\n", stderr);
            return 2;
        }
        output_format fmt = format_after(argc, argv, 2);
        if (fmt == OUTPUT_TEXT) {
            printf("peer_id: %s\npubkey: %s\nfingerprint: %s\n",
                   id.peer_id, id.pub_hex, id.fingerprint);
        } else {
            printf("{\"schema\":\"synapse.continuity.identity/v1\",\"peerId\":\"%s\","
                   "\"algorithm\":\"ed25519\",\"pubkeyHex\":\"%s\",\"fingerprint\":\"%s\"}\n",
                   id.peer_id, id.pub_hex, id.fingerprint);
        }
        continuity_trust_wipe_identity(&id);
        return 0;
    }
    if (strcmp(argv[1], "grants") == 0) {
        return run_grants_cli(argc, argv);
    }
    if (strcmp(argv[1], "agent") == 0 && argc >= 3) {
        const char *sub = argv[2];
        output_format fmt = format_after(argc, argv, 3);
        if (strcmp(sub, "integrations") == 0) {
            synapse_agent_integration items[SYNAPSE_AGENT_MAX_INTEGRATIONS];
            size_t count = synapse_agent_probe_integrations(items);
            return (fmt == OUTPUT_TEXT
                        ? synapse_agent_integrations_write_text(stdout, items, count)
                        : synapse_agent_integrations_write_json(stdout, items, count)) == 0 ? 0 : 2;
        }
        char state_dir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(state_dir, sizeof(state_dir)) != 0) {
            fputs("synapse-continuity: agent state dir failed\n", stderr);
            return 2;
        }
        uint64_t now = (uint64_t)time(NULL);
        if (strcmp(sub, "list") == 0) {
            synapse_agent_store store;
            if (synapse_agent_store_load(state_dir, &store) != 0) {
                fputs("synapse-continuity: agent store load failed\n", stderr);
                return 2;
            }
            return (fmt == OUTPUT_TEXT
                        ? synapse_agent_list_write_text(stdout, &store, now)
                        : synapse_agent_list_write_json(stdout, &store, now)) == 0 ? 0 : 2;
        }
        if (strcmp(sub, "stage-handoff") == 0) {
            const char *peer = route_arg(argc, argv, 3, "--peer");
            const char *agent_id = route_arg(argc, argv, 3, "--agent");
            const char *app_id = route_arg(argc, argv, 3, "--app");
            const char *uri = route_arg(argc, argv, 3, "--uri");
            const char *line_s = route_arg(argc, argv, 3, "--line");
            const char *col_s = route_arg(argc, argv, 3, "--column");
            const char *rev = route_arg(argc, argv, 3, "--revision");
            const char *summary = route_arg(argc, argv, 3, "--summary");
            const char *ttl_s = route_arg(argc, argv, 3, "--ttl");
            int64_t line = line_s ? strtoll(line_s, NULL, 10) : 0;
            int64_t col = col_s ? strtoll(col_s, NULL, 10) : 0;
            uint64_t ttl = ttl_s ? (uint64_t)strtoull(ttl_s, NULL, 10) : 900U;
            synapse_agent_proposal prop;
            char reason[64] = "";
            if (synapse_agent_stage_handoff(state_dir, peer, agent_id, app_id, uri,
                                            line, col, rev, summary, ttl, now,
                                            &prop, reason, sizeof(reason)) != 0) {
                if (fmt == OUTPUT_TEXT) {
                    fprintf(stderr, "synapse-continuity: agent stage-handoff refused (%s)\n",
                            reason[0] ? reason : "error");
                } else {
                    printf("{\"schema\":\"synapse.continuity.error/v1\",\"error\":\"%s\"}\n",
                           reason[0] ? reason : "stage-failed");
                }
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("staged proposal %s for %s (status=%s)\n", prop.id, prop.peer_id, prop.status);
                return 0;
            }
            return synapse_agent_proposal_write_json(stdout, &prop, now) == 0 ? 0 : 2;
        }
        if ((strcmp(sub, "approve") == 0 || strcmp(sub, "reject") == 0) && argc >= 4) {
            bool approve = (strcmp(sub, "approve") == 0);
            synapse_agent_proposal prop;
            char reason[64] = "";
            if (synapse_agent_decide(state_dir, argv[3], approve, now, &prop, reason, sizeof(reason)) != 0) {
                if (fmt == OUTPUT_TEXT) {
                    fprintf(stderr, "synapse-continuity: agent %s refused (%s)\n",
                            sub, reason[0] ? reason : "error");
                } else {
                    printf("{\"schema\":\"synapse.continuity.error/v1\",\"error\":\"%s\"}\n",
                           reason[0] ? reason : "decide-failed");
                }
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("proposal %s -> %s\n", prop.id, prop.status);
                return 0;
            }
            return synapse_agent_proposal_write_json(stdout, &prop, now) == 0 ? 0 : 2;
        }
        fputs("synapse-continuity: unknown agent subcommand\n", stderr);
        return 2;
    }
    if (strcmp(argv[1], "trust") == 0 && argc >= 3) {
        char state_dir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(state_dir, sizeof(state_dir)) != 0) {
            fputs("synapse-continuity: trust state dir failed\n", stderr);
            return 2;
        }
        const char *sub = argv[2];
        output_format fmt = format_after(argc, argv, 3);
        if (strcmp(sub, "list") == 0) {
            continuity_trust_store store;
            if (continuity_trust_store_load(state_dir, &store) != 0) {
                fputs("synapse-continuity: trust store load failed\n", stderr);
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("trusted peers: %zu\n", store.count);
                for (size_t i = 0; i < store.count; ++i) {
                    printf("  %s\t%s\t%s\t%s\n",
                           store.peers[i].peer_id,
                           store.peers[i].revoked ? "revoked" : "trusted",
                           store.peers[i].fingerprint,
                           store.peers[i].label);
                }
            } else {
                fputs("{\"schema\":\"synapse.continuity.trust-list/v1\",\"peers\":[", stdout);
                for (size_t i = 0; i < store.count; ++i) {
                    if (i > 0U) fputc(',', stdout);
                    fputs("{\"peerId\":", stdout);
                    synapse_json_string(stdout, store.peers[i].peer_id);
                    fputs(",\"pubkeyHex\":", stdout);
                    synapse_json_string(stdout, store.peers[i].pub_hex);
                    fputs(",\"fingerprint\":", stdout);
                    synapse_json_string(stdout, store.peers[i].fingerprint);
                    fputs(",\"label\":", stdout);
                    synapse_json_string(stdout, store.peers[i].label);
                    fprintf(stdout, ",\"status\":\"%s\",\"pairedAt\":%llu,\"revokedAt\":%llu}",
                            store.peers[i].revoked ? "revoked" : "trusted",
                            (unsigned long long)store.peers[i].paired_at,
                            (unsigned long long)store.peers[i].revoked_at);
                }
                fputs("]}\n", stdout);
            }
            return 0;
        }
        if (strcmp(sub, "invite") == 0 || strcmp(sub, "accept-uri") == 0) {
            return run_trust_invite_or_accept(state_dir, sub, argc, argv, fmt);
        }
        const char *peer_id = NULL, *pubkey = NULL, *label = "";
        for (int i = 3; i < argc; ++i) {
            if (strcmp(argv[i], "--peer") == 0 && i + 1 < argc) peer_id = argv[++i];
            else if (strcmp(argv[i], "--pubkey") == 0 && i + 1 < argc) pubkey = argv[++i];
            else if (strcmp(argv[i], "--label") == 0 && i + 1 < argc) label = argv[++i];
            else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
            else { fputs("synapse-continuity: invalid trust arguments\n", stderr); return 2; }
        }
        if (strcmp(sub, "sas") == 0) {
            uint8_t rpub[32];
            continuity_identity_key local_id;
            char sas[CONTINUITY_SAS_LEN];
            if (!peer_id || !continuity_peer_id_valid(peer_id) || !pubkey ||
                !continuity_hex_decode_32(pubkey, rpub) ||
                continuity_trust_load_or_create_identity(state_dir, &local_id) != 0 ||
                !continuity_trust_compute_sas(local_id.peer_id, local_id.pub, peer_id, rpub, sas)) {
                fputs("synapse-continuity: trust sas failed\n", stderr);
                return 2;
            }
            if (fmt == OUTPUT_TEXT) printf("sas: %s\n", sas);
            else printf("{\"schema\":\"synapse.continuity.trust-sas/v1\",\"localPeerId\":\"%s\","
                        "\"remotePeerId\":\"%s\",\"sas\":\"%s\"}\n",
                        local_id.peer_id, peer_id, sas);
            continuity_trust_wipe_identity(&local_id);
            return 0;
        }
        if (strcmp(sub, "add") == 0) {
            continuity_identity_key local_id;
            continuity_trusted_peer added;
            char sas[CONTINUITY_SAS_LEN];
            if (!peer_id || !pubkey ||
                continuity_trust_load_or_create_identity(state_dir, &local_id) != 0 ||
                continuity_trust_peer_add(state_dir, peer_id, pubkey, label, &added) != 0 ||
                !continuity_trust_compute_sas(local_id.peer_id, local_id.pub, added.peer_id, added.pub, sas)) {
                fputs("synapse-continuity: trust add rejected\n", stderr);
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("trusted %s (%s) sas=%s\n", added.peer_id, added.fingerprint, sas);
            } else {
                printf("{\"schema\":\"synapse.continuity.trust-mutation/v1\",\"action\":\"add\","
                       "\"status\":\"trusted\",\"peerId\":\"%s\",\"fingerprint\":\"%s\",\"sas\":\"%s\"}\n",
                       added.peer_id, added.fingerprint, sas);
            }
            (void)continuity_grants_init_peer_defaults(state_dir, added.peer_id, (uint64_t)time(NULL));
            continuity_trust_wipe_identity(&local_id);
            return 0;
        }
        if (strcmp(sub, "revoke") == 0) {
            if (!peer_id || continuity_trust_peer_revoke(state_dir, peer_id) != 0) {
                fputs("synapse-continuity: trust revoke failed\n", stderr);
                return 2;
            }
            (void)continuity_grants_revoke_all(state_dir, peer_id, (uint64_t)time(NULL));
            if (fmt == OUTPUT_TEXT) printf("revoked %s\n", peer_id);
            else printf("{\"schema\":\"synapse.continuity.trust-mutation/v1\",\"action\":\"revoke\","
                        "\"status\":\"revoked\",\"peerId\":\"%s\"}\n", peer_id);
            return 0;
        }
        fputs("synapse-continuity: unknown trust subcommand\n", stderr);
        return 2;
    }
    if (strcmp(argv[1], "handoff") == 0 && argc >= 3) {
        const char *hsub = argv[2];
        if (strcmp(hsub, "activities") == 0) {
            output_format fmt = format_after(argc, argv, 3);
            char sdir[SYNAPSE_PATH_MAX];
            if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0) return 2;
            synapse_activity_v2 items[SYNAPSE_ACTIVITY_MAX_RECORDS];
            size_t count = 0U;
            if (synapse_activity_load_all(sdir, items, &count) != 0) {
                fputs("synapse-continuity: activity store corrupt\n", stderr);
                return 2;
            }
            return (fmt == OUTPUT_JSON
                        ? synapse_activity_write_list_json(stdout, items, count, (uint64_t)time(NULL))
                        : synapse_activity_write_list_text(stdout, items, count, (uint64_t)time(NULL))) == 0 ? 0 : 2;
        }
        if (strcmp(hsub, "dismiss-v2") == 0 && argc >= 4) {
            const char *id = argv[3];
            output_format fmt = format_after(argc, argv, 4);
            char sdir[SYNAPSE_PATH_MAX], reason[64] = "";
            if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
                synapse_activity_remove(sdir, id, reason, sizeof(reason)) != 0) {
                if (fmt == OUTPUT_JSON) {
                    printf("{\"schema\":\"synapse.continuity.activity-dismiss/v2\",\"ok\":false,\"reason\":\"%s\"}\n",
                           reason[0] ? reason : "remove-failed");
                } else {
                    fprintf(stderr, "synapse-continuity: dismiss-v2 failed: %s\n", reason);
                }
                return 2;
            }
            if (fmt == OUTPUT_JSON) {
                printf("{\"schema\":\"synapse.continuity.activity-dismiss/v2\",\"ok\":true,\"id\":\"%s\"}\n", id);
            } else {
                printf("dismissed %s\n", id);
            }
            return 0;
        }
        if (strcmp(hsub, "handler") == 0 && argc >= 4) {
            const char *gsub = argv[3];
            output_format fmt = format_after(argc, argv, 4);
            char sdir[SYNAPSE_PATH_MAX];
            if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0) return 2;
            if (strcmp(gsub, "list") == 0) {
                synapse_activity_handler hs[SYNAPSE_ACTIVITY_MAX_HANDLERS];
                size_t count = 0U;
                if (synapse_activity_handler_load_all(sdir, hs, &count) != 0) return 2;
                return synapse_activity_handlers_write_json(stdout, hs, count) == 0 ? 0 : 2;
            }
            if (strcmp(gsub, "remove") == 0) {
                const char *app = opt_value_after(argc, argv, 4, "--app");
                if (!app || synapse_activity_handler_remove(sdir, app) != 0) return 2;
                printf("{\"schema\":\"synapse.continuity.activity-handler-remove/v1\",\"removed\":true}\n");
                return 0;
            }
            if (strcmp(gsub, "register") == 0) {
                synapse_activity_handler h;
                memset(&h, 0, sizeof(h));
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--app") == 0 && i + 1 < argc) snprintf(h.app_id, sizeof(h.app_id), "%s", argv[++i]);
                    else if (strcmp(argv[i], "--family") == 0 && i + 1 < argc) {
                        if (!synapse_activity_family_parse(argv[++i], &h.family)) return 2;
                        h.match_family = true;
                    } else if (strcmp(argv[i], "--exec") == 0 && i + 1 < argc) snprintf(h.executable, sizeof(h.executable), "%s", argv[++i]);
                    else if (strcmp(argv[i], "--workspace-root") == 0 && i + 1 < argc) snprintf(h.workspace_root, sizeof(h.workspace_root), "%s", argv[++i]);
                    else if (strcmp(argv[i], "--arg") == 0 && i + 1 < argc) {
                        if (h.arg_count >= SYNAPSE_ACTIVITY_MAX_ARGS) return 2;
                        snprintf(h.args[h.arg_count++], sizeof(h.args[0]), "%s", argv[++i]);
                    } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid handler arguments\n", stderr); return 2; }
                }
                char reason[64] = "";
                if (synapse_activity_handler_register(sdir, &h, reason, sizeof(reason)) != 0) {
                    fprintf(stderr, "synapse-continuity: handler register failed: %s\n", reason);
                    return 2;
                }
                if (fmt == OUTPUT_JSON) {
                    printf("{\"schema\":\"synapse.continuity.activity-handler-register/v1\",\"status\":\"%s\",\"appId\":\"%s\"}\n",
                           reason, h.app_id);
                } else {
                    printf("handler %s: %s\n", h.app_id, reason);
                }
                return 0;
            }
            return 2;
        }
        if (strcmp(hsub, "resume") == 0 && argc >= 4) {
            const char *id = argv[3];
            const char *local_file = NULL;
            synapse_conflict_policy policy = SYNAPSE_CONFLICT_POLICY_ABORT;
            bool dry_run = false, do_launch = false, assume_yes = false;
            output_format fmt = format_after(argc, argv, 4);
            for (int i = 4; i < argc; ++i) {
                if (strcmp(argv[i], "--local-file") == 0 && i + 1 < argc) local_file = argv[++i];
                else if (strcmp(argv[i], "--on-conflict") == 0 && i + 1 < argc) {
                    if (!synapse_conflict_policy_parse(argv[++i], &policy)) {
                        fputs("synapse-continuity: invalid --on-conflict policy\n", stderr);
                        return 2;
                    }
                } else if (strcmp(argv[i], "--dry-run") == 0) dry_run = true;
                else if (strcmp(argv[i], "--launch") == 0) do_launch = true;
                else if (strcmp(argv[i], "--yes") == 0) assume_yes = true;
                else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid resume arguments\n", stderr); return 2; }
            }
            char sdir[SYNAPSE_PATH_MAX];
            synapse_activity_v2 item;
            if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
                synapse_activity_find(sdir, id, &item) != 0) {
                fprintf(stderr, "synapse-continuity: unknown activity %s\n", id);
                return 2;
            }
            if ((uint64_t)time(NULL) >= item.expires_at) {
                fputs("synapse-continuity: activity expired\n", stderr);
                return 2;
            }
            synapse_activity_resume_plan plan;
            if (synapse_activity_plan_resume(sdir, &item, local_file, policy, &plan) != 0) {
                return 2;
            }
            if (dry_run || plan.requires_resolution) {
                (void)synapse_activity_resume_plan_write_json(stdout, &item, &plan, false, false);
                return plan.requires_resolution ? 2 : 0;
            }
            if (!assume_yes) {
                fprintf(stderr, "synapse-continuity: resume activity %s (app %s, conflict=%s)? [y/N]: ",
                        item.id, item.app_id, synapse_conflict_status_name(plan.conflict_status));
                char ans[8];
                if (!fgets(ans, sizeof(ans), stdin) || (ans[0] != 'y' && ans[0] != 'Y')) {
                    fputs("synapse-continuity: declined\n", stderr);
                    return 2;
                }
            }
            bool launched = false;
            if (do_launch && plan.can_launch) {
                launched = (synapse_activity_execute_plan(&plan) == 0);
            }
            bool consumed = false;
            if (!plan.keep_pending) {
                char r[64] = "";
                consumed = (synapse_activity_remove(sdir, id, r, sizeof(r)) == 0);
            }
            (void)fmt;
            (void)synapse_activity_resume_plan_write_json(stdout, &item, &plan, consumed, launched);
            return 0;
        }
        if (strcmp(hsub, "publish") == 0) {
            synapse_activity_v2 item;
            memset(&item, 0, sizeof(item));
            item.ttl_seconds = SYNAPSE_ACTIVITY_TTL_DEFAULT_SEC;
            item.open_mode = SYNAPSE_OPEN_MODE_EDIT;
            const char *peer_id = NULL, *host = NULL, *local_file = NULL;
            uint64_t port = 0U;
            bool use_crypto = false;
            output_format fmt = format_after(argc, argv, 3);
            for (int i = 3; i < argc; ++i) {
                if (strcmp(argv[i], "--peer") == 0 && i + 1 < argc) peer_id = argv[++i];
                else if (strcmp(argv[i], "--crypto") == 0) use_crypto = true;
                else if (strcmp(argv[i], "--app") == 0 && i + 1 < argc) snprintf(item.app_id, sizeof(item.app_id), "%s", argv[++i]);
                else if (strcmp(argv[i], "--family") == 0 && i + 1 < argc) {
                    if (!synapse_activity_family_parse(argv[++i], &item.family)) return 2;
                } else if (strcmp(argv[i], "--resource") == 0 && i + 1 < argc) snprintf(item.resource_id, sizeof(item.resource_id), "%s", argv[++i]);
                else if (strcmp(argv[i], "--uri") == 0 && i + 1 < argc) snprintf(item.uri, sizeof(item.uri), "%s", argv[++i]);
                else if (strcmp(argv[i], "--relative-path") == 0 && i + 1 < argc) snprintf(item.relative_path, sizeof(item.relative_path), "%s", argv[++i]);
                else if (strcmp(argv[i], "--local-file") == 0 && i + 1 < argc) local_file = argv[++i];
                else if (strcmp(argv[i], "--revision") == 0 && i + 1 < argc) snprintf(item.document_revision, sizeof(item.document_revision), "%s", argv[++i]);
                else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) snprintf(item.title, sizeof(item.title), "%s", argv[++i]);
                else if (strcmp(argv[i], "--page") == 0 && i + 1 < argc) item.page = (int32_t)strtol(argv[++i], NULL, 10);
                else if (strcmp(argv[i], "--line") == 0 && i + 1 < argc) item.cursor_line = (int32_t)strtol(argv[++i], NULL, 10);
                else if (strcmp(argv[i], "--col") == 0 && i + 1 < argc) item.cursor_column = (int32_t)strtol(argv[++i], NULL, 10);
                else if (strcmp(argv[i], "--sel") == 0 && i + 1 < argc) {
                    int sl = 0, sc = 0, el = 0, ec = 0;
                    if (sscanf(argv[++i], "%d:%d-%d:%d", &sl, &sc, &el, &ec) == 4) {
                        item.selection_start_line = sl; item.selection_start_col = sc;
                        item.selection_end_line = el; item.selection_end_col = ec;
                    }
                } else if (strcmp(argv[i], "--pos-ms") == 0 && i + 1 < argc) item.playback_position_ms = (int64_t)strtoll(argv[++i], NULL, 10);
                else if (strcmp(argv[i], "--open-mode") == 0 && i + 1 < argc) {
                    if (!synapse_activity_open_mode_parse(argv[++i], &item.open_mode)) return 2;
                } else if (strcmp(argv[i], "--state-json") == 0 && i + 1 < argc) snprintf(item.logical_state_json, sizeof(item.logical_state_json), "%s", argv[++i]);
                else if (strcmp(argv[i], "--ttl") == 0 && i + 1 < argc) {
                    uint64_t tv = 0U;
                    if (!parse_u64_strict(argv[++i], &tv)) return 2;
                    item.ttl_seconds = (uint32_t)tv;
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else if (!host) host = argv[i];
                else if (port == 0U && parse_u64_strict(argv[i], &port)) { /* ok */ }
                else { fputs("synapse-continuity: invalid publish arguments\n", stderr); return 2; }
            }
            if (!peer_id && (!host || port == 0U || port > 65535U)) {
                fputs("synapse-continuity: handoff publish requires --peer <id> or <host> <port>\n", stderr);
                return 2;
            }
            if (local_file && !item.document_revision[0]) {
                if (synapse_activity_hash_file_sha256(local_file, item.document_revision) != 0) {
                    fputs("synapse-continuity: failed to hash --local-file\n", stderr);
                    return 2;
                }
            }
            uint64_t now = (uint64_t)time(NULL);
            item.created_at = now;
            item.expires_at = now + item.ttl_seconds;
            char doc_buf[SYNAPSE_ACTIVITY_DOC_MAX];
            if (synapse_activity_to_wire_json(&item, doc_buf, sizeof(doc_buf)) != 0) {
                fputs("synapse-continuity: invalid activity v2 payload\n", stderr);
                return 2;
            }
            int pfd = -1;
            uint64_t plen = 0U;
            char sha256[CONTINUITY_SHA256_HEX_LEN] = "";
            if (continuity_clipboard_payload_create(doc_buf, strlen(doc_buf), &pfd, &plen) != 0 ||
                continuity_fd_sha256_hex(pfd, plen, sha256) != 0) {
                if (pfd >= 0) close(pfd);
                fputs("synapse-continuity: activity payload descriptor failed\n", stderr);
                return 2;
            }
            if (use_crypto) {
                char chost[256] = "";
                uint16_t cport = (uint16_t)port;
                if (host) snprintf(chost, sizeof(chost), "%s", host);
                if (peer_id && resolve_peer_for_crypto(peer_id, chost, sizeof(chost), &cport) != 0) {
                    close(pfd);
                    fputs("synapse-continuity: handoff publish --crypto could not resolve peer\n", stderr);
                    return 2;
                }
                char sdir[SYNAPSE_PATH_MAX], rpeer[CONTINUITY_PEER_ID_LEN] = "";
                char rfp[CONTINUITY_FINGERPRINT_LEN] = "", reason[64] = "";
                uint64_t sent_bytes = 0U;
                int crc = (continuity_trust_state_dir(sdir, sizeof(sdir)) == 0)
                              ? continuity_crypto_client_send_fd(chost, cport, sdir, pfd, plen,
                                                                 SYNAPSE_ACTIVITY_MIME_V2, NULL, sha256,
                                                                 true, rpeer, sizeof(rpeer),
                                                                 rfp, sizeof(rfp), &sent_bytes,
                                                                 reason, sizeof(reason))
                              : -1;
                close(pfd);
                if (crc != 0) {
                    fprintf(stderr, "synapse-continuity: activity publish rejected reason=%s\n",
                            reason[0] ? reason : "send-failed");
                    return 2;
                }
                (void)fmt;
                fputs("{\"schema\":\"synapse.continuity.activity-publish/v2\",\"sent\":true,"
                      "\"encrypted\":true,\"trust\":\"verified\",\"appId\":", stdout);
                synapse_json_string(stdout, item.app_id);
                fputs(",\"family\":", stdout);
                synapse_json_string(stdout, synapse_activity_family_name(item.family));
                fputs(",\"resourceId\":", stdout);
                synapse_json_string(stdout, item.resource_id);
                fputs(",\"documentRevision\":", stdout);
                synapse_json_string(stdout, item.document_revision);
                printf(",\"bytes\":%llu}\n", (unsigned long long)sent_bytes);
                return 0;
            }
            char target[CONTINUITY_ADDR_LEN] = "";
            uint16_t dialed_port = (uint16_t)port;
            char reason[64] = "";
            int rc = peer_id
                         ? continuity_native_send_fd_to_peer(peer_id, pfd, plen,
                                                             SYNAPSE_ACTIVITY_MIME_V2, NULL, sha256,
                                                             target, sizeof(target), &dialed_port,
                                                             reason, sizeof(reason))
                         : continuity_native_client_send_fd(host, (uint16_t)port, NULL, pfd, plen,
                                                            SYNAPSE_ACTIVITY_MIME_V2, NULL, sha256);
            close(pfd);
            if (rc != 0) return 2;
            fputs("{\"schema\":\"synapse.continuity.activity-publish/v2\",\"sent\":true,"
                  "\"encrypted\":false,\"trust\":\"unattested\",\"appId\":", stdout);
            synapse_json_string(stdout, item.app_id);
            fputs(",\"family\":", stdout);
            synapse_json_string(stdout, synapse_activity_family_name(item.family));
            fputs(",\"documentRevision\":", stdout);
            synapse_json_string(stdout, item.document_revision);
            printf(",\"bytes\":%llu}\n", (unsigned long long)plen);
            return 0;
        }
        if (strcmp(hsub, "build") == 0) {
            const char *app_id = NULL, *uri = NULL, *title = "";
            uint64_t ttl_val = 0;
            bool has_ttl = false;
            for (int i = 3; i < argc; ++i) {
                if (strcmp(argv[i], "--app") == 0 && i + 1 < argc) app_id = argv[++i];
                else if (strcmp(argv[i], "--uri") == 0 && i + 1 < argc) uri = argv[++i];
                else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) title = argv[++i];
                else if (strcmp(argv[i], "--ttl") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &ttl_val)) {
                        fputs("synapse-continuity: invalid --ttl\n", stderr);
                        return 2;
                    }
                    has_ttl = true;
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid handoff arguments\n", stderr); return 2; }
            }
            char doc_buf[CONTINUITY_HANDOFF_DOC_MAX];
            int brc = (!app_id || !uri)
                          ? -1
                          : (has_ttl
                                 ? continuity_handoff_build_live_json(app_id, uri, title,
                                                                      (uint32_t)ttl_val, 0U,
                                                                      doc_buf, sizeof(doc_buf))
                                 : continuity_handoff_build_json(app_id, uri, title,
                                                                 doc_buf, sizeof(doc_buf)));
            if (brc != 0) {
                fputs("synapse-continuity: invalid handoff payload or unsafe URI scheme\n", stderr);
                return 2;
            }
            printf("%s\n", doc_buf);
            return 0;
        }
        if (strcmp(hsub, "send") == 0) {
            const char *peer_id = NULL;
            char host[CONTINUITY_ADDR_LEN] = "";
            uint16_t port = 0;
            if (resolve_dial_target(argc, argv, 3, &peer_id, host, sizeof(host), &port) != 0) {
                fputs("synapse-continuity: handoff send requires --peer <id> or <host> <port>\n",
                      stderr);
                return 2;
            }
            const char *app_id = route_arg(argc, argv, 3, "--app");
            const char *uri = route_arg(argc, argv, 3, "--uri");
            const char *title = route_arg(argc, argv, 3, "--title");
            const char *ttl_arg = route_arg(argc, argv, 3, "--ttl");
            uint64_t ttl_sec = CONTINUITY_HANDOFF_TTL_DEFAULT_SEC;
            if (ttl_arg && (!parse_u64_strict(ttl_arg, &ttl_sec) ||
                            ttl_sec < CONTINUITY_HANDOFF_TTL_MIN_SEC ||
                            ttl_sec > CONTINUITY_HANDOFF_TTL_MAX_SEC)) {
                fputs("synapse-continuity: handoff --ttl must be 30 through 3600\n", stderr);
                return 2;
            }
            char doc_buf[CONTINUITY_HANDOFF_DOC_MAX];
            if (!app_id || !uri ||
                continuity_handoff_build_live_json(app_id, uri, title ? title : "",
                                                   (uint32_t)ttl_sec, (uint64_t)time(NULL),
                                                   doc_buf, sizeof(doc_buf)) != 0) {
                fputs("synapse-continuity: invalid handoff payload or unsafe URI scheme\n", stderr);
                return 2;
            }
            int pfd = -1;
            uint64_t plen = 0;
            char sha256[CONTINUITY_SHA256_HEX_LEN] = "";
            if (continuity_clipboard_payload_create(doc_buf, strlen(doc_buf), &pfd, &plen) != 0 ||
                continuity_fd_sha256_hex(pfd, plen, sha256) != 0) {
                if (pfd >= 0) close(pfd);
                fputs("synapse-continuity: handoff payload descriptor failed\n", stderr);
                return 2;
            }
            bool use_crypto = route_flag(argc, argv, 3, "--crypto");
            output_format fmt = format_after(argc, argv, 3);
            if (use_crypto) {
                if (peer_id && resolve_peer_for_crypto(peer_id, host, sizeof(host), &port) != 0) {
                    close(pfd);
                    fputs("synapse-continuity: handoff send --crypto could not resolve peer\n", stderr);
                    return 2;
                }
                char sdir[SYNAPSE_PATH_MAX];
                char rpeer[64] = "";
                char rfp[CONTINUITY_FINGERPRINT_LEN] = "";
                char reason[64] = "";
                uint64_t sent_bytes = 0;
                int rc = (continuity_trust_state_dir(sdir, sizeof(sdir)) == 0)
                             ? continuity_crypto_client_send_fd(host, port, sdir, pfd, plen,
                                                                CONTINUITY_HANDOFF_MIME, NULL, sha256,
                                                                true, rpeer, sizeof(rpeer),
                                                                rfp, sizeof(rfp), &sent_bytes,
                                                                reason, sizeof(reason))
                             : -1;
                close(pfd);
                if (rc != 0) {
                    fprintf(stderr, "synapse-continuity: encrypted handoff send rejected reason=%s\n",
                            reason[0] ? reason : "send-failed");
                    return 2;
                }
                if (fmt == OUTPUT_TEXT) {
                    printf("encrypted handoff send ok: peer=%s app=%s ttl=%llus trust=verified\n",
                           rpeer, app_id, (unsigned long long)ttl_sec);
                } else {
                    fputs("{\"schema\":\"synapse.continuity.handoff-send/v1\",\"sent\":true,"
                          "\"encrypted\":true,\"trust\":\"verified\",\"originProven\":true,"
                          "\"remotePeerId\":", stdout);
                    synapse_json_string(stdout, rpeer);
                    fputs(",\"appId\":", stdout);
                    synapse_json_string(stdout, app_id);
                    printf(",\"ttlSeconds\":%llu,\"bytes\":%llu}\n",
                           (unsigned long long)ttl_sec, (unsigned long long)sent_bytes);
                }
                return 0;
            }
            char target[CONTINUITY_ADDR_LEN] = "";
            uint16_t dialed_port = port;
            char reason[64] = "";
            int rc = peer_id
                         ? continuity_native_send_fd_to_peer(peer_id, pfd, plen,
                                                             CONTINUITY_HANDOFF_MIME, NULL, sha256,
                                                             target, sizeof(target), &dialed_port,
                                                             reason, sizeof(reason))
                         : continuity_native_client_send_fd(host, port, NULL, pfd, plen,
                                                            CONTINUITY_HANDOFF_MIME, NULL, sha256);
            close(pfd);
            if (rc != 0) {
                fprintf(stderr, "synapse-continuity: handoff send failed reason=%s\n",
                        peer_id ? (reason[0] ? reason : "send-failed")
                                : continuity_native_peer_last_reason());
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("handoff send ok: app=%s ttl=%llus bytes=%llu\n",
                       app_id, (unsigned long long)ttl_sec, (unsigned long long)plen);
            } else {
                fputs("{\"schema\":\"synapse.continuity.handoff-send/v1\",\"sent\":true,"
                      "\"encrypted\":false,\"trust\":\"unattested\",\"originProven\":false,"
                      "\"appId\":", stdout);
                synapse_json_string(stdout, app_id);
                printf(",\"ttlSeconds\":%llu,\"bytes\":%llu}\n",
                       (unsigned long long)ttl_sec, (unsigned long long)plen);
            }
            return 0;
        }
        if (strcmp(hsub, "list") == 0) {
            output_format fmt;
            if (continuity_parse_format(argc, argv, 3, &fmt) != 0) {
                fputs("synapse-continuity: invalid handoff list format\n", stderr);
                return 2;
            }
            char sdir[SYNAPSE_PATH_MAX];
            if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
                continuity_handoff_print_list(sdir, (uint64_t)time(NULL), fmt) != 0) {
                fputs("synapse-continuity: handoff list failed\n", stderr);
                return 2;
            }
            return 0;
        }
        if (strcmp(hsub, "accept") == 0 && argc >= 4) {
            const char *token = argv[3];
            bool do_open = route_flag(argc, argv, 4, "--open");
            output_format fmt = format_after(argc, argv, 4);
            if (!continuity_handoff_token_valid(token)) {
                fputs("synapse-continuity: invalid handoff token\n", stderr);
                return 2;
            }
            char sdir[SYNAPSE_PATH_MAX];
            continuity_handoff_item preview;
            if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
                continuity_handoff_find_item(sdir, token, &preview) != 0) {
                fprintf(stderr, "synapse-continuity: unknown handoff %s\n", token);
                return 2;
            }
            uint64_t now = (uint64_t)time(NULL);
            if (now >= preview.expires_at) {
                fputs("synapse-continuity: handoff expired\n", stderr);
                return 2;
            }
            fprintf(stderr,
                    "synapse-continuity: accept activity handoff %s from %s (app %s, uri %s, trust %s)? [y/N]: ",
                    token, preview.peer, preview.app_id, preview.uri,
                    preview.trust[0] ? preview.trust : "unattested");
            char answer[8];
            if (fgets(answer, sizeof(answer), stdin) == NULL) {
                fputs("synapse-continuity: consent unavailable\n", stderr);
                return 2;
            }
            if (answer[0] != 'y' && answer[0] != 'Y') {
                fputs("synapse-continuity: declined\n", stderr);
                return 2;
            }

            const char *actor = "direct";
            continuity_handoff_item accepted_item = preview;
            char sock_path[SYNAPSE_PATH_MAX];
            if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 &&
                continuity_socket_live(sock_path)) {
                char params[192];
                snprintf(params, sizeof(params), "{\"id\":\"%s\",\"consent\":\"confirmed\"}", token);
                char *resp = malloc(256U * 1024U);
                if (!resp) return 2;
                if (continuity_client_message(sock_path, "handoff.accept", params, -1,
                                              resp, 256U * 1024U) != 0) {
                    free(resp);
                    fputs("synapse-continuity: broker unavailable for handoff accept\n", stderr);
                    return 2;
                }
                bool ok = false;
                (void)continuity_msg_bool((const uint8_t *)resp, strlen(resp), "accepted", &ok);
                if (!ok) {
                    char err[64] = "";
                    (void)continuity_msg_string((const uint8_t *)resp, strlen(resp), "error",
                                                err, sizeof(err));
                    fprintf(stderr, "synapse-continuity: broker refused handoff accept: %s\n",
                            err[0] ? err : "refused");
                    free(resp);
                    return 2;
                }
                free(resp);
                actor = "broker";
            } else {
                char reason[64] = "";
                if (continuity_handoff_accept_item(sdir, token, (uint64_t)time(NULL),
                                                   &accepted_item, reason, sizeof(reason)) != 0) {
                    fprintf(stderr, "synapse-continuity: handoff accept failed: %s\n",
                            reason[0] ? reason : "failed");
                    return 2;
                }
            }
            bool opened = do_open ? launch_xdg_open_safe(accepted_item.uri) : false;
            if (fmt == OUTPUT_TEXT) {
                printf("handoff %s accepted (%s): app=%s uri=%s opened=%s\n",
                       accepted_item.id, actor, accepted_item.app_id, accepted_item.uri,
                       opened ? "true" : "false");
            } else {
                fputs("{\"schema\":\"synapse.continuity.handoff-accept/v1\",\"id\":", stdout);
                synapse_json_string(stdout, accepted_item.id);
                fputs(",\"accepted\":true,\"peer\":", stdout);
                synapse_json_string(stdout, accepted_item.peer);
                fputs(",\"appId\":", stdout);
                synapse_json_string(stdout, accepted_item.app_id);
                fputs(",\"uri\":", stdout);
                synapse_json_string(stdout, accepted_item.uri);
                fputs(",\"title\":", stdout);
                synapse_json_string(stdout, accepted_item.title);
                printf(",\"opened\":%s,\"originProven\":%s,\"trust\":",
                       opened ? "true" : "false",
                       accepted_item.origin_proven ? "true" : "false");
                synapse_json_string(stdout, accepted_item.trust);
                printf(",\"acceptedBy\":\"%s\"}\n", actor);
            }
            return 0;
        }
        if (strcmp(hsub, "dismiss") == 0 && argc >= 4) {
            const char *token = argv[3];
            output_format fmt = format_after(argc, argv, 4);
            if (!continuity_handoff_token_valid(token)) {
                fputs("synapse-continuity: invalid handoff token\n", stderr);
                return 2;
            }
            char sdir[SYNAPSE_PATH_MAX];
            continuity_handoff_item preview;
            if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
                continuity_handoff_find_item(sdir, token, &preview) != 0) {
                fprintf(stderr, "synapse-continuity: unknown handoff %s\n", token);
                return 2;
            }
            const char *actor = "direct";
            char sock_path[SYNAPSE_PATH_MAX];
            if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 &&
                continuity_socket_live(sock_path)) {
                char params[192];
                snprintf(params, sizeof(params), "{\"id\":\"%s\",\"consent\":\"confirmed\"}", token);
                char *resp = malloc(256U * 1024U);
                if (!resp) return 2;
                if (continuity_client_message(sock_path, "handoff.dismiss", params, -1,
                                              resp, 256U * 1024U) != 0) {
                    free(resp);
                    fputs("synapse-continuity: broker unavailable for handoff dismiss\n", stderr);
                    return 2;
                }
                bool ok = false;
                (void)continuity_msg_bool((const uint8_t *)resp, strlen(resp), "dismissed", &ok);
                free(resp);
                if (!ok) {
                    fputs("synapse-continuity: broker refused handoff dismiss\n", stderr);
                    return 2;
                }
                actor = "broker";
            } else {
                char reason[64] = "";
                if (continuity_handoff_dismiss_item(sdir, token, reason, sizeof(reason)) != 0) {
                    fprintf(stderr, "synapse-continuity: handoff dismiss failed: %s\n",
                            reason[0] ? reason : "failed");
                    return 2;
                }
            }
            if (fmt == OUTPUT_TEXT) {
                printf("handoff %s dismissed (%s)\n", token, actor);
            } else {
                fputs("{\"schema\":\"synapse.continuity.handoff-dismiss/v1\",\"id\":", stdout);
                synapse_json_string(stdout, token);
                printf(",\"dismissed\":true,\"dismissedBy\":\"%s\"}\n", actor);
            }
            return 0;
        }
        fputs("synapse-continuity: handoff requires build, send, list, accept, or dismiss\n", stderr);
        return 2;
    }
    if (strcmp(argv[1], "ring") == 0 && argc >= 3) {
        const char *rsub = argv[2];
        char sdir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0) {
            fputs("synapse-continuity: ring state dir failed\n", stderr);
            return 2;
        }
        if (strcmp(rsub, "arm") == 0) {
            const char *dur_arg = route_arg(argc, argv, 3, "--duration");
            bool req_ver = route_flag(argc, argv, 3, "--require-verified");
            uint64_t dur = CONTINUITY_RING_ARM_DEFAULT_SEC;
            if (dur_arg && (!parse_u64_strict(dur_arg, &dur) ||
                            dur < CONTINUITY_RING_ARM_MIN_SEC ||
                            dur > CONTINUITY_RING_ARM_MAX_SEC)) {
                fputs("synapse-continuity: ring --duration must be 60 through 86400\n", stderr);
                return 2;
            }
            output_format fmt = format_after(argc, argv, 3);
            if (continuity_ring_arm(sdir, (uint32_t)dur, req_ver, (uint64_t)time(NULL)) != 0 ||
                continuity_ring_print_status(sdir, (uint64_t)time(NULL), fmt) != 0) {
                fputs("synapse-continuity: ring arm failed\n", stderr);
                return 2;
            }
            return 0;
        }
        if (strcmp(rsub, "disarm") == 0) {
            output_format fmt;
            if (continuity_parse_format(argc, argv, 3, &fmt) != 0) {
                fputs("synapse-continuity: invalid ring disarm format\n", stderr);
                return 2;
            }
            if (argc == 3) fmt = OUTPUT_JSON;
            if (continuity_ring_disarm(sdir) != 0 ||
                continuity_ring_print_status(sdir, (uint64_t)time(NULL), fmt) != 0) {
                fputs("synapse-continuity: ring disarm failed\n", stderr);
                return 2;
            }
            return 0;
        }
        if (strcmp(rsub, "status") == 0) {
            output_format fmt;
            if (continuity_parse_format(argc, argv, 3, &fmt) != 0) {
                fputs("synapse-continuity: invalid ring status format\n", stderr);
                return 2;
            }
            if (continuity_ring_print_status(sdir, (uint64_t)time(NULL), fmt) != 0) {
                fputs("synapse-continuity: ring status failed\n", stderr);
                return 2;
            }
            return 0;
        }
        if (strcmp(rsub, "list") == 0) {
            output_format fmt;
            if (continuity_parse_format(argc, argv, 3, &fmt) != 0) {
                fputs("synapse-continuity: invalid ring list format\n", stderr);
                return 2;
            }
            if (continuity_ring_print_list(sdir, fmt) != 0) {
                fputs("synapse-continuity: ring list failed\n", stderr);
                return 2;
            }
            return 0;
        }
        if (strcmp(rsub, "send") == 0) {
            const char *peer_id = NULL;
            char host[CONTINUITY_ADDR_LEN] = "";
            uint16_t port = 0;
            if (resolve_dial_target(argc, argv, 3, &peer_id, host, sizeof(host), &port) != 0) {
                fputs("synapse-continuity: ring send requires --peer <id> or <host> <port>\n",
                      stderr);
                return 2;
            }
            const char *note = route_arg(argc, argv, 3, "--note");
            char doc_buf[CONTINUITY_RING_DOC_MAX];
            if (continuity_ring_request_write(note ? note : "", (uint64_t)time(NULL),
                                              doc_buf, sizeof(doc_buf)) != 0) {
                fputs("synapse-continuity: invalid ring --note\n", stderr);
                return 2;
            }
            int pfd = -1;
            uint64_t plen = 0;
            char sha256[CONTINUITY_SHA256_HEX_LEN] = "";
            if (continuity_clipboard_payload_create(doc_buf, strlen(doc_buf), &pfd, &plen) != 0 ||
                continuity_fd_sha256_hex(pfd, plen, sha256) != 0) {
                if (pfd >= 0) close(pfd);
                fputs("synapse-continuity: ring payload descriptor failed\n", stderr);
                return 2;
            }
            bool use_crypto = route_flag(argc, argv, 3, "--crypto");
            output_format fmt = format_after(argc, argv, 3);
            if (use_crypto) {
                if (peer_id && resolve_peer_for_crypto(peer_id, host, sizeof(host), &port) != 0) {
                    close(pfd);
                    fputs("synapse-continuity: ring send --crypto could not resolve peer\n", stderr);
                    return 2;
                }
                char rpeer[64] = "";
                char rfp[CONTINUITY_FINGERPRINT_LEN] = "";
                char reason[64] = "";
                uint64_t sent_bytes = 0;
                int rc = continuity_crypto_client_send_fd(host, port, sdir, pfd, plen,
                                                          CONTINUITY_RING_MIME, NULL, sha256,
                                                          true, rpeer, sizeof(rpeer),
                                                          rfp, sizeof(rfp), &sent_bytes,
                                                          reason, sizeof(reason));
                close(pfd);
                if (rc != 0) {
                    fprintf(stderr, "synapse-continuity: encrypted ring send rejected reason=%s\n",
                            reason[0] ? reason : "send-failed");
                    return 2;
                }
                if (fmt == OUTPUT_TEXT) {
                    printf("encrypted ring send ok: peer=%s bytes=%llu trust=verified\n",
                           rpeer, (unsigned long long)sent_bytes);
                } else {
                    fputs("{\"schema\":\"synapse.continuity.ring-send/v1\",\"sent\":true,"
                          "\"encrypted\":true,\"trust\":\"verified\",\"originProven\":true,"
                          "\"remotePeerId\":", stdout);
                    synapse_json_string(stdout, rpeer);
                    printf(",\"bytes\":%llu}\n", (unsigned long long)sent_bytes);
                }
                return 0;
            }
            char target[CONTINUITY_ADDR_LEN] = "";
            uint16_t dialed_port = port;
            char reason[64] = "";
            int rc = peer_id
                         ? continuity_native_send_fd_to_peer(peer_id, pfd, plen,
                                                             CONTINUITY_RING_MIME, NULL, sha256,
                                                             target, sizeof(target), &dialed_port,
                                                             reason, sizeof(reason))
                         : continuity_native_client_send_fd(host, port, NULL, pfd, plen,
                                                            CONTINUITY_RING_MIME, NULL, sha256);
            close(pfd);
            if (rc != 0) {
                fprintf(stderr, "synapse-continuity: ring send failed reason=%s\n",
                        peer_id ? (reason[0] ? reason : "send-failed")
                                : continuity_native_peer_last_reason());
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("ring send ok: bytes=%llu\n", (unsigned long long)plen);
            } else {
                printf("{\"schema\":\"synapse.continuity.ring-send/v1\",\"sent\":true,"
                       "\"encrypted\":false,\"trust\":\"unattested\",\"originProven\":false,"
                       "\"bytes\":%llu}\n",
                       (unsigned long long)plen);
            }
            return 0;
        }
        if (strcmp(rsub, "alert") == 0 && argc >= 4) {
            const char *token = argv[3];
            output_format fmt = format_after(argc, argv, 4);
            continuity_ring_event ev;
            if (!continuity_ring_token_valid(token) ||
                continuity_ring_find_event(sdir, token, &ev) != 0) {
                fprintf(stderr, "synapse-continuity: unknown ring event %s\n", token);
                return 2;
            }
            char summary[CONTINUITY_PEER_ID_LEN + 48];
            snprintf(summary, sizeof(summary), "Attention request from %s", ev.peer);
            const char *body = ev.note[0] ? ev.note : "Node locator ring requested";
            char reason[64] = "";
            uint32_t notify_id = 0;
            if (continuity_notify_present_urgent(SYNAPSE_NOTIFY_APP, "dialog-warning",
                                                 summary, body, &notify_id,
                                                 reason, sizeof(reason)) != 0) {
                fprintf(stderr, "synapse-continuity: ring alert failed: %s\n",
                        reason[0] ? reason : "notify-refused");
                return 2;
            }
            bool bell_played = try_ring_sound_bell();
            const char *recorded_by = "direct";
            char sock_path[SYNAPSE_PATH_MAX];
            if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 &&
                continuity_socket_live(sock_path)) {
                char params[192];
                snprintf(params, sizeof(params), "{\"id\":\"%s\",\"notifyId\":%u}",
                         token, (unsigned)notify_id);
                char *resp = malloc(256U * 1024U);
                if (!resp) return 2;
                if (continuity_client_message(sock_path, "ring.alert", params, -1,
                                              resp, 256U * 1024U) != 0) {
                    free(resp);
                    fputs("synapse-continuity: ring alert shown, broker unavailable to record\n",
                          stderr);
                    return 2;
                }
                bool ok = false;
                (void)continuity_msg_bool((const uint8_t *)resp, strlen(resp), "alerted", &ok);
                free(resp);
                if (!ok) {
                    fputs("synapse-continuity: ring alert shown, broker refused to record\n",
                          stderr);
                    return 2;
                }
                recorded_by = "broker";
            } else {
                if (continuity_ring_mark_alerted(sdir, token, (uint64_t)time(NULL),
                                                 notify_id, &ev, reason, sizeof(reason)) != 0) {
                    fputs("synapse-continuity: ring alert shown, state save failed\n", stderr);
                    return 2;
                }
            }
            if (fmt == OUTPUT_TEXT) {
                printf("ring %s alerted (notifyId=%u, audioBell=%s, recordedBy=%s)\n",
                       token, (unsigned)notify_id, bell_played ? "true" : "false", recorded_by);
            } else {
                fputs("{\"schema\":\"synapse.continuity.ring-alert/v1\",\"id\":", stdout);
                synapse_json_string(stdout, token);
                printf(",\"alerted\":true,\"notifyId\":%u,\"audioBell\":%s,"
                       "\"alertedBy\":\"session\",\"recordedBy\":\"%s\"}\n",
                       (unsigned)notify_id, bell_played ? "true" : "false", recorded_by);
            }
            return 0;
        }
        fputs("synapse-continuity: ring requires arm, disarm, status, send, list, or alert\n",
              stderr);
        return 2;
    }
    if (strcmp(argv[1], "display") == 0 && argc >= 3) {
        char state_dir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(state_dir, sizeof(state_dir)) != 0) {
            fputs("synapse-continuity: display state dir failed\n", stderr);
            return 2;
        }
        const char *sub = argv[2];
        output_format fmt = format_after(argc, argv, 3);
        bool json_fmt = (fmt == OUTPUT_JSON);
        continuity_touch_display cfg;
        if (continuity_touch_display_load(state_dir, &cfg) != 0) {
            fputs("synapse-continuity: display state load failed\n", stderr);
            return 2;
        }
        if (strcmp(sub, "status") == 0) {
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "register") == 0) {
            const char *id = NULL, *touch_id = NULL, *label = "";
            uint64_t width = 0, height = 0, refresh = 0;
            bool has_w = false, has_h = false, has_r = false;
            for (int i = 3; i < argc; ++i) {
                if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) id = argv[++i];
                else if (strcmp(argv[i], "--touch") == 0 && i + 1 < argc) touch_id = argv[++i];
                else if (strcmp(argv[i], "--label") == 0 && i + 1 < argc) label = argv[++i];
                else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) has_w = parse_u64_strict(argv[++i], &width);
                else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) has_h = parse_u64_strict(argv[++i], &height);
                else if (strcmp(argv[i], "--refresh") == 0 && i + 1 < argc) has_r = parse_u64_strict(argv[++i], &refresh);
                else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid display register arguments\n", stderr); return 2; }
            }
            if (!id || !touch_id || !has_w || !has_h || !has_r ||
                width > 16384U || height > 16384U || refresh > 480U ||
                continuity_touch_display_register(&cfg, id, label, touch_id,
                                                  (unsigned)width, (unsigned)height, (unsigned)refresh) != 0 ||
                continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display register failed\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "power") == 0) {
            const char *state_str = NULL;
            int brightness = -1, idle_dim = -1, idle_sleep = -1, wake_on_touch = -1;
            for (int i = 3; i < argc; ++i) {
                uint64_t val = 0;
                bool bval = false;
                if (strcmp(argv[i], "--state") == 0 && i + 1 < argc) state_str = argv[++i];
                else if (strcmp(argv[i], "--brightness") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &val) || val > 100U) {
                        fputs("synapse-continuity: invalid --brightness\n", stderr);
                        return 2;
                    }
                    brightness = (int)val;
                } else if (strcmp(argv[i], "--idle-dim") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &val) || val > 86400U) {
                        fputs("synapse-continuity: invalid --idle-dim\n", stderr);
                        return 2;
                    }
                    idle_dim = (int)val;
                } else if (strcmp(argv[i], "--idle-sleep") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &val) || val > 86400U) {
                        fputs("synapse-continuity: invalid --idle-sleep\n", stderr);
                        return 2;
                    }
                    idle_sleep = (int)val;
                } else if (strcmp(argv[i], "--wake-on-touch") == 0 && i + 1 < argc) {
                    if (!parse_bool_strict(argv[++i], &bval)) {
                        fputs("synapse-continuity: invalid --wake-on-touch\n", stderr);
                        return 2;
                    }
                    wake_on_touch = bval ? 1 : 0;
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid display power arguments\n", stderr); return 2; }
            }
            touch_display_power_state pstate = cfg.power_state;
            if (state_str && !continuity_touch_power_parse(state_str, &pstate)) {
                fputs("synapse-continuity: invalid --state\n", stderr);
                return 2;
            }
            if (continuity_touch_display_set_power(&cfg, pstate, brightness,
                                                   idle_dim, idle_sleep, wake_on_touch) != 0 ||
                continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display power update failed\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "grant-input") == 0) {
            bool enable_pointer = false, enable_keyboard = false;
            uint64_t ttl = 300U;
            uint64_t now_epoch = (uint64_t)time(NULL);
            for (int i = 3; i < argc; ++i) {
                if (strcmp(argv[i], "--pointer") == 0) enable_pointer = true;
                else if (strcmp(argv[i], "--keyboard") == 0) enable_keyboard = true;
                else if (strcmp(argv[i], "--ttl") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &ttl)) {
                        fputs("synapse-continuity: invalid --ttl\n", stderr);
                        return 2;
                    }
                } else if (strcmp(argv[i], "--now") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &now_epoch)) {
                        fputs("synapse-continuity: invalid --now\n", stderr);
                        return 2;
                    }
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid display grant-input arguments\n", stderr); return 2; }
            }
            if (ttl > TOUCH_DISPLAY_MAX_LEASE_SEC ||
                continuity_touch_display_grant_input(&cfg, enable_pointer, enable_keyboard,
                                                     (unsigned)ttl, now_epoch) != 0 ||
                continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display grant-input rejected\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "revoke-input") == 0) {
            if (!cfg.configured) {
                fputs("synapse-continuity: display unconfigured\n", stderr);
                return 2;
            }
            continuity_touch_display_revoke_input(&cfg);
            if (continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display revoke-input save failed\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "touch-wake") == 0) {
            if (!cfg.configured) {
                fputs("synapse-continuity: display unconfigured\n", stderr);
                return 2;
            }
            bool woke = continuity_touch_display_touch_wake(&cfg);
            if (woke && continuity_touch_display_save(state_dir, &cfg) != 0) {
                fputs("synapse-continuity: display touch-wake save failed\n", stderr);
                return 2;
            }
            continuity_touch_display_print(&cfg, json_fmt);
            return 0;
        }
        if (strcmp(sub, "check-event") == 0) {
            const char *kind_str = NULL;
            uint64_t now_epoch = (uint64_t)time(NULL);
            for (int i = 3; i < argc; ++i) {
                if (strcmp(argv[i], "--kind") == 0 && i + 1 < argc) kind_str = argv[++i];
                else if (strcmp(argv[i], "--now") == 0 && i + 1 < argc) {
                    if (!parse_u64_strict(argv[++i], &now_epoch)) {
                        fputs("synapse-continuity: invalid --now\n", stderr);
                        return 2;
                    }
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                else { fputs("synapse-continuity: invalid display check-event arguments\n", stderr); return 2; }
            }
            touch_input_kind kind;
            if (!kind_str) {
                fputs("synapse-continuity: display check-event requires --kind\n", stderr);
                return 2;
            }
            if (strcmp(kind_str, "touch") == 0) kind = TOUCH_INPUT_TOUCH;
            else if (strcmp(kind_str, "pointer") == 0) kind = TOUCH_INPUT_POINTER;
            else if (strcmp(kind_str, "keyboard") == 0) kind = TOUCH_INPUT_KEYBOARD;
            else {
                fputs("synapse-continuity: --kind must be touch, pointer, or keyboard\n", stderr);
                return 2;
            }
            const char *reason = "denied";
            bool admitted = continuity_touch_display_admit_event(&cfg, kind, now_epoch, &reason);
            if (!json_fmt) {
                printf("event=%s admitted=%s reason=%s power=%s\n",
                       kind_str, admitted ? "true" : "false", reason,
                       continuity_touch_power_name(cfg.power_state));
            } else {
                printf("{\"schema\":\"synapse.continuity.touch-event-decision/v1\","
                       "\"kind\":\"%s\",\"admitted\":%s,\"reason\":\"%s\",\"powerState\":\"%s\"}\n",
                       kind_str, admitted ? "true" : "false", reason,
                       continuity_touch_power_name(cfg.power_state));
            }
            return admitted ? 0 : 3;
        }
        if (strcmp(sub, "adapter") == 0 && argc >= 4) {
            const char *asub = argv[3];
            touch_adapter_platform plat = continuity_touch_platform_detect();
            bool dry_run = false;
            const char *ack = NULL;
            for (int i = 4; i < argc; ++i) {
                if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
                    if (!continuity_touch_platform_parse(argv[++i], &plat)) {
                        fputs("synapse-continuity: invalid --target platform\n", stderr);
                        return 2;
                    }
                } else if (strcmp(argv[i], "--dry-run") == 0) {
                    dry_run = true;
                } else if (strcmp(argv[i], "--ack") == 0 && i + 1 < argc) {
                    ack = argv[++i];
                } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
                    ++i;
                } else {
                    fputs("synapse-continuity: invalid display adapter arguments\n", stderr);
                    return 2;
                }
            }
            touch_adapter_plan plan;
            if (strcmp(asub, "probe") == 0) {
                continuity_touch_adapter_probe(plat, &plan);
                plan.display_configured = cfg.configured;
                continuity_touch_adapter_print(&plan, json_fmt);
                return 0;
            }
            if (strcmp(asub, "plan") == 0) {
                if (continuity_touch_adapter_build_plan(&cfg, plat, &plan) != 0) {
                    fputs("synapse-continuity: display adapter plan failed\n", stderr);
                    return 2;
                }
                continuity_touch_adapter_print(&plan, json_fmt);
                return 0;
            }
            if (strcmp(asub, "apply") == 0) {
                if (continuity_touch_adapter_build_plan(&cfg, plat, &plan) != 0) {
                    fputs("synapse-continuity: display adapter plan failed\n", stderr);
                    return 2;
                }
                int rc = continuity_touch_adapter_apply(&plan, dry_run, ack);
                if (rc != 0) {
                    fputs("synapse-continuity: display adapter apply rejected or failed (requires native host + --ack or --dry-run)\n", stderr);
                    return 2;
                }
                continuity_touch_adapter_print(&plan, json_fmt);
                return 0;
            }
            fputs("synapse-continuity: unknown display adapter subcommand\n", stderr);
            return 2;
        }
        if (strcmp(sub, "dashboard") == 0 && argc >= 4) {
            const char *dsub = argv[3];
            if (strcmp(dsub, "validate") == 0 || strcmp(dsub, "install") == 0) {
                const char *file_path = NULL;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--file") == 0 && i + 1 < argc) file_path = argv[++i];
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard arguments\n", stderr); return 2; }
                }
                if (!file_path) {
                    fputs("synapse-continuity: --file is required\n", stderr);
                    return 2;
                }
                touch_dashboard_profile prof;
                char err[128] = {0};
                int rc = (strcmp(dsub, "install") == 0)
                             ? continuity_touch_dashboard_install(state_dir, file_path, &prof, err, sizeof(err))
                             : continuity_touch_dashboard_load_file(file_path, &prof, err, sizeof(err));
                if (rc != 0) {
                    fprintf(stderr, "synapse-continuity: dashboard %s failed: %s\n", dsub, err);
                    return 2;
                }
                continuity_touch_dashboard_print_profile(&prof, json_fmt);
                return 0;
            }
            if (strcmp(dsub, "list") == 0) {
                touch_dashboard_catalog cat;
                if (continuity_touch_dashboard_list(state_dir, &cat) != 0) {
                    fputs("synapse-continuity: dashboard list failed\n", stderr);
                    return 2;
                }
                continuity_touch_dashboard_print_catalog(&cat, json_fmt);
                return 0;
            }
            if (strcmp(dsub, "remove") == 0) {
                const char *id = NULL;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) id = argv[++i];
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard remove arguments\n", stderr); return 2; }
                }
                if (!id || continuity_touch_dashboard_remove(state_dir, id) != 0) {
                    fputs("synapse-continuity: dashboard remove failed\n", stderr);
                    return 2;
                }
                if (!json_fmt) printf("removed dashboard %s\n", id);
                else printf("{\"schema\":\"synapse.continuity.touch-dashboard-mutation/v1\",\"action\":\"remove\",\"id\":\"%s\",\"ok\":true}\n", id);
                return 0;
            }
            if (strcmp(dsub, "activate") == 0) {
                const char *id = NULL;
                bool auto_mode = false;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) id = argv[++i];
                    else if (strcmp(argv[i], "--auto") == 0) auto_mode = true;
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard activate arguments\n", stderr); return 2; }
                }
                if ((id && auto_mode) || (!id && !auto_mode)) {
                    fputs("synapse-continuity: specify either --id <profile> or --auto\n", stderr);
                    return 2;
                }
                if (continuity_touch_dashboard_set_active(state_dir, auto_mode ? NULL : id) != 0) {
                    fputs("synapse-continuity: dashboard activate failed\n", stderr);
                    return 2;
                }
                if (!json_fmt) printf("dashboard active mode: %s\n", auto_mode ? "auto" : id);
                else printf("{\"schema\":\"synapse.continuity.touch-dashboard-active/v1\",\"manualPin\":%s,\"profileId\":\"%s\"}\n",
                            auto_mode ? "false" : "true", auto_mode ? "" : id);
                return 0;
            }
            if (strcmp(dsub, "resolve") == 0) {
                const char *proc = NULL, *title = NULL;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--process") == 0 && i + 1 < argc) proc = argv[++i];
                    else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) title = argv[++i];
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard resolve arguments\n", stderr); return 2; }
                }
                touch_dashboard_profile prof;
                bool matched = false;
                char reason[64] = {0};
                if (continuity_touch_dashboard_resolve(state_dir, proc, title, &prof,
                                                       &matched, reason, sizeof(reason)) != 0) {
                    fputs("synapse-continuity: dashboard resolve failed\n", stderr);
                    return 2;
                }
                if (!json_fmt) {
                    printf("resolved: matched=%s reason=%s id=%s\n",
                           matched ? "true" : "false", reason, matched ? prof.id : "");
                } else {
                    printf("{\"schema\":\"synapse.continuity.touch-dashboard-resolve/v1\","
                           "\"matched\":%s,\"reason\":\"%s\",\"profileId\":\"%s\","
                           "\"focusPolicy\":\"%s\",\"widgetCount\":%zu}\n",
                           matched ? "true" : "false", reason,
                           matched ? prof.id : "",
                           matched ? prof.focus_policy : "",
                           matched ? prof.widget_count : (size_t)0U);
                }
                return 0;
            }
            if (strcmp(dsub, "feed") == 0) {
                const char *pid = NULL, *sid = NULL, *root = NULL;
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) pid = argv[++i];
                    else if (strcmp(argv[i], "--source") == 0 && i + 1 < argc) sid = argv[++i];
                    else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) root = argv[++i];
                    else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
                    else { fputs("synapse-continuity: invalid dashboard feed arguments\n", stderr); return 2; }
                }
                char *feed_json = NULL;
                if (!pid || !sid || !root ||
                    continuity_touch_dashboard_read_feed(state_dir, pid, sid, root, &feed_json) != 0) {
                    fputs("synapse-continuity: dashboard feed read rejected\n", stderr);
                    return 2;
                }
                printf("%s\n", feed_json);
                free(feed_json);
                return 0;
            }
            fputs("synapse-continuity: unknown display dashboard subcommand\n", stderr);
            return 2;
        }
        fputs("synapse-continuity: unknown display subcommand\n", stderr);
        return 2;
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 5 && strcmp(argv[2], "serve") == 0 && strcmp(argv[3], "--out") == 0) {
        const char *out_path = argv[4];
        const char *port_arg = route_arg(argc, argv, 5, "--port");
        int listen_fd = -1;
        uint16_t port = 0;
        if (port_arg) {
            unsigned long parsed = strtoul(port_arg, NULL, 10);
            if (parsed == 0 || parsed > 65535) {
                fputs("synapse-continuity: --port requires a real TCP port\n", stderr);
                return 2;
            }
            if (continuity_native_server_start_lan_port(&listen_fd, (uint16_t)parsed) != 0) {
                fputs("synapse-continuity: ntransport serve failed\n", stderr);
                return 2;
            }
            port = (uint16_t)parsed;
        } else {
            if (continuity_native_server_start_lan(&listen_fd, &port) != 0) {
                fputs("synapse-continuity: ntransport serve failed\n", stderr);
                return 2;
            }
        }
        printf("{\"schema\":\"synapse.continuity.peer-serve/v1\",\"port\":%u,\"waiting\":true}\n", (unsigned)port);
        fflush(stdout);
        char peer_out[CONTINUITY_PEER_ID_LEN];
        char mime_out[CONTINUITY_MIME_LEN];
        int pfd = -1;
        uint64_t len = 0;
        if (continuity_native_server_accept(listen_fd, peer_out, sizeof(peer_out), mime_out, sizeof(mime_out),
                                           &pfd, &len) != 0) {
            close(listen_fd);
            fprintf(stderr, "synapse-continuity: ntransport serve accept failed reason=%s errno=%d (%s)\n",
                    continuity_native_peer_last_reason(), errno, strerror(errno));
            return 2;
        }
        close(listen_fd);
        int ofd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_EXCL, 0600);
        if (ofd < 0) {
            close(pfd);
            fputs("synapse-continuity: ntransport serve out failed\n", stderr);
            return 2;
        }
        if (lseek(pfd, 0, SEEK_SET) < 0) {
            close(ofd);
            unlink(out_path);
            close(pfd);
            fputs("synapse-continuity: ntransport serve read failed\n", stderr);
            return 2;
        }
        uint8_t chunk[4096];
        ssize_t n;
        uint64_t written = 0;
        while ((n = read(pfd, chunk, sizeof(chunk))) > 0) {
            if (write(ofd, chunk, (size_t)n) != n) {
                close(ofd);
                unlink(out_path);
                close(pfd);
                fputs("synapse-continuity: ntransport serve write failed\n", stderr);
                return 2;
            }
            written += (uint64_t)n;
        }
        close(ofd);
        close(pfd);
        if (written != len) {
            unlink(out_path);
            fputs("synapse-continuity: ntransport serve truncated\n", stderr);
            return 2;
        }
        printf("{\"schema\":\"synapse.continuity.peer-serve/v1\",\"port\":%u,\"peer\":", (unsigned)port);
        synapse_json_string(stdout, peer_out);
        fputs(",\"mime\":", stdout);
        synapse_json_string(stdout, mime_out);
        printf(",\"bytes\":%llu}\n", (unsigned long long)len);
        return 0;
    }
    if (strcmp(argv[1], "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "send") == 0) {
        /* Phase 4B authenticated encrypted TCP send:
         *   ntransport send --crypto <host> <port> --in <file> [--mime <mime>]
         *   ntransport send --crypto <host> <port> --device */
        if (argc >= 6 && strcmp(argv[3], "--crypto") == 0) {
            const char *host = argv[4];
            unsigned long raw_port = strtoul(argv[5], NULL, 10);
            if (raw_port == 0 || raw_port > 65535 || argv[5][0] == '0') {
                fputs("synapse-continuity: invalid port for --crypto send\n", stderr);
                return 2;
            }
            const char *in_file = route_arg(argc, argv, 6, "--in");
            const char *mime_arg = route_arg(argc, argv, 6, "--mime");
            bool is_dev = route_flag(argc, argv, 6, "--device");
            bool is_med = route_flag(argc, argv, 6, "--media");
            char spool[SYNAPSE_PATH_MAX] = "";
            const char *send_path = in_file;
            const char *send_mime = mime_arg ? mime_arg : CLI_MIME_DEFAULT;
            if (is_dev) {
                continuity_device dev;
                char doc[CONTINUITY_DEVICE_DOC_MAX + 1];
                if (continuity_device_probe(&dev) != 0 ||
                    continuity_device_report_write(&dev, doc, sizeof(doc)) != 0 ||
                    spool_write(doc, spool, sizeof(spool)) != 0) {
                    fputs("synapse-continuity: crypto device report build failed\n", stderr);
                    return 2;
                }
                send_path = spool;
                send_mime = CONTINUITY_DEVICE_MIME;
            } else if (is_med) {
                continuity_media_inventory inv;
                char self_id[CONTINUITY_PEER_ID_LEN];
                char doc[CONTINUITY_MEDIA_DOC_MAX + 1];
                if (continuity_machine_identity(self_id, sizeof(self_id)) != 0 ||
                    continuity_media_probe(&inv) != 0 ||
                    continuity_peer_media_report_write(&inv, self_id, (uint64_t)time(NULL),
                                                       doc, sizeof(doc)) != 0 ||
                    spool_write(doc, spool, sizeof(spool)) != 0) {
                    fputs("synapse-continuity: crypto media report build failed\n", stderr);
                    return 2;
                }
                send_path = spool;
                send_mime = CONTINUITY_MEDIA_MIME;
            }
            if (!send_path || !mime_ok(send_mime)) {
                if (spool[0]) unlink(spool);
                fputs("synapse-continuity: --crypto send requires --in <file>, --device, or --media\n", stderr);
                return 2;
            }
            char sdir[SYNAPSE_PATH_MAX];
            char rpeer[64] = "";
            char rfp[CONTINUITY_FINGERPRINT_LEN] = "";
            char reason[64] = "";
            uint64_t bytes = 0;
            int rc = (continuity_trust_state_dir(sdir, sizeof(sdir)) == 0)
                         ? continuity_crypto_client_send(host, (uint16_t)raw_port, sdir,
                                                         send_path, send_mime, true,
                                                         rpeer, sizeof(rpeer),
                                                         rfp, sizeof(rfp), &bytes,
                                                         reason, sizeof(reason))
                         : -1;
            if (spool[0]) unlink(spool);
            if (rc != 0) {
                fprintf(stderr, "synapse-continuity: encrypted send rejected reason=%s\n",
                        reason[0] ? reason : "send-failed");
                return 2;
            }
            output_format fmt = format_after(argc, argv, 6);
            if (fmt == OUTPUT_TEXT) {
                printf("encrypted send ok: peer=%s mime=%s bytes=%llu trust=verified\n",
                       rpeer, send_mime, (unsigned long long)bytes);
            } else {
                printf("{\"schema\":\"synapse.continuity.crypto-send/v1\",\"sent\":true,"
                       "\"encrypted\":true,\"trust\":\"verified\",\"originProven\":true,"
                       "\"remotePeerId\":\"%s\",\"remoteFingerprint\":\"%s\",\"mime\":",
                       rpeer, rfp);
                synapse_json_string(stdout, send_mime);
                printf(",\"bytes\":%llu}\n", (unsigned long long)bytes);
            }
            return 0;
        }
        /* Dial-by-peer form: name the peer, not the host and port. */
        const char *peer = route_arg(argc, argv, 3, "--peer");
            /* Device status form: this machine's read-only report, sent under
             * its own MIME. It is a document, not a payload of user content,
             * so it is built in memory and spooled the same way. */
            int is_device = 0;
            for (int k = 3; k < argc; k++)
                if (strcmp(argv[k], "--device") == 0) is_device = 1;
            if (is_device) {
                const char *msg_host = "";
                uint16_t msg_port = 0;
                if (!peer) {
                    if (argc < 5) {
                        fputs("synapse-continuity: --device needs --peer <id> or <host> <port>\n",
                              stderr);
                        return 2;
                    }
                    msg_host = argv[3];
                    unsigned long raw_port = strtoul(argv[4], NULL, 10);
                    if (raw_port == 0 || raw_port > 65535 || argv[4][0] == '0') {
                        fputs("synapse-continuity: port is invalid\n", stderr);
                        return 2;
                    }
                    msg_port = (uint16_t)raw_port;
                }
                continuity_device device;
                if (continuity_device_probe(&device) != 0) {
                    fputs("synapse-continuity: device probe failed\n", stderr);
                    return 2;
                }
                char doc[CONTINUITY_DEVICE_DOC_MAX + 1];
                if (continuity_device_report_write(&device, doc, sizeof(doc)) != 0) {
                    fputs("synapse-continuity: device report too large\n", stderr);
                    return 2;
                }
                char spool[SYNAPSE_PATH_MAX];
                if (spool_write(doc, spool, sizeof(spool)) != 0) {
                    fputs("synapse-continuity: device spool failed\n", stderr);
                    return 2;
                }
                char target[CONTINUITY_ADDR_LEN] = "";
                uint16_t dialed_port = msg_port;
                char reason[64];
                int rc;
                if (peer)
                    rc = continuity_native_send_to_peer(peer, spool, CONTINUITY_DEVICE_MIME, target,
                                                       sizeof(target), &dialed_port, reason,
                                                       sizeof(reason));
                else
                    rc = continuity_native_client_send(msg_host, msg_port, NULL, spool,
                                                       CONTINUITY_DEVICE_MIME);
                int spool_errno = errno;
                if (unlink(spool) != 0)
                    fprintf(stderr, "synapse-continuity: device spool unlink failed errno=%d (%s)\n",
                            errno, strerror(errno));
                if (rc != 0) {
                    const char *stage = peer ? (reason[0] ? reason : "send-failed")
                                             : (continuity_native_peer_last_reason() &&
                                                *continuity_native_peer_last_reason()
                                                ? continuity_native_peer_last_reason() : "send-failed");
                    fprintf(stderr, "synapse-continuity: ntransport send failed reason=%s errno=%d (%s)\n",
                            stage, spool_errno, strerror(spool_errno));
                    return 2;
                }
                printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true,\"peer\":");
                if (peer) synapse_json_string(stdout, peer);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 16];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"address\":");
                if (peer && target[0]) synapse_json_string(stdout, target);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 16];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"port\":%u,\"mime\":", (unsigned)dialed_port);
                synapse_json_string(stdout, CONTINUITY_DEVICE_MIME);
                printf(",\"bytes\":%zu}\n", strlen(doc));
                return 0;
            }
            if (route_flag(argc, argv, 3, "--media")) {
                const char *msg_host = "";
                uint16_t msg_port = 0;
                if (!peer) {
                    if (argc < 5) {
                        fputs("synapse-continuity: --media needs --peer <id> or <host> <port>\n",
                              stderr);
                        return 2;
                    }
                    msg_host = argv[3];
                    unsigned long raw_port = strtoul(argv[4], NULL, 10);
                    if (raw_port == 0 || raw_port > 65535 || argv[4][0] == '0') {
                        fputs("synapse-continuity: port is invalid\n", stderr);
                        return 2;
                    }
                    msg_port = (uint16_t)raw_port;
                }
                continuity_media_inventory inv;
                char self_id[CONTINUITY_PEER_ID_LEN];
                char doc[CONTINUITY_MEDIA_DOC_MAX + 1];
                if (continuity_machine_identity(self_id, sizeof(self_id)) != 0 ||
                    continuity_media_probe(&inv) != 0 ||
                    continuity_peer_media_report_write(&inv, self_id, (uint64_t)time(NULL),
                                                       doc, sizeof(doc)) != 0) {
                    fputs("synapse-continuity: media report build failed\n", stderr);
                    return 2;
                }
                char spool[SYNAPSE_PATH_MAX];
                if (spool_write(doc, spool, sizeof(spool)) != 0) {
                    fputs("synapse-continuity: media spool failed\n", stderr);
                    return 2;
                }
                char target[CONTINUITY_ADDR_LEN] = "";
                uint16_t dialed_port = msg_port;
                char reason[64] = "";
                int rc = peer
                             ? continuity_native_send_to_peer(peer, spool, CONTINUITY_MEDIA_MIME,
                                                              target, sizeof(target), &dialed_port,
                                                              reason, sizeof(reason))
                             : continuity_native_client_send(msg_host, msg_port, NULL, spool,
                                                             CONTINUITY_MEDIA_MIME);
                int spool_errno = errno;
                (void)unlink(spool);
                if (rc != 0) {
                    const char *stage = peer ? (reason[0] ? reason : "send-failed")
                                             : (continuity_native_peer_last_reason() &&
                                                *continuity_native_peer_last_reason()
                                                ? continuity_native_peer_last_reason() : "send-failed");
                    fprintf(stderr, "synapse-continuity: ntransport send failed reason=%s errno=%d (%s)\n",
                            stage, spool_errno, strerror(spool_errno));
                    return 2;
                }
                printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true,\"peer\":");
                if (peer) synapse_json_string(stdout, peer);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 16];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"address\":");
                if (peer && target[0]) synapse_json_string(stdout, target);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 16];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"port\":%u,\"mime\":", (unsigned)dialed_port);
                synapse_json_string(stdout, CONTINUITY_MEDIA_MIME);
                printf(",\"bytes\":%zu}\n", strlen(doc));
                return 0;
            }
            /* Message form: an inbox item, not a file. It dials either by peer
             * identifier or by the positional host and port form, because a
             * fixture and a lab rig need the same capability. */
            int is_message = 0;
            for (int k = 3; k < argc; k++)
                if (strcmp(argv[k], "--message") == 0) is_message = 1;
            if (is_message) {
                /* Never NULL: the peer form has no positional host, and a
                 * printf %s argument must not be a null pointer. */
                const char *msg_host = "";
                uint16_t msg_port = 0;
                if (!peer) {
                    if (argc < 6) {
                        fputs("synapse-continuity: --message needs --peer <id> or <host> <port>\n", stderr);
                        return 2;
                    }
                    msg_host = argv[3];
                    unsigned long raw_port = strtoul(argv[4], NULL, 10);
                    if (raw_port == 0 || raw_port > 65535 || argv[4][0] == '0') {
                        fputs("synapse-continuity: port is invalid\n", stderr);
                        return 2;
                    }
                    msg_port = (uint16_t)raw_port;
                }
                const char *in = route_arg(argc, argv, 3, "--in");
                int use_stdin = 0;
                for (int k = 3; k < argc; k++)
                    if (strcmp(argv[k], "--stdin") == 0) use_stdin = 1;
                const char *title = route_arg(argc, argv, 3, "--title");
                int url_kind = 0;
                for (int k = 3; k < argc; k++)
                    if (strcmp(argv[k], "--url") == 0) url_kind = 1;
                if (!in && !use_stdin) {
                    fputs("synapse-continuity: --message requires --in <file> or --stdin\n", stderr);
                    return 2;
                }
                if (in && use_stdin) {
                    fputs("synapse-continuity: --in and --stdin are mutually exclusive\n", stderr);
                    return 2;
                }
                if (title && strnlen(title, CONTINUITY_MESSAGE_TITLE_LEN) >= CONTINUITY_MESSAGE_TITLE_LEN) {
                    fputs("synapse-continuity: --title is too long\n", stderr);
                    return 2;
                }
                char body[CONTINUITY_MESSAGE_BODY_MAX + 1];
                size_t body_len = 0;
                if (message_body_read(in ? in : "-", body, sizeof(body), &body_len) != 0) {
                    fputs("synapse-continuity: message body is invalid, empty or too large"
                          " (max 4096 bytes, use a file transfer for more)\n", stderr);
                    return 2;
                }
                if (url_kind && strstr(body, "://") == NULL) {
                    fputs("synapse-continuity: --url body is not a URL\n", stderr);
                    return 2;
                }
                char spool[SYNAPSE_PATH_MAX];
                if (message_spool_write(url_kind ? "url" : "text", title, body, spool,
                                       sizeof(spool)) != 0) {
                    fputs("synapse-continuity: message spool failed\n", stderr);
                    return 2;
                }
                char target[CONTINUITY_ADDR_LEN] = "";
                uint16_t dialed_port = msg_port;
                char reason[64];
                int rc;
                if (peer)
                    rc = continuity_native_send_to_peer(peer, spool, CONTINUITY_MESSAGE_MIME, target,
                                                       sizeof(target), &dialed_port, reason,
                                                       sizeof(reason));
                else
                    rc = continuity_native_client_send(msg_host, msg_port, NULL, spool,
                                                       CONTINUITY_MESSAGE_MIME);
                int spool_errno = errno;
                if (unlink(spool) != 0) fprintf(stderr, "synapse-continuity: message spool unlink failed errno=%d (%s)\n",
                                                errno, strerror(errno));
                if (rc != 0) {
                    const char *stage = peer ? (reason[0] ? reason : "send-failed")
                                             : (continuity_native_peer_last_reason() &&
                                                *continuity_native_peer_last_reason()
                                                ? continuity_native_peer_last_reason() : "send-failed");
                    fprintf(stderr, "synapse-continuity: ntransport send failed reason=%s errno=%d (%s)\n",
                            stage, spool_errno, strerror(spool_errno));
                    return 2;
                }
                printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true,\"peer\":");
                if (peer) synapse_json_string(stdout, peer);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 8];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"address\":");
                if (peer && target[0]) synapse_json_string(stdout, target);
                else {
                    char addr[CONTINUITY_ADDR_LEN + 8];
                    snprintf(addr, sizeof(addr), "%s:%u", msg_host, (unsigned)msg_port);
                    synapse_json_string(stdout, addr);
                }
                printf(",\"port\":%u,\"mime\":", (unsigned)dialed_port);
                synapse_json_string(stdout, CONTINUITY_MESSAGE_MIME);
                printf(",\"kind\":\"%s\",\"bytes\":%zu}\n", url_kind ? "url" : "text", body_len);
                return 0;
            }
        if (peer) {
            const char *file = route_arg(argc, argv, 3, "--file");
            const char *pmime = route_arg(argc, argv, 3, "--mime");
            if (!pmime) pmime = CLI_MIME_DEFAULT;
            if (!file) {
                fputs("synapse-continuity: ntransport send --peer requires --file <path>\n", stderr);
                return 2;
            }
            if (!mime_ok(pmime)) {
                fputs("synapse-continuity: --mime is invalid\n", stderr);
                return 2;
            }
            char target[CONTINUITY_ADDR_LEN];
            uint16_t dialed_port = 0;
            char reason[64];
            if (continuity_native_send_to_peer(peer, file, pmime, target, sizeof(target),
                                              &dialed_port, reason, sizeof(reason)) != 0) {
                fprintf(stderr, "synapse-continuity: ntransport send --peer failed reason=%s errno=%d (%s)\n",
                        reason[0] ? reason : "send-failed", errno, strerror(errno));
                return 2;
            }
            printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true,\"peer\":");
            synapse_json_string(stdout, peer);
            printf(",\"address\":");
            synapse_json_string(stdout, target);
            printf(",\"port\":%u,\"mime\":", (unsigned)dialed_port);
            synapse_json_string(stdout, pmime);
            printf("}\n");
            return 0;
        }
        const char *mime = route_arg(argc, argv, 6, "--mime");
        if (!mime) mime = CLI_MIME_DEFAULT;
        if (!mime_ok(mime)) {
            fputs("synapse-continuity: --mime is invalid\n", stderr);
            return 2;
        }
        /* NULL declares this machine's own identity, so a send to a broker on
         * the same host is a genuine loop and the receiver suppresses it. A
         * single-host rig stands in for a second machine with
         * SYNAPSE_CONTINUITY_PEER_ID on the sender. */
        if (continuity_native_client_send(argv[3], (uint16_t)strtoul(argv[4], NULL, 10), NULL, argv[5], mime) != 0) {
            fprintf(stderr, "synapse-continuity: ntransport send failed reason=%s errno=%d (%s)\n",
                    continuity_native_peer_last_reason(), errno, strerror(errno));
            return 2;
        }
        printf("{\"schema\":\"synapse.continuity.peer-send/v1\",\"sent\":true,\"mime\":");
        synapse_json_string(stdout, mime);
        printf("}\n");
        return 0;
    }
    if (strcmp(argv[1], "clipboard") == 0 && argc >= 3 && strcmp(argv[2], "send") == 0) {
        const char *peer_id = NULL;
        char host[CONTINUITY_ADDR_LEN] = "";
        uint16_t port = 0;
        if (resolve_dial_target(argc, argv, 3, &peer_id, host, sizeof(host), &port) != 0) {
            fputs("synapse-continuity: clipboard send requires --peer <id> or <host> <port>\n",
                  stderr);
            return 2;
        }
        const char *req_mime = route_arg(argc, argv, 3, "--mime");
        if (req_mime && !mime_ok(req_mime)) {
            fputs("synapse-continuity: clipboard send --mime is invalid\n", stderr);
            return 2;
        }
        bool use_crypto = route_flag(argc, argv, 3, "--crypto");
        output_format fmt = format_after(argc, argv, 3);

        continuity_clipboard_status clip = {0};
        int payload_fd = -1;
        uint64_t payload_len = 0;
        char mime_out[CONTINUITY_MIME_LEN] = "";
        if (continuity_clipboard_read(req_mime ? req_mime : CLI_MIME_DEFAULT,
                                      &payload_fd, &payload_len,
                                      mime_out, sizeof(mime_out), &clip) != 0 ||
            !clip.ready || payload_fd < 0 || payload_len == 0) {
            if (payload_fd >= 0) close(payload_fd);
            fprintf(stderr, "synapse-continuity: clipboard send local read failed reason=%s\n",
                    clip.reason[0] ? clip.reason : "not-ready");
            return 2;
        }
        const char *send_mime = mime_ok(mime_out) ? mime_out : (req_mime ? req_mime : CLI_MIME_DEFAULT);
        char sha256[CONTINUITY_SHA256_HEX_LEN] = "";
        if (continuity_fd_sha256_hex(payload_fd, payload_len, sha256) != 0) {
            close(payload_fd);
            fputs("synapse-continuity: clipboard send sha256 failed\n", stderr);
            return 2;
        }

        if (use_crypto) {
            if (peer_id && resolve_peer_for_crypto(peer_id, host, sizeof(host), &port) != 0) {
                close(payload_fd);
                fputs("synapse-continuity: clipboard send --crypto could not resolve peer\n", stderr);
                return 2;
            }
            char sdir[SYNAPSE_PATH_MAX];
            char rpeer[64] = "";
            char rfp[CONTINUITY_FINGERPRINT_LEN] = "";
            char reason[64] = "";
            uint64_t sent_bytes = 0;
            int rc = (continuity_trust_state_dir(sdir, sizeof(sdir)) == 0)
                         ? continuity_crypto_client_send_fd(host, port, sdir, payload_fd, payload_len,
                                                            send_mime, NULL, sha256, true,
                                                            rpeer, sizeof(rpeer), rfp, sizeof(rfp),
                                                            &sent_bytes, reason, sizeof(reason))
                         : -1;
            close(payload_fd);
            if (rc != 0) {
                fprintf(stderr, "synapse-continuity: encrypted clipboard send rejected reason=%s\n",
                        reason[0] ? reason : "send-failed");
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("encrypted clipboard send ok: peer=%s mime=%s bytes=%llu sha256=%s trust=verified\n",
                       rpeer, send_mime, (unsigned long long)sent_bytes, sha256);
            } else {
                fputs("{\"schema\":\"synapse.continuity.clipboard-send/v1\",\"sent\":true,"
                      "\"encrypted\":true,\"trust\":\"verified\",\"originProven\":true,"
                      "\"remotePeerId\":", stdout);
                synapse_json_string(stdout, rpeer);
                fputs(",\"mime\":", stdout);
                synapse_json_string(stdout, send_mime);
                printf(",\"bytes\":%llu,\"sha256\":\"%s\"}\n",
                       (unsigned long long)sent_bytes, sha256);
            }
            return 0;
        }

        char target[CONTINUITY_ADDR_LEN] = "";
        uint16_t dialed_port = port;
        char reason[64] = "";
        int rc = peer_id
                     ? continuity_native_send_fd_to_peer(peer_id, payload_fd, payload_len,
                                                         send_mime, NULL, sha256,
                                                         target, sizeof(target), &dialed_port,
                                                         reason, sizeof(reason))
                     : continuity_native_client_send_fd(host, port, NULL, payload_fd, payload_len,
                                                        send_mime, NULL, sha256);
        close(payload_fd);
        if (rc != 0) {
            fprintf(stderr, "synapse-continuity: clipboard send failed reason=%s\n",
                    peer_id ? (reason[0] ? reason : "send-failed")
                            : continuity_native_peer_last_reason());
            return 2;
        }
        if (fmt == OUTPUT_TEXT) {
            printf("clipboard send ok: mime=%s bytes=%llu sha256=%s\n",
                   send_mime, (unsigned long long)payload_len, sha256);
        } else {
            fputs("{\"schema\":\"synapse.continuity.clipboard-send/v1\",\"sent\":true,"
                  "\"encrypted\":false,\"trust\":\"unattested\",\"originProven\":false,\"mime\":",
                  stdout);
            synapse_json_string(stdout, send_mime);
            printf(",\"bytes\":%llu,\"sha256\":\"%s\"}\n",
                   (unsigned long long)payload_len, sha256);
        }
        return 0;
    }
    if (strcmp(argv[1], "file") == 0 && argc >= 3 && strcmp(argv[2], "streams") == 0) {
        output_format fmt = format_after(argc, argv, 3);
        char sdir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0) return 2;
        synapse_file_stream_record items[SYNAPSE_FILE_STREAM_MAX_RECORDS];
        size_t count = 0U;
        if (synapse_fstr_load_all(sdir, items, &count) != 0) {
            fputs("synapse-continuity: file stream store corrupt\n", stderr);
            return 2;
        }
        return (fmt == OUTPUT_JSON ? synapse_fstr_write_list_json(stdout, items, count)
                                   : synapse_fstr_write_list_text(stdout, items, count)) == 0 ? 0 : 2;
    }
    if (strcmp(argv[1], "file") == 0 && argc >= 4 &&
        (strcmp(argv[2], "stream-pause") == 0 || strcmp(argv[2], "stream-cancel") == 0)) {
        bool cancel = (strcmp(argv[2], "stream-cancel") == 0);
        const char *tid = argv[3];
        char sdir[SYNAPSE_PATH_MAX], reason[64] = "";
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
            synapse_fstr_pause_or_cancel(sdir, tid, cancel, reason, sizeof(reason)) != 0) {
            fprintf(stderr, "synapse-continuity: %s failed: %s\n", argv[2], reason);
            return 2;
        }
        printf("{\"schema\":\"synapse.continuity.file-stream-control/v2\",\"transferId\":\"%s\",\"state\":\"%s\"}\n",
               tid, cancel ? "cancelled" : "paused");
        return 0;
    }
    if (strcmp(argv[1], "file") == 0 && argc >= 4 && strcmp(argv[2], "stream-save") == 0) {
        const char *tid = argv[3];
        const char *out_path = opt_value_after(argc, argv, 4, "--out");
        const char *dup_s = opt_value_after(argc, argv, 4, "--on-duplicate");
        synapse_dup_policy policy = SYNAPSE_DUP_RENAME;
        if (!out_path || (dup_s && !synapse_fstr_dup_policy_parse(dup_s, &policy))) {
            fputs("synapse-continuity: stream-save requires --out <path> [--on-duplicate rename|skip|overwrite]\n", stderr);
            return 2;
        }
        char sdir[SYNAPSE_PATH_MAX], final_path[1024] = "", action[32] = "", reason[64] = "";
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
            synapse_fstr_save(sdir, tid, out_path, policy, final_path, sizeof(final_path),
                              action, sizeof(action), reason, sizeof(reason)) != 0) {
            fprintf(stderr, "synapse-continuity: stream-save failed: %s\n", reason);
            return 2;
        }
        fputs("{\"schema\":\"" SYNAPSE_FILE_STREAM_SAVE_SCHEMA_V2 "\",\"transferId\":", stdout);
        synapse_json_string(stdout, tid);
        fputs(",\"action\":", stdout);
        synapse_json_string(stdout, action);
        fputs(",\"savedPath\":", stdout);
        synapse_json_string(stdout, final_path);
        fputs("}\n", stdout);
        return 0;
    }
    if (strcmp(argv[1], "file") == 0 && argc >= 3 && strcmp(argv[2], "stream-send") == 0) {
        const char *peer_id = NULL, *host = NULL, *tid_opt = NULL, *dup_s = "rename";
        const char *paths[32];
        size_t npaths = 0U;
        uint64_t port = 0U;
        for (int i = 3; i < argc; ++i) {
            if (strcmp(argv[i], "--peer") == 0 && i + 1 < argc) peer_id = argv[++i];
            else if (strcmp(argv[i], "--path") == 0 && i + 1 < argc && npaths < 32U) paths[npaths++] = argv[++i];
            else if (strcmp(argv[i], "--transfer-id") == 0 && i + 1 < argc) tid_opt = argv[++i];
            else if (strcmp(argv[i], "--on-duplicate") == 0 && i + 1 < argc) dup_s = argv[++i];
            else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) ++i;
            else if (strcmp(argv[i], "--crypto") == 0) { /* always encrypted */ }
            else if (!host) host = argv[i];
            else if (port == 0U && parse_u64_strict(argv[i], &port)) { /* ok */ }
            else { fputs("synapse-continuity: invalid stream-send arguments\n", stderr); return 2; }
        }
        if (npaths == 0U || (!peer_id && (!host || port == 0U || port > 65535U))) {
            fputs("synapse-continuity: stream-send requires --path <file|dir> and target\n", stderr);
            return 2;
        }
        char chost[256] = "";
        uint16_t cport = (uint16_t)port;
        if (host) snprintf(chost, sizeof(chost), "%s", host);
        if (peer_id && resolve_peer_for_crypto(peer_id, chost, sizeof(chost), &cport) != 0) {
            fputs("synapse-continuity: stream-send could not resolve peer\n", stderr);
            return 2;
        }
        char sdir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0) return 2;

        /* Flatten files & directories recursively (skipping symlinks for safety). */
        char file_abs[64][1024];
        char file_rel[64][512];
        size_t nfiles = 0U;
        for (size_t pi = 0U; pi < npaths && nfiles < 64U; ++pi) {
            struct stat st;
            if (lstat(paths[pi], &st) != 0) {
                fprintf(stderr, "synapse-continuity: cannot stat %s\n", paths[pi]);
                return 2;
            }
            if (S_ISREG(st.st_mode)) {
                const char *sl = strrchr(paths[pi], '/');
                snprintf(file_abs[nfiles], sizeof(file_abs[0]), "%s", paths[pi]);
                snprintf(file_rel[nfiles], sizeof(file_rel[0]), "%s", sl ? sl + 1 : paths[pi]);
                ++nfiles;
            } else if (S_ISDIR(st.st_mode)) {
                char stack_abs[32][1024], stack_rel[32][512];
                size_t top = 0U;
                const char *sl = strrchr(paths[pi], '/');
                snprintf(stack_abs[top], sizeof(stack_abs[0]), "%s", paths[pi]);
                snprintf(stack_rel[top], sizeof(stack_rel[0]), "%s", sl ? sl + 1 : paths[pi]);
                ++top;
                while (top > 0U && nfiles < 64U) {
                    --top;
                    char cur_abs[1024], cur_rel[512];
                    snprintf(cur_abs, sizeof(cur_abs), "%s", stack_abs[top]);
                    snprintf(cur_rel, sizeof(cur_rel), "%s", stack_rel[top]);
                    DIR *d = opendir(cur_abs);
                    if (!d) continue;
                    struct dirent *de;
                    while ((de = readdir(d)) != NULL && nfiles < 64U) {
                        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                        char ca[1024], cr[512];
                        int na = snprintf(ca, sizeof(ca), "%s/%s", cur_abs, de->d_name);
                        int nr = snprintf(cr, sizeof(cr), "%s/%s", cur_rel, de->d_name);
                        if (na <= 0 || (size_t)na >= sizeof(ca) || nr <= 0 || (size_t)nr >= sizeof(cr)) continue;
                        struct stat est;
                        if (lstat(ca, &est) != 0) continue;
                        if (S_ISREG(est.st_mode)) {
                            snprintf(file_abs[nfiles], sizeof(file_abs[0]), "%s", ca);
                            snprintf(file_rel[nfiles], sizeof(file_rel[0]), "%s", cr);
                            ++nfiles;
                        } else if (S_ISDIR(est.st_mode) && top < 32U) {
                            snprintf(stack_abs[top], sizeof(stack_abs[0]), "%s", ca);
                            snprintf(stack_rel[top], sizeof(stack_rel[0]), "%s", cr);
                            ++top;
                        }
                    }
                    closedir(d);
                }
            }
        }
        if (nfiles == 0U) {
            fputs("synapse-continuity: no regular files found to stream\n", stderr);
            return 2;
        }
        char batch_id[48];
        snprintf(batch_id, sizeof(batch_id), "batch-%llu-%04x",
                 (unsigned long long)time(NULL), (unsigned)(getpid() & 0xFFFF));
        uint64_t total_sent = 0U;
        fputs("{\"schema\":\"" SYNAPSE_FILE_STREAM_SEND_SCHEMA_V2 "\",\"batchId\":", stdout);
        synapse_json_string(stdout, batch_id);
        fputs(",\"files\":[", stdout);
        bool all_ok = true;
        for (size_t fi = 0U; fi < nfiles; ++fi) {
            char tid[48];
            if (tid_opt && nfiles == 1U) snprintf(tid, sizeof(tid), "%s", tid_opt);
            else snprintf(tid, sizeof(tid), "fstr-%llu-%02zu-%04x",
                          (unsigned long long)time(NULL), fi, (unsigned)(getpid() & 0xFFFF));
            char rpeer[64] = "", sha[65] = "", reason[64] = "";
            uint64_t sent = 0U, resumed = 0U, speed = 0U;
            int rc = continuity_crypto_file_stream_send(
                chost, cport, sdir, file_abs[fi], tid, batch_id, file_rel[fi],
                (uint32_t)fi, (uint32_t)nfiles, dup_s,
                rpeer, sizeof(rpeer), sha, sizeof(sha),
                &sent, &resumed, &speed, reason, sizeof(reason));
            if (fi > 0U) fputc(',', stdout);
            fputs("{\"transferId\":", stdout); synapse_json_string(stdout, tid);
            fputs(",\"relativePath\":", stdout); synapse_json_string(stdout, file_rel[fi]);
            printf(",\"ok\":%s,\"bytesSent\":%llu,\"resumedFrom\":%llu,\"speedBps\":%llu,\"sha256\":",
                   rc == 0 ? "true" : "false",
                   (unsigned long long)sent, (unsigned long long)resumed, (unsigned long long)speed);
            synapse_json_string(stdout, sha);
            fputs(",\"reason\":", stdout);
            synapse_json_string(stdout, reason);
            fputc('}', stdout);
            if (rc != 0) { all_ok = false; break; }
            total_sent += sent;
        }
        printf("],\"ok\":%s,\"totalBytesSent\":%llu}\n",
               all_ok ? "true" : "false", (unsigned long long)total_sent);
        return all_ok ? 0 : 2;
    }
    if (strcmp(argv[1], "file") == 0 && argc >= 3 && strcmp(argv[2], "send") == 0) {
        const char *peer_id = NULL;
        char host[CONTINUITY_ADDR_LEN] = "";
        uint16_t port = 0;
        if (resolve_dial_target(argc, argv, 3, &peer_id, host, sizeof(host), &port) != 0) {
            fputs("synapse-continuity: file send requires --peer <id> or <host> <port>\n", stderr);
            return 2;
        }
        const char *file_path = route_arg(argc, argv, 3, "--file");
        if (!file_path || !file_path[0]) {
            fputs("synapse-continuity: file send requires --file <path>\n", stderr);
            return 2;
        }
        const char *send_mime = route_arg(argc, argv, 3, "--mime");
        if (!send_mime) send_mime = "application/octet-stream";
        if (!mime_ok(send_mime)) {
            fputs("synapse-continuity: file send --mime is invalid\n", stderr);
            return 2;
        }
        char fname[CONTINUITY_FILE_NAME_LEN] = "";
        char sha256[CONTINUITY_SHA256_HEX_LEN] = "";
        uint64_t total_bytes = 0;
        if (continuity_file_basename_sanitize(file_path, fname, sizeof(fname)) != 0 ||
            continuity_path_sha256_hex(file_path, &total_bytes, sha256) != 0 ||
            total_bytes == 0 || total_bytes > CONTINUITY_NATIVE_MAX_TRANSFER) {
            fputs("synapse-continuity: file send source file is invalid, empty, or oversized\n",
                  stderr);
            return 2;
        }
        bool use_crypto = route_flag(argc, argv, 3, "--crypto");
        output_format fmt = format_after(argc, argv, 3);
        if (use_crypto) {
            if (peer_id && resolve_peer_for_crypto(peer_id, host, sizeof(host), &port) != 0) {
                fputs("synapse-continuity: file send --crypto could not resolve peer\n", stderr);
                return 2;
            }
            char sdir[SYNAPSE_PATH_MAX];
            char rpeer[64] = "";
            char rfp[CONTINUITY_FINGERPRINT_LEN] = "";
            char reason[64] = "";
            uint64_t sent_bytes = 0;
            int rc = (continuity_trust_state_dir(sdir, sizeof(sdir)) == 0)
                         ? continuity_crypto_client_send(host, port, sdir, file_path, send_mime, true,
                                                         rpeer, sizeof(rpeer), rfp, sizeof(rfp),
                                                         &sent_bytes, reason, sizeof(reason))
                         : -1;
            if (rc != 0) {
                fprintf(stderr, "synapse-continuity: encrypted file send rejected reason=%s\n",
                        reason[0] ? reason : "send-failed");
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("encrypted file send ok: peer=%s file=%s bytes=%llu sha256=%s trust=verified\n",
                       rpeer, fname, (unsigned long long)sent_bytes, sha256);
            } else {
                fputs("{\"schema\":\"synapse.continuity.file-send/v1\",\"sent\":true,"
                      "\"encrypted\":true,\"trust\":\"verified\",\"originProven\":true,"
                      "\"remotePeerId\":", stdout);
                synapse_json_string(stdout, rpeer);
                fputs(",\"fileName\":", stdout);
                synapse_json_string(stdout, fname);
                fputs(",\"mime\":", stdout);
                synapse_json_string(stdout, send_mime);
                printf(",\"bytes\":%llu,\"sha256\":\"%s\"}\n",
                       (unsigned long long)sent_bytes, sha256);
            }
            return 0;
        }
        char target[CONTINUITY_ADDR_LEN] = "";
        uint16_t dialed_port = port;
        char reason[64] = "";
        int rc = peer_id
                     ? continuity_native_send_to_peer(peer_id, file_path, send_mime,
                                                      target, sizeof(target), &dialed_port,
                                                      reason, sizeof(reason))
                     : continuity_native_client_send(host, port, NULL, file_path, send_mime);
        if (rc != 0) {
            fprintf(stderr, "synapse-continuity: file send failed reason=%s\n",
                    peer_id ? (reason[0] ? reason : "send-failed")
                            : continuity_native_peer_last_reason());
            return 2;
        }
        if (fmt == OUTPUT_TEXT) {
            printf("file send ok: file=%s bytes=%llu sha256=%s\n",
                   fname, (unsigned long long)total_bytes, sha256);
        } else {
            fputs("{\"schema\":\"synapse.continuity.file-send/v1\",\"sent\":true,"
                  "\"encrypted\":false,\"trust\":\"unattested\",\"originProven\":false,"
                  "\"fileName\":", stdout);
            synapse_json_string(stdout, fname);
            fputs(",\"mime\":", stdout);
            synapse_json_string(stdout, send_mime);
            printf(",\"bytes\":%llu,\"sha256\":\"%s\"}\n",
                   (unsigned long long)total_bytes, sha256);
        }
        return 0;
    }
    if (strcmp(argv[1], "clipboard") == 0 && argc >= 3 && strcmp(argv[2], "write") == 0) {
        const char *in = route_arg(argc, argv, 3, "--in");
        const char *mime = route_arg(argc, argv, 3, "--mime");
        if (!in || !mime) {
            fputs("synapse-continuity: clipboard write requires --in <file> --mime <mime>\n", stderr);
            return 2;
        }
        int payload_fd = -1;
        uint64_t payload_len = 0;
        bool via_broker = false;
        for (int k = 3; k < argc; k++)
            if (strcmp(argv[k], "--via-broker") == 0) via_broker = true;
        if (via_broker) {
            /* Hand the payload to the broker as a sealed descriptor instead of
             * letting this client open the compositor itself: the bytes then
             * never enter argv, the environment or a world-readable file. */
            uint64_t handed = 0;
            payload_fd = continuity_payload_fd_from_path(in, &handed);
            if (payload_fd < 0) {
                fputs("synapse-continuity: cannot prepare payload descriptor\n", stderr);
                return 2;
            }
            char sock_path[SYNAPSE_PATH_MAX];
            if (continuity_socket_path(sock_path, sizeof(sock_path)) != 0 ||
                !continuity_socket_live(sock_path)) {
                close(payload_fd);
                fputs("synapse-continuity: broker is not reachable\n", stderr);
                return 2;
            }
            char params[CONTINUITY_MIME_LEN * 2 + 64];
            /* The MIME is a machine field, so it must be escaped before it
             * rides inside a JSON document. */
            char escaped[CONTINUITY_MIME_LEN * 2];
            size_t w = 0;
            for (const char *c = mime; *c && w + 2 < sizeof(escaped); c++) {
                if (*c == '"' || *c == '\\') escaped[w++] = '\\';
                escaped[w++] = *c;
            }
            escaped[w] = '\0';
            snprintf(params, sizeof(params), "{\"mime\":\"%s\"}", escaped);
            char *resp = malloc(256U * 1024U);
            if (!resp) {
                close(payload_fd);
                fputs("synapse-continuity: out of memory\n", stderr);
                return 2;
            }
            int mrc = continuity_client_message(sock_path, "clipboard.write", params, payload_fd,
                                                resp, 256U * 1024U);
            close(payload_fd);
            if (mrc != 0) {
                free(resp);
                fputs("synapse-continuity: broker write failed\n", stderr);
                return 2;
            }
            fputs(resp, stdout);
            bool retained = false;
            (void)continuity_msg_bool((const uint8_t *)resp, strlen(resp), "retained", &retained);
            free(resp);
            return retained ? 0 : 1;
        }
        if (load_payload(in, &payload_fd, &payload_len) != 0) {
            fputs("synapse-continuity: cannot load clipboard payload\n", stderr);
            return 2;
        }
        continuity_clipboard_status status;
        int rc = continuity_clipboard_write(mime, payload_fd, payload_len, &status);
        close(payload_fd);
        /* An accepted payload is one the compositor actually pulled. Reporting
         * success when nothing pulled it would make every capability test
         * pass on a compositor without a clipboard manager while the payload
         * is already gone. */
        if (continuity_print_clipboard(&status, format_after(argc, argv, 3)) != 0) return 2;
        return (rc == 0 && status.retained) ? 0 : 1;
    }
    if (strcmp(argv[1], "clipboard") == 0 && argc >= 3 && strcmp(argv[2], "read") == 0) {
        const char *out_path = route_arg(argc, argv, 3, "--out");
        const char *mime = route_arg(argc, argv, 3, "--mime");
        if (!out_path) {
            fputs("synapse-continuity: clipboard read requires --out <file>\n", stderr);
            return 2;
        }
        continuity_clipboard_status status;
        int payload_fd = -1;
        uint64_t payload_len = 0;
        char mime_out[64];
        if (continuity_clipboard_read(mime ? mime : CLI_MIME_DEFAULT, &payload_fd, &payload_len,
                                      mime_out, sizeof(mime_out), &status) != 0) {
            fputs("synapse-continuity: clipboard read failed\n", stderr);
            return 2;
        }
        if (status.ready && payload_fd >= 0) {
            int dst = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_EXCL, 0600);
            if (dst < 0 || continuity_clipboard_copy(payload_fd, payload_len, dst) != 0) {
                if (dst >= 0) {
                    close(dst);
                    unlink(out_path);
                }
                close(payload_fd);
                fputs("synapse-continuity: cannot write clipboard output\n", stderr);
                return 2;
            }
            close(dst);
            close(payload_fd);
            printf("{\"schema\":\"synapse.continuity.clipboard.read/v1\",\"ready\":true,\"mime\":");
            synapse_json_string(stdout, mime_out);
            printf(",\"bytes\":%llu}\n", (unsigned long long)payload_len);
            return 0;
        }
        return continuity_print_clipboard(&status, OUTPUT_JSON);
    }

    if (strcmp(argv[1], "clipboard") == 0 && argc >= 3 && strcmp(argv[2], "history") == 0) {
        char sdir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0) {
            fputs("synapse-continuity: cannot resolve state dir\n", stderr);
            return 2;
        }
        const char *sub = (argc >= 4) ? argv[3] : "list";
        if (strcmp(sub, "list") == 0) {
            const char *query = NULL, *kind = "all";
            bool include_preview = false;
            for (int i = 4; i < argc; ++i) {
                if (strcmp(argv[i], "--query") == 0 && i + 1 < argc) query = argv[++i];
                else if (strcmp(argv[i], "--kind") == 0 && i + 1 < argc) kind = argv[++i];
                else if (strcmp(argv[i], "--include-preview") == 0) include_preview = true;
            }
            return synapse_cliphist_write_json(stdout, sdir, query, kind, include_preview) == 0 ? 0 : 2;
        }
        if (strcmp(sub, "add") == 0) {
            const char *mime = "text/plain", *fpath = NULL, *origin = "local", *hint = NULL;
            for (int i = 4; i < argc; ++i) {
                if (strcmp(argv[i], "--mime") == 0 && i + 1 < argc) mime = argv[++i];
                else if (strcmp(argv[i], "--file") == 0 && i + 1 < argc) fpath = argv[++i];
                else if (strcmp(argv[i], "--origin") == 0 && i + 1 < argc) origin = argv[++i];
                else if (strcmp(argv[i], "--sensitive-hint") == 0 && i + 1 < argc) hint = argv[++i];
            }
            if (!fpath || !fpath[0]) {
                fputs("{\"error\":\"missing-file\"}\n", stderr);
                return 2;
            }
            FILE *fp = fopen(fpath, "rb");
            if (!fp) { fputs("{\"error\":\"file-open\"}\n", stderr); return 2; }
            if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 2; }
            long fsz = ftell(fp);
            if (fsz <= 0 || (size_t)fsz > SYNAPSE_CLIPSYNC_MAX_BYTES) { fclose(fp); fputs("{\"error\":\"payload-bounds\"}\n", stderr); return 2; }
            rewind(fp);
            uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
            if (!buf) { fclose(fp); return 2; }
            size_t got = fread(buf, 1U, (size_t)fsz, fp);
            fclose(fp);
            if (got != (size_t)fsz) { free(buf); return 2; }
            synapse_cliphist_entry ent;
            char reason[64] = "";
            int rc = synapse_cliphist_record(sdir, origin, origin, mime, buf, got, hint,
                                             (uint64_t)time(NULL), &ent, reason, sizeof(reason));
            free(buf);
            if (rc != 0) {
                fprintf(stderr, "{\"error\":\"%s\"}\n", reason[0] ? reason : "record-failed");
                return 2;
            }
            printf("{\"schema\":\"%s\",\"id\":\"%s\",\"kind\":\"%s\",\"bytes\":%llu,\"width\":%u,\"height\":%u,\"reason\":\"%s\"}\n",
                   SYNAPSE_CLIPHIST_SCHEMA_V1, ent.id, ent.kind, (unsigned long long)ent.bytes,
                   ent.width, ent.height, reason[0] ? reason : "ok");
            return 0;
        }
        if (strcmp(sub, "pin") == 0 && argc >= 5) {
            bool pinned = true;
            for (int i = 5; i < argc; ++i) {
                if (strcmp(argv[i], "--unpin") == 0) pinned = false;
            }
            if (synapse_cliphist_set_pin(sdir, argv[4], pinned) != 0) {
                fputs("{\"error\":\"not-found\"}\n", stderr);
                return 2;
            }
            printf("{\"schema\":\"%s\",\"id\":\"%s\",\"pinned\":%s}\n",
                   SYNAPSE_CLIPHIST_SCHEMA_V1, argv[4], pinned ? "true" : "false");
            return 0;
        }
        if (strcmp(sub, "delete") == 0 && argc >= 5) {
            if (synapse_cliphist_delete(sdir, argv[4]) != 0) {
                fputs("{\"error\":\"not-found\"}\n", stderr);
                return 2;
            }
            printf("{\"schema\":\"%s\",\"id\":\"%s\",\"deleted\":true}\n",
                   SYNAPSE_CLIPHIST_SCHEMA_V1, argv[4]);
            return 0;
        }
        if (strcmp(sub, "clear") == 0) {
            bool include_pinned = false;
            for (int i = 4; i < argc; ++i) {
                if (strcmp(argv[i], "--all") == 0) include_pinned = true;
            }
            if (synapse_cliphist_clear(sdir, include_pinned) != 0) return 2;
            printf("{\"schema\":\"%s\",\"cleared\":true,\"includePinned\":%s}\n",
                   SYNAPSE_CLIPHIST_SCHEMA_V1, include_pinned ? "true" : "false");
            return 0;
        }
        if (strcmp(sub, "restore") == 0 && argc >= 5) {
            const char *out_path = NULL;
            for (int i = 5; i < argc; ++i) {
                if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
            }
            synapse_cliphist_entry ent;
            char reason[64] = "";
            if (synapse_cliphist_restore(sdir, argv[4], out_path, &ent, reason, sizeof(reason)) != 0) {
                fprintf(stderr, "{\"error\":\"%s\"}\n", reason[0] ? reason : "restore-failed");
                return 2;
            }
            if ((!out_path || !out_path[0]) && getenv("WAYLAND_DISPLAY") != NULL && ent.spool_path[0]) {
                int sfd = open(ent.spool_path, O_RDONLY | O_CLOEXEC);
                if (sfd >= 0) {
                    pid_t cpid = fork();
                    if (cpid == 0) {
                        (void)dup2(sfd, STDIN_FILENO);
                        close(sfd);
                        int devnull = open("/dev/null", O_WRONLY);
                        if (devnull >= 0) {
                            (void)dup2(devnull, STDOUT_FILENO);
                            (void)dup2(devnull, STDERR_FILENO);
                            close(devnull);
                        }
                        if (strcmp(ent.mime, "text/plain") == 0 ||
                            strcmp(ent.mime, "text/plain;charset=utf-8") == 0) {
                            char *const wargv[] = {"wl-copy", NULL};
                            execvp("wl-copy", wargv);
                        } else {
                            char *const wargv[] = {"wl-copy", "--type", ent.mime, NULL};
                            execvp("wl-copy", wargv);
                        }
                        _exit(127);
                    }
                    close(sfd);
                    if (cpid > 0) {
                        int wstatus = 0;
                        while (waitpid(cpid, &wstatus, 0) < 0 && errno == EINTR) {}
                    }
                }
            }
            printf("{\"schema\":\"%s\",\"id\":\"%s\",\"restored\":true,\"mime\":\"%s\",\"bytes\":%llu}\n",
                   SYNAPSE_CLIPHIST_SCHEMA_V1, ent.id, ent.mime, (unsigned long long)ent.bytes);
            return 0;
        }
        fputs("synapse-continuity: unknown clipboard history subcommand\n", stderr);
        return 2;
    }

    if (strcmp(argv[1], "message") == 0 && argc >= 4 && strcmp(argv[2], "notify") == 0) {
        const char *token = argv[3];
        if (!message_token_ok(token)) {
            fputs("synapse-continuity: invalid message token\n", stderr);
            return 2;
        }
        char state_path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(state_path, sizeof(state_path)) != 0) {
            fputs("synapse-continuity: message notify failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, state_path) != 0) {
            fputs("synapse-continuity: message notify load failed\n", stderr);
            return 2;
        }
        continuity_message msg;
        if (continuity_state_find_message(&state, token, &msg) != 0) {
            fprintf(stderr, "synapse-continuity: unknown message %s\n", token);
            return 2;
        }
        /* Presenting is a desktop-session mutation, so it happens here in the
         * session helper and never inside the broker, which owns state but
         * must not open a session bus. Asking the daemon to show something the
         * operator named is the consent for this path. */
        char summary[CONTINUITY_MESSAGE_TITLE_LEN + CONTINUITY_PEER_ID_LEN + 16];
        if (msg.title[0])
            snprintf(summary, sizeof(summary), "%s", msg.title);
        else
            snprintf(summary, sizeof(summary), "Message from %s", msg.peer);
        char reason[64];
        uint32_t notify_id = 0;
        if (continuity_notify_present(SYNAPSE_NOTIFY_APP, "", summary, msg.body, &notify_id,
                                     reason, sizeof(reason)) != 0) {
            fprintf(stderr, "synapse-continuity: message notify failed: %s\n",
                    reason[0] ? reason : "notify-refused");
            return 2;
        }
        /* The notification daemon accepted the presentation; the broker records
         * the fact when it is running, and the direct path writes the same
         * field itself when there is no broker. */
        char sock_path[SYNAPSE_PATH_MAX];
        if (continuity_socket_path(sock_path, sizeof(sock_path)) == 0 &&
            continuity_socket_live(sock_path)) {
            char params[256];
            snprintf(params, sizeof(params), "{\"id\":\"%s\",\"notifyId\":%u}", token,
                     (unsigned)notify_id);
            char *resp = malloc(1U * 1024U * 1024U);
            if (!resp) {
                fputs("synapse-continuity: out of memory\n", stderr);
                return 2;
            }
            if (continuity_client_message(sock_path, "message.notify", params, -1, resp,
                                         1U * 1024U * 1024U) != 0) {
                free(resp);
                /* The notification is already on screen: a broker that cannot
                 * be reached is reported as a bookkeeping failure, not as a
                 * failed presentation. */
                fputs("synapse-continuity: notification shown, broker unavailable to record it\n",
                      stderr);
                return 2;
            }
            /* notifiedBy describes who presented ("session"); recordedBy
             * describes who stored the fact. Checking the first for "broker"
             * would make a successful recording look like a refusal. */
            char ok[32];
            int accepted = continuity_msg_string((const uint8_t *)resp, strlen(resp), "recordedBy",
                                                ok, sizeof(ok)) == 0 &&
                           strcmp(ok, "broker") == 0;
            if (!accepted) {
                char err[64];
                err[0] = '\0';
                if (continuity_msg_string((const uint8_t *)resp, strlen(resp), "code", err,
                                         sizeof(err)) == 0 && err[0])
                    fprintf(stderr, "synapse-continuity: notification shown, broker refused to "
                                    "record it: %s\n", err);
                else
                    fputs("synapse-continuity: notification shown, broker refused to record it\n",
                          stderr);
                free(resp);
                return 2;
            }
            output_format fmt_b = OUTPUT_JSON;
            for (int k = 4; k < argc; k++)
                if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                    fmt_b = OUTPUT_TEXT;
            if (fmt_b == OUTPUT_TEXT)
                printf("message %s notified by the desktop session (id %u), recorded by broker\n",
                       token, (unsigned)notify_id);
            else
            printf("{\"schema\":\"synapse.continuity.message-notify/v1\",\"id\":\"%s\","
                   "\"notified\":true,\"notifyId\":%u,\"notifiedBy\":\"session\","
                   "\"recordedBy\":\"broker\"}\n", token, (unsigned)notify_id);
            free(resp);
            return 0;
        }
        if (continuity_state_mark_notified(&state, token, (uint64_t)time(NULL), notify_id) != 0) {
            fputs("synapse-continuity: notification shown, state update failed\n", stderr);
            return 2;
        }
        if (continuity_state_save(&state, state_path) != 0) {
            fputs("synapse-continuity: notification shown, state save failed\n", stderr);
            return 2;
        }
        output_format fmt_d = OUTPUT_JSON;
        for (int k = 4; k < argc; k++)
            if (strcmp(argv[k], "--format") == 0 && k + 1 < argc && strcmp(argv[k + 1], "text") == 0)
                fmt_d = OUTPUT_TEXT;
        if (fmt_d == OUTPUT_TEXT)
            printf("message %s notified by the desktop session (id %u)\n", token,
                   (unsigned)notify_id);
        else
            printf("{\"schema\":\"synapse.continuity.message-notify/v1\",\"id\":\"%s\","
                   "\"notified\":true,\"notifyId\":%u,\"notifiedBy\":\"session\","
                   "\"recordedBy\":\"direct\"}\n", token, (unsigned)notify_id);
        return 0;
    }
    if (strcmp(argv[1], "peers") == 0 && argc >= 3 && strcmp(argv[2], "status") == 0) {
        /* The peer-chosen status documents we received, keyed by the peer
         * identifier rather than by the hostname the peer claims. */
        char path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(path, sizeof(path)) != 0) {
            fputs("synapse-continuity: peers status failed\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, path) != 0) {
            fputs("synapse-continuity: peers status load failed\n", stderr);
            return 2;
        }
        return continuity_print_peer_status(&state, format_after(argc, argv, 3));
    }
    if (strcmp(argv[1], "peers") == 0 && argc >= 3 && strcmp(argv[2], "media") == 0) {
        output_format fmt;
        if (continuity_parse_format(argc, argv, 3, &fmt) != 0) {
            fputs("synapse-continuity: invalid peers media format\n", stderr);
            return 2;
        }
        char sdir[SYNAPSE_PATH_MAX];
        if (continuity_trust_state_dir(sdir, sizeof(sdir)) != 0 ||
            continuity_peer_media_print(sdir, fmt) != 0) {
            fputs("synapse-continuity: peers media load failed\n", stderr);
            return 2;
        }
        return 0;
    }
    if (strcmp(argv[1], "media") == 0) {
        if (argc >= 3 && strcmp(argv[2], "players") == 0) {
            output_format media_format;
            if (continuity_parse_format(argc, argv, 3, &media_format) != 0) {
                fputs("synapse-continuity: invalid media output format\n", stderr);
                continuity_usage(stderr);
                return 2;
            }
            continuity_media_inventory inventory;
            if (continuity_media_probe(&inventory) != 0) {
                fputs("synapse-continuity: media inventory failed\n", stderr);
                return 2;
            }
            return continuity_print_media_inventory(&inventory, media_format);
        }
        if (argc >= 5 && strcmp(argv[2], "command") == 0) {
            const char *player_id = argv[3];
            const char *action = argv[4];
            bool seek_action = strcmp(action, "seek-relative") == 0 || strcmp(action, "seek-to") == 0;
            bool simple_action = strcmp(action, "play") == 0 || strcmp(action, "pause") == 0 ||
                                 strcmp(action, "play-pause") == 0 ||
                                 strcmp(action, "stop") == 0 || strcmp(action, "next") == 0 ||
                                 strcmp(action, "previous") == 0;
            int64_t argument = 0;
            int format_start = 5;
            if (!seek_action && !simple_action) {
                fputs("synapse-continuity: unknown media action\n", stderr);
                continuity_usage(stderr);
                return 2;
            }
            if (seek_action) {
                if (argc < 6 || !argv[5] || !*argv[5]) {
                    fputs("synapse-continuity: media seek requires seconds\n", stderr);
                    continuity_usage(stderr);
                    return 2;
                }
                const char *number = argv[5];
                const char *digits = number;
                if (*digits == '-' || *digits == '+') digits++;
                if (!*digits) {
                    fputs("synapse-continuity: invalid media seek seconds\n", stderr);
                    return 2;
                }
                for (const char *cursor = digits; *cursor; cursor++) {
                    if (*cursor < '0' || *cursor > '9') {
                        fputs("synapse-continuity: invalid media seek seconds\n", stderr);
                        return 2;
                    }
                }
                errno = 0;
                char *end = NULL;
                long long parsed = strtoll(number, &end, 10);
                if (errno != 0 || !end || *end != '\0' ||
                    parsed < (long long)INT64_MIN || parsed > (long long)INT64_MAX) {
                    fputs("synapse-continuity: invalid media seek seconds\n", stderr);
                    return 2;
                }
                argument = (int64_t)parsed;
                format_start = 6;
            }
            output_format media_format;
            if (continuity_parse_format(argc, argv, format_start, &media_format) != 0) {
                fputs("synapse-continuity: invalid media output format\n", stderr);
                continuity_usage(stderr);
                return 2;
            }
            continuity_media_command_result result;
            if (continuity_media_command(player_id, action, argument, &result) != 0) {
                fputs("synapse-continuity: media command failed\n", stderr);
                return 2;
            }
            (void)continuity_print_media_command(&result, media_format);
            return result.accepted ? 0 : 1;
        }
        if (argc >= 3 && strcmp(argv[2], "send") == 0) {
            const char *peer_id = route_arg(argc, argv, 3, "--peer");
            bool use_crypto = route_flag(argc, argv, 3, "--crypto");
            const char *host = NULL;
            uint16_t port = 0;
            if (!peer_id) {
                for (int k = 3; k + 1 < argc; ++k) {
                    if (argv[k][0] == '-') {
                        if (strcmp(argv[k], "--format") == 0) ++k;
                        continue;
                    }
                    host = argv[k];
                    unsigned long raw_p = strtoul(argv[k + 1], NULL, 10);
                    if (raw_p > 0 && raw_p <= 65535 && argv[k + 1][0] != '0') {
                        port = (uint16_t)raw_p;
                    }
                    break;
                }
                if (!host || port == 0) {
                    fputs("synapse-continuity: media send requires --peer <id> or <host> <port>\n",
                          stderr);
                    return 2;
                }
            }
            continuity_media_inventory inv;
            char self_id[CONTINUITY_PEER_ID_LEN];
            char doc[CONTINUITY_MEDIA_DOC_MAX + 1];
            if (continuity_machine_identity(self_id, sizeof(self_id)) != 0 ||
                continuity_media_probe(&inv) != 0 ||
                continuity_peer_media_report_write(&inv, self_id, (uint64_t)time(NULL),
                                                   doc, sizeof(doc)) != 0) {
                fputs("synapse-continuity: media report build failed\n", stderr);
                return 2;
            }
            char spool[SYNAPSE_PATH_MAX];
            if (spool_write(doc, spool, sizeof(spool)) != 0) {
                fputs("synapse-continuity: media spool failed\n", stderr);
                return 2;
            }
            output_format fmt = format_after(argc, argv, 3);
            if (use_crypto) {
                char dial_host[CONTINUITY_ADDR_LEN] = "";
                uint16_t dial_port = port;
                if (peer_id) {
                    continuity_peer_discovery disc;
                    bool found = false;
                    if (continuity_peer_discover(&disc) == 0) {
                        for (size_t i = 0; i < disc.count; ++i) {
                            if (strcmp(disc.peers[i].peer_id, peer_id) == 0 &&
                                disc.peers[i].address[0] && disc.peers[i].port > 0) {
                                snprintf(dial_host, sizeof(dial_host), "%s", disc.peers[i].address);
                                dial_port = disc.peers[i].port;
                                found = true;
                                break;
                            }
                        }
                    }
                    if (!found) {
                        unlink(spool);
                        fputs("synapse-continuity: media send --crypto could not resolve peer\n", stderr);
                        return 2;
                    }
                } else {
                    snprintf(dial_host, sizeof(dial_host), "%s", host);
                }
                char sdir[SYNAPSE_PATH_MAX];
                char rpeer[64] = "";
                char rfp[CONTINUITY_FINGERPRINT_LEN] = "";
                char reason[64] = "";
                uint64_t bytes = 0;
                int rc = (continuity_trust_state_dir(sdir, sizeof(sdir)) == 0)
                             ? continuity_crypto_client_send(dial_host, dial_port, sdir,
                                                             spool, CONTINUITY_MEDIA_MIME, true,
                                                             rpeer, sizeof(rpeer), rfp, sizeof(rfp),
                                                             &bytes, reason, sizeof(reason))
                             : -1;
                unlink(spool);
                if (rc != 0) {
                    fprintf(stderr, "synapse-continuity: encrypted media send rejected reason=%s\n",
                            reason[0] ? reason : "send-failed");
                    return 2;
                }
                if (fmt == OUTPUT_TEXT) {
                    printf("encrypted media send ok: peer=%s players=%zu bytes=%llu trust=verified\n",
                           rpeer, inv.count, (unsigned long long)bytes);
                } else {
                    printf("{\"schema\":\"synapse.continuity.media-send/v1\",\"sent\":true,"
                           "\"encrypted\":true,\"trust\":\"verified\",\"originProven\":true,"
                           "\"remotePeerId\":\"%s\",\"players\":%zu,\"bytes\":%llu}\n",
                           rpeer, inv.count, (unsigned long long)bytes);
                }
                return 0;
            }
            char target[CONTINUITY_ADDR_LEN] = "";
            uint16_t dialed_port = port;
            char reason[64] = "";
            int rc = peer_id
                         ? continuity_native_send_to_peer(peer_id, spool, CONTINUITY_MEDIA_MIME,
                                                          target, sizeof(target), &dialed_port,
                                                          reason, sizeof(reason))
                         : continuity_native_client_send(host, port, NULL, spool,
                                                         CONTINUITY_MEDIA_MIME);
            unlink(spool);
            if (rc != 0) {
                fprintf(stderr, "synapse-continuity: media send failed reason=%s\n",
                        peer_id ? (reason[0] ? reason : "send-failed")
                                : continuity_native_peer_last_reason());
                return 2;
            }
            if (fmt == OUTPUT_TEXT) {
                printf("media send ok: players=%zu bytes=%zu\n", inv.count, strlen(doc));
            } else {
                printf("{\"schema\":\"synapse.continuity.media-send/v1\",\"sent\":true,"
                       "\"encrypted\":false,\"trust\":\"unattested\",\"originProven\":false,"
                       "\"players\":%zu,\"bytes\":%zu}\n",
                       inv.count, strlen(doc));
            }
            return 0;
        }
        fputs("synapse-continuity: media requires players, command, or send\n", stderr);
        continuity_usage(stderr);
        return 2;
    }

    output_format format;
    if (continuity_parse_format(argc, argv, 2, &format) != 0) {
        fputs("synapse-continuity: invalid arguments or output format\n", stderr);
        continuity_usage(stderr);
        return 2;
    }

    if (strcmp(argv[1], "device") == 0) {
        /* Read-only inventory of this machine: nothing here mutates, contacts
         * a peer or opens a session bus. */
        continuity_device device;
        if (continuity_device_probe(&device) != 0) {
            fputs("synapse-continuity: device probe failed\n", stderr);
            return 2;
        }
        return continuity_print_device(&device, format);
    }
    if (strcmp(argv[1], "status") == 0 || strcmp(argv[1], "providers") == 0) {
        continuity_inventory inventory;
        continuity_inventory_probe(&inventory);
        return strcmp(argv[1], "status") == 0 ? continuity_print_status(&inventory, format)
                                                : continuity_print_providers(&inventory, format);
    }
    if (strcmp(argv[1], "capabilities") == 0) return continuity_print_capabilities(format);
    if (strcmp(argv[1], "peers") == 0) {
        continuity_peer_discovery peers;
        (void)continuity_peer_discover(&peers);
        char path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(path, sizeof(path)) == 0) {
            continuity_state state;
            if (continuity_state_load_or_init(&state, path) == 0) {
                (void)continuity_state_sync_peers(&state, &peers);
                (void)continuity_state_save(&state, path);
            }
        }
        return continuity_print_peers_discovery(&peers, format);
    }
    if (strcmp(argv[1], "routes") == 0) return continuity_print_routes(format);

    if (strcmp(argv[1], "clipboard") == 0) {
        continuity_clipboard_status status;
        if (continuity_clipboard_probe(&status) != 0) {
            fputs("synapse-continuity: clipboard probe failed\n", stderr);
            return 2;
        }
        return continuity_print_clipboard(&status, format);
    }

    if (strcmp(argv[1], "state") == 0) {
        char path[SYNAPSE_PATH_MAX];
        if (continuity_state_path(path, sizeof(path)) != 0) {
            fputs("synapse-continuity: cannot resolve state path\n", stderr);
            return 2;
        }
        continuity_state state;
        if (continuity_state_load_or_init(&state, path) != 0) {
            fputs("synapse-continuity: invalid canonical state\n", stderr);
            return 2;
        }
        return continuity_print_state(&state, format);
    }
    if (strcmp(argv[1], "loopback") == 0) {
        continuity_loopback_report report;
        if (continuity_loopback_run(&report) != 0) {
            fputs("synapse-continuity: loopback fixture failed\n", stderr);
            return 2;
        }
        return continuity_print_loopback(&report, format);
    }

    fputs("synapse-continuity: unknown read-only command\n", stderr);
    continuity_usage(stderr);
    return 2;
}
