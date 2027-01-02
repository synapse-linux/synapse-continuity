// SPDX-License-Identifier: MIT
// Cross-platform C17 CLI & JSON contract host (synapse-continuity / synapse-continuity.exe)
// for Windows 10/11, macOS, and Universal Linux. Consumed identically by the Qt6 QML
// graphical surfaces and the standalone Win32 native GUI.

#include "capability_registry.h"
#include "pairing_grants.h"
#include "synapse/continuity_handoff_sdk.h"
#include "file_stream_v2.h"
#include "sc_crypto.h"
#include "sc_json.h"
#include "sc_platform.h"
#include "sc_wire.h"
#include "../clipboard_sync_v2.h"
#include "../input_topology_v2.h"
#include "../agent_automation_v1.h"
#include <time.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#endif

typedef struct {
    char disk_path[1024];
    char rel_path[512];
} sc_stream_item;

static bool sc_path_is_dir(const char *path) {
#if defined(_WIN32)
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           (a & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
#else
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static void sc_collect_dir_files(const char *dir_path, const char *rel_prefix,
                                 sc_stream_item *out, size_t *count, size_t max_out, int depth) {
    if (!dir_path || !out || !count || *count >= max_out || depth > 16) return;
#if defined(_WIN32)
    char pattern[1050];
    snprintf(pattern, sizeof(pattern), "%s\\*", dir_path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char child[1024], rel[512];
        snprintf(child, sizeof(child), "%s\\%s", dir_path, fd.cFileName);
        if (rel_prefix && rel_prefix[0]) snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, fd.cFileName);
        else snprintf(rel, sizeof(rel), "%s", fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            sc_collect_dir_files(child, rel, out, count, max_out, depth + 1);
        } else if (*count < max_out) {
            snprintf(out[*count].disk_path, sizeof(out[*count].disk_path), "%s", child);
            snprintf(out[*count].rel_path, sizeof(out[*count].rel_path), "%s", rel);
            (*count)++;
        }
    } while (*count < max_out && FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *dp = opendir(dir_path);
    if (!dp) return;
    struct dirent *de;
    while (*count < max_out && (de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char child[1024], rel[512];
        snprintf(child, sizeof(child), "%s/%s", dir_path, de->d_name);
        if (rel_prefix && rel_prefix[0]) snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, de->d_name);
        else snprintf(rel, sizeof(rel), "%s", de->d_name);
        struct stat st;
        if (lstat(child, &st) != 0 || S_ISLNK(st.st_mode)) continue;
        if (S_ISDIR(st.st_mode)) {
            sc_collect_dir_files(child, rel, out, count, max_out, depth + 1);
        } else if (S_ISREG(st.st_mode) && *count < max_out) {
            snprintf(out[*count].disk_path, sizeof(out[*count].disk_path), "%s", child);
            snprintf(out[*count].rel_path, sizeof(out[*count].rel_path), "%s", rel);
            (*count)++;
        }
    }
    closedir(dp);
#endif
}

static int print_err(bool as_json, const char *err_code) {
    if (as_json) {
        printf("{\"schema\":\"synapse.continuity.error/v1\",\"error\":");
        sc_json_fprint_escaped(stdout, err_code ? err_code : "failed");
        printf("}\n");
    } else {
        fprintf(stderr, "synapse-continuity: %s\n", err_code ? err_code : "failed");
    }
    return 1;
}

static bool has_json_flag(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--format") == 0 && i + 1 < argc && strcmp(argv[i + 1], "json") == 0)
            return true;
        if (strcmp(argv[i], "--json") == 0)
            return true;
    }
    return false;
}

static const char *opt_val(int argc, char **argv, const char *flag, const char *def_val) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], flag) == 0) return argv[i + 1];
    }
    return def_val;
}

static bool has_flag(int argc, char **argv, const char *flag) {
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], flag) == 0) return true;
    }
    return false;
}

static sc_json *load_store(const char *state_dir, const char *fname, const char *schema) {
    char path[SC_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", state_dir, fname);
    size_t len = 0U;
    uint8_t *buf = sc_read_file_bounded(path, 512U * 1024U, &len);
    if (!buf) return NULL;
    sc_json *doc = sc_json_parse((const char *)buf, len);
    free(buf);
    if (!doc || strcmp(sc_json_obj_str(doc, "schema", ""), schema) != 0) {
        sc_json_free(doc);
        return NULL;
    }
    return doc;
}

static bool save_store(const char *state_dir, const char *fname, const sc_json *doc) {
    size_t len = 0U;
    char *txt = sc_json_stringify(doc, &len);
    if (!txt) return false;
    char path[SC_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", state_dir, fname);
    bool ok = sc_write_file_atomic_private(path, txt, len);
    free(txt);
    return ok;
}

static bool save_peer_endpoint(const char *state_dir, const char *peer_id,
                               const char *host, uint16_t port) {
    if (!sc_peer_id_valid(peer_id) || !host || !host[0] || port == 0U) return false;
    sc_json *doc = load_store(state_dir, "endpoints.json", "synapse.continuity.endpoints/v1");
    if (!doc) {
        doc = sc_json_new_object();
        sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.endpoints/v1"));
        sc_json_object_set(doc, "endpoints", sc_json_new_array());
    }
    sc_json *eps = sc_json_object_get_mut(doc, "endpoints");
    bool updated = false;
    for (size_t i = 0; i < sc_json_array_len(eps); ++i) {
        sc_json *e = sc_json_array_at_mut(eps, i);
        if (strcmp(sc_json_obj_str(e, "peerId", ""), peer_id) == 0) {
            sc_json_object_set(e, "host", sc_json_new_string(host));
            sc_json_object_set(e, "port", sc_json_new_int(port));
            updated = true;
            break;
        }
    }
    if (!updated) {
        sc_json *e = sc_json_new_object();
        sc_json_object_set(e, "peerId", sc_json_new_string(peer_id));
        sc_json_object_set(e, "host", sc_json_new_string(host));
        sc_json_object_set(e, "port", sc_json_new_int(port));
        sc_json_array_append(eps, e);
    }
    bool ok = save_store(state_dir, "endpoints.json", doc);
    sc_json_free(doc);
    return ok;
}

/* ---- M04: Graphical pairing invite / accept and per-peer capability grants ---- */
static void print_json_and_free(sc_json *doc);

static int sc_trust_invite(const char *state_dir, int argc, char **argv, bool as_json) {
    sc_identity id;
    if (!sc_load_or_create_identity(state_dir, &id)) return print_err(as_json, "identity-unavailable");
    const char *host = opt_val(argc, argv, "--host", "");
    const char *port_s = opt_val(argc, argv, "--port", "0");
    const char *label = opt_val(argc, argv, "--label", "");
    const char *qr = opt_val(argc, argv, "--qr", "none");
    char *endp = NULL;
    long port = strtol(port_s, &endp, 10);
    if ((endp && *endp) || port < 0 || port > 65535 ||
        (strcmp(qr, "svg") != 0 && strcmp(qr, "utf8") != 0 && strcmp(qr, "none") != 0)) {
        sc_secure_zero(&id, sizeof(id));
        return print_err(as_json, "invalid-invite-arguments");
    }
    char uri[CONTINUITY_PAIR_URI_MAX];
    int brc = continuity_pair_uri_build(id.peer_id, id.pub, host, (uint16_t)port, label, uri, sizeof(uri));
    char peer_id[48], fp[72];
    snprintf(peer_id, sizeof(peer_id), "%s", id.peer_id);
    snprintf(fp, sizeof(fp), "%s", id.fingerprint);
    sc_secure_zero(&id, sizeof(id));
    if (brc != 0) return print_err(as_json, "invite-build-failed");
    uint8_t modules[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE];
    int dim = continuity_qr_encode_bytes((const uint8_t *)uri, strlen(uri), modules);
    if (!as_json) {
        printf("pairing invite for %s (%s)\n%s\n", peer_id, fp, uri);
        if (dim > 0 && strcmp(qr, "none") != 0) (void)continuity_qr_render_utf8(modules, dim, stdout);
        return 0;
    }
    sc_json *doc = sc_json_new_object();
    sc_json_object_set(doc, "schema", sc_json_new_string(CONTINUITY_PAIR_URI_SCHEMA));
    sc_json_object_set(doc, "peerId", sc_json_new_string(peer_id));
    sc_json_object_set(doc, "fingerprint", sc_json_new_string(fp));
    sc_json_object_set(doc, "uri", sc_json_new_string(uri));
    sc_json_object_set(doc, "qrModules", sc_json_new_int(dim > 0 ? dim : 0));
    if (strcmp(qr, "svg") == 0 && dim > 0) {
        static char svg[96 * 1024];
        if (continuity_qr_render_svg(modules, dim, svg, sizeof(svg)) == 0)
            sc_json_object_set(doc, "qrSvg", sc_json_new_string(svg));
    }
    print_json_and_free(doc);
    return 0;
}

static int sc_trust_accept_uri(const char *state_dir, int argc, char **argv, bool as_json) {
    const char *uri = opt_val(argc, argv, "--uri", NULL);
    const char *label_override = opt_val(argc, argv, "--label", NULL);
    if (!uri) return print_err(as_json, "missing-uri");
    sc_identity id;
    if (!sc_load_or_create_identity(state_dir, &id)) return print_err(as_json, "identity-unavailable");
    continuity_pair_invite inv;
    char reason[64] = {0};
    if (continuity_pair_uri_parse(uri, id.peer_id, &inv, reason, sizeof(reason)) != 0 ||
        !sc_peer_id_valid(inv.peer_id)) {
        sc_secure_zero(&id, sizeof(id));
        return print_err(as_json, reason[0] ? reason : "invalid-uri");
    }
    const char *lbl = label_override ? label_override : inv.label;
    if (!sc_trust_add_peer(state_dir, inv.peer_id, inv.pub_hex, lbl)) {
        sc_secure_zero(&id, sizeof(id));
        return print_err(as_json, "invalid-trust-add");
    }
    if (inv.host[0] && inv.port > 0U) (void)save_peer_endpoint(state_dir, inv.peer_id, inv.host, inv.port);
    (void)continuity_grants_init_peer_defaults(state_dir, inv.peer_id, sc_now_epoch());
    char sas[16] = {0};
    sc_compute_sas(id.peer_id, id.pub, inv.peer_id, inv.pub, sas);
    sc_secure_zero(&id, sizeof(id));
    sc_json *doc = sc_json_new_object();
    sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.trust-mutation/v1"));
    sc_json_object_set(doc, "action", sc_json_new_string("accept-uri"));
    sc_json_object_set(doc, "status", sc_json_new_string("trusted"));
    sc_json_object_set(doc, "peerId", sc_json_new_string(inv.peer_id));
    sc_json_object_set(doc, "fingerprint", sc_json_new_string(inv.fingerprint));
    sc_json_object_set(doc, "sas", sc_json_new_string(sas));
    sc_json_object_set(doc, "host", sc_json_new_string(inv.host));
    sc_json_object_set(doc, "port", sc_json_new_int(inv.port));
    print_json_and_free(doc);
    return 0;
}

static int sc_grants_cli(const char *state_dir, int argc, char **argv, bool as_json) {
    const char *sub = argc >= 3 ? argv[2] : "list";
    const char *peer = opt_val(argc, argv, "--peer", NULL);
    uint64_t now = sc_now_epoch();
    if (strcmp(sub, "set") == 0) {
        continuity_grant_scope scope;
        const char *scope_s = opt_val(argc, argv, "--scope", "");
        const char *ttl_s = opt_val(argc, argv, "--ttl", "0");
        char *endp = NULL;
        unsigned long long ttl = strtoull(ttl_s, &endp, 10);
        bool allow = has_flag(argc, argv, "--allow"), deny = has_flag(argc, argv, "--deny");
        if (!peer || !sc_peer_id_valid(peer) || !continuity_grant_scope_parse(scope_s, &scope) ||
            allow == deny || (endp && *endp) || ttl > 31536000ULL) {
            return print_err(as_json, "invalid-grants-arguments");
        }
        if (continuity_grants_set(state_dir, peer, scope, allow, (uint64_t)ttl, now) != 0)
            return print_err(as_json, "grants-set-failed");
    } else if (strcmp(sub, "revoke") == 0) {
        if (!peer || !sc_peer_id_valid(peer)) return print_err(as_json, "invalid-grants-arguments");
        if (continuity_grants_revoke_all(state_dir, peer, now) != 0)
            return print_err(as_json, "grants-revoke-failed");
    } else if (strcmp(sub, "list") != 0) {
        return print_err(as_json, "unknown-grants-subcommand");
    }
    continuity_grants_store store;
    if (continuity_grants_load(state_dir, &store) != 0) return print_err(as_json, "grants-store-corrupt");
    int wrc = as_json ? continuity_grants_write_json(stdout, &store, peer, now)
                      : continuity_grants_write_text(stdout, &store, peer, now);
    return wrc == 0 ? 0 : 1;
}

static bool resolve_target(const char *state_dir, int argc, char **argv, int start_idx,
                           char *host_out, size_t host_cap, uint16_t *port_out) {
    const char *peer_id = opt_val(argc, argv, "--peer", NULL);
    if (peer_id && peer_id[0]) {
        return sc_trust_resolve_endpoint(state_dir, peer_id, host_out, host_cap, port_out);
    }
    for (int i = start_idx; i + 1 < argc; ++i) {
        if (argv[i][0] == '-') {
            if (strcmp(argv[i], "--file") == 0 || strcmp(argv[i], "--mime") == 0 ||
                strcmp(argv[i], "--format") == 0 || strcmp(argv[i], "--app") == 0 ||
                strcmp(argv[i], "--uri") == 0 || strcmp(argv[i], "--title") == 0 ||
                strcmp(argv[i], "--ttl") == 0 || strcmp(argv[i], "--note") == 0 ||
                strcmp(argv[i], "--in") == 0) {
                ++i;
            }
            continue;
        }
        long p = strtol(argv[i + 1], NULL, 10);
        if (p > 0 && p <= 65535) {
            snprintf(host_out, host_cap, "%s", argv[i]);
            *port_out = (uint16_t)p;
            return true;
        }
    }
    return false;
}

static sc_json *build_device_json(const char *state_dir) {
    sc_device_info d;
    sc_probe_device(&d);
    sc_identity id;
    memset(&id, 0, sizeof(id));
    bool have_id = state_dir && state_dir[0] && sc_load_or_create_identity(state_dir, &id);
    sc_json *obj = sc_json_new_object();
    sc_json_object_set(obj, "schema", sc_json_new_string("synapse.continuity.device/v1"));
    sc_json_object_set(obj, "peer",
                       sc_json_new_string((have_id && id.peer_id[0]) ? id.peer_id : "peer-local0000000"));
    sc_secure_zero(&id, sizeof(id));
    sc_json_object_set(obj, "hostname", sc_json_new_string(d.hostname));
    sc_json_object_set(obj, "os", sc_json_new_string(d.os));
    sc_json_object_set(obj, "osVersion", sc_json_new_string(d.os_version));
    sc_json_object_set(obj, "kernel", sc_json_new_string(d.kernel));
    sc_json_object_set(obj, "arch", sc_json_new_string(d.arch));
    if (d.battery_percent >= 0) {
        sc_json_object_set(obj, "batteryStatus", sc_json_new_string(d.battery_status));
        sc_json_object_set(obj, "batteryPercent", sc_json_new_int(d.battery_percent));
    }
    if (d.ac_online >= 0) {
        sc_json_object_set(obj, "acOnline", sc_json_new_bool(d.ac_online == 1));
    }
    sc_json_object_set(obj, "uptimeSeconds", sc_json_new_int((int64_t)d.uptime_seconds));
    sc_json_object_set(obj, "memTotalKb", sc_json_new_int((int64_t)d.mem_total_kb));
    sc_json_object_set(obj, "memAvailableKb", sc_json_new_int((int64_t)d.mem_available_kb));
    sc_json_object_set(obj, "reportedAt", sc_json_new_int((int64_t)sc_now_epoch()));
    sc_json_object_set(obj, "originProven", sc_json_new_bool(false));
    sc_json_object_set(obj, "trust", sc_json_new_string("unattested"));
    return obj;
}

static void print_json_and_free(sc_json *doc) {
    char *s = sc_json_stringify(doc, NULL);
    sc_json_free(doc);
    if (s) {
        puts(s);
        free(s);
    }
}

static int sc_cli_dispatch(int argc, char **argv);

static uint64_t sc_now_epoch_ms(void) {
#if defined(_WIN32)
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t ticks = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    const uint64_t EPOCH_DIFF = 116444736000000000ULL;
    return ticks > EPOCH_DIFF ? (ticks - EPOCH_DIFF) / 10000ULL : sc_now_epoch() * 1000ULL;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0 && ts.tv_sec > 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    return sc_now_epoch() * 1000ULL;
#endif
}

static void sc_sleep_ms(unsigned ms) {
#if defined(_WIN32)
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000U);
    ts.tv_nsec = (long)(ms % 1000U) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static int sc_emit_capabilities_v2(const char *state_dir, const char *selected_peer, bool as_text) {
    sc_identity id;
    bool has_id = sc_load_or_create_identity(state_dir, &id);
    sc_secure_zero(&id, sizeof(id));

    char proto[32] = {0}, reason[48] = {0};
    bool clip_ok = sc_clipboard_probe(proto, sizeof(proto), reason, sizeof(reason));

    sc_provider_info provs[4];
    size_t pn = sc_probe_providers(provs);
    bool input_ok = false;
    for (size_t i = 0; i < pn; ++i) {
        if (strcmp(provs[i].id, "deskflow") == 0 && provs[i].installed) input_ok = true;
    }

    size_t trusted_count = 0U;
    bool sel_trusted = false;
    sc_json *tr = load_store(state_dir, "trusted-peers.json", "synapse.continuity.trust-store/v1");
    const sc_json *peers = tr ? sc_json_object_get(tr, "peers") : NULL;
    for (size_t i = 0; i < sc_json_array_len(peers); ++i) {
        const sc_json *p = sc_json_array_at(peers, i);
        if (!sc_json_obj_bool(p, "revoked", false)) {
            ++trusted_count;
            if (selected_peer && selected_peer[0] &&
                strcmp(sc_json_obj_str(p, "peerId", ""), selected_peer) == 0) {
                sel_trusted = true;
            }
        }
    }
    sc_json_free(tr);

    char sel_os[64] = {0};
    if (selected_peer && selected_peer[0]) {
        sc_json *st = load_store(state_dir, "state.json", "synapse.continuity.state/v1");
        const sc_json *ps = st ? sc_json_object_get(st, "peerStatus") : NULL;
        for (size_t i = 0; i < sc_json_array_len(ps); ++i) {
            const sc_json *r = sc_json_array_at(ps, i);
            if (strcmp(sc_json_obj_str(r, "peer", ""), selected_peer) == 0) {
                snprintf(sel_os, sizeof(sel_os), "%s", sc_json_obj_str(r, "os", ""));
                break;
            }
        }
        sc_json_free(st);
    }

    sc_json *rs = load_store(state_dir, "find-ring.json", "synapse.continuity.ring-store/v1");
    bool ring_armed = rs && sc_json_obj_bool(rs, "armed", false) &&
                      (uint64_t)sc_json_obj_int(rs, "armedUntil", 0) > sc_now_epoch();
    sc_json_free(rs);

    sc_json *td = load_store(state_dir, "touch-display.json", "synapse.continuity.touch-display/v1");
    bool touch_cfg = td && sc_json_obj_bool(td, "configured", false);
    sc_json_free(td);

#if defined(_WIN32)
    const char *plat = "windows";
#elif defined(__APPLE__)
    const char *plat = "macos";
#else
    const char *plat = "linux-other";
#endif

    continuity_capability_probe probe = {
        .platform_id = plat,
        .has_crypto_identity = has_id,
        .trusted_peer_count = trusted_count,
        .clipboard_ready = clip_ok,
        .input_ready = input_ok,
        .media_ready = true,
        .touch_display_configured = touch_cfg,
        .ring_armed = ring_armed,
        .input_session_active = false,
        .touch_lease_active = false,
        .clipboard_sync_active = false,
        .selected_peer_id = selected_peer,
        .selected_peer_trusted = sel_trusted,
        .selected_peer_os = sel_os,
    };
    continuity_capability_entry entries[CONTINUITY_REGISTRY_COUNT];
    size_t cnt = continuity_capability_registry_evaluate(&probe, entries);
    if (as_text) {
        return continuity_capability_registry_write_text(stdout, &probe, entries, cnt) == 0 ? 0 : 1;
    }
    return continuity_capability_registry_write_json(stdout, &probe, entries, cnt) == 0 ? 0 : 1;
}

static char *sc_capture_subcmd_json(const char *state_dir, int sub_argc, char **sub_argv) {
    char cap_path[SC_PATH_MAX];
    snprintf(cap_path, sizeof(cap_path), "%s/.snap-cap-%u.tmp", state_dir, (unsigned)sc_process_id());
    fflush(stdout);
    FILE *fp = fopen(cap_path, "w+b");
    if (!fp) return NULL;
#if defined(_WIN32)
    int out_no = _fileno(stdout);
    int saved = _dup(out_no);
    if (saved < 0 || _dup2(_fileno(fp), out_no) < 0) {
        if (saved >= 0) _close(saved);
        fclose(fp);
        (void)remove(cap_path);
        return NULL;
    }
    int rc = sc_cli_dispatch(sub_argc, sub_argv);
    fflush(stdout);
    (void)_dup2(saved, out_no);
    _close(saved);
#else
    int out_no = fileno(stdout);
    int saved = dup(out_no);
    if (saved < 0 || dup2(fileno(fp), out_no) < 0) {
        if (saved >= 0) close(saved);
        fclose(fp);
        (void)remove(cap_path);
        return NULL;
    }
    int rc = sc_cli_dispatch(sub_argc, sub_argv);
    fflush(stdout);
    (void)dup2(saved, out_no);
    close(saved);
#endif
    if (rc != 0 || fseek(fp, 0L, SEEK_END) != 0) {
        fclose(fp);
        (void)remove(cap_path);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 256 * 1024 || fseek(fp, 0L, SEEK_SET) != 0) {
        fclose(fp);
        (void)remove(cap_path);
        return NULL;
    }
    char *buf = (char *)malloc((size_t)sz + 1U);
    if (!buf) {
        fclose(fp);
        (void)remove(cap_path);
        return NULL;
    }
    size_t got = fread(buf, 1U, (size_t)sz, fp);
    fclose(fp);
    (void)remove(cap_path);
    while (got > 0U && (buf[got - 1U] == '\n' || buf[got - 1U] == '\r' || buf[got - 1U] == ' ')) {
        --got;
    }
    buf[got] = '\0';
    if (got < 2U || buf[0] != '{') {
        free(buf);
        return NULL;
    }
    return buf;
}

static void sc_emit_snap_kv(const char *state_dir, const char *key,
                            int sub_argc, char **sub_argv, bool comma) {
    if (comma) putchar(',');
    sc_json_fprint_escaped(stdout, key);
    putchar(':');
    char *raw = sc_capture_subcmd_json(state_dir, sub_argc, sub_argv);
    if (raw) {
        fputs(raw, stdout);
        free(raw);
    } else {
        fputs("null", stdout);
    }
}

static void sc_emit_snapshot(const char *state_dir, uint64_t seq,
                             const char *proc_name, const char *win_title,
                             const char *sel_peer) {
    (void)sc_mkdir_private_p(state_dir);
    printf("{\"schema\":\"synapse.continuity.snapshot/v1\",\"seq\":%" PRIu64
           ",\"generatedAtMs\":%" PRIu64 ",",
           seq, sc_now_epoch_ms());

    char *a_disp[] = {"synapse-continuity", "display", "status", "--format", "json"};
    sc_emit_snap_kv(state_dir, "display", 5, a_disp, false);

    char *a_dash[] = {"synapse-continuity", "display", "dashboard", "list", "--format", "json"};
    sc_emit_snap_kv(state_dir, "dashboards", 6, a_dash, true);

    char *a_res[10];
    int n_res = 0;
    a_res[n_res++] = "synapse-continuity";
    a_res[n_res++] = "display";
    a_res[n_res++] = "dashboard";
    a_res[n_res++] = "resolve";
    if (proc_name && proc_name[0]) { a_res[n_res++] = "--process"; a_res[n_res++] = (char *)proc_name; }
    if (win_title && win_title[0]) { a_res[n_res++] = "--title"; a_res[n_res++] = (char *)win_title; }
    a_res[n_res++] = "--format";
    a_res[n_res++] = "json";
    sc_emit_snap_kv(state_dir, "dashboardResolve", n_res, a_res, true);

    char *a_id[] = {"synapse-continuity", "identity", "--format", "json"};
    sc_emit_snap_kv(state_dir, "identity", 4, a_id, true);

    char *a_dev[] = {"synapse-continuity", "device", "--format", "json"};
    sc_emit_snap_kv(state_dir, "device", 4, a_dev, true);

    char *a_prov[] = {"synapse-continuity", "providers", "--format", "json"};
    sc_emit_snap_kv(state_dir, "providers", 4, a_prov, true);

    char *a_tr[] = {"synapse-continuity", "trust", "list", "--format", "json"};
    sc_emit_snap_kv(state_dir, "trust", 5, a_tr, true);

    char *a_ps[] = {"synapse-continuity", "peers", "status", "--format", "json"};
    sc_emit_snap_kv(state_dir, "peersStatus", 5, a_ps, true);

    char *a_pend[] = {"synapse-continuity", "transfer", "pending", "--format", "json"};
    sc_emit_snap_kv(state_dir, "transfers", 5, a_pend, true);

    char *a_msg[] = {"synapse-continuity", "messages", "--format", "json"};
    sc_emit_snap_kv(state_dir, "messages", 4, a_msg, true);

    char *a_ho[] = {"synapse-continuity", "handoff", "list", "--format", "json"};
    sc_emit_snap_kv(state_dir, "handoffs", 5, a_ho, true);

    char *a_act[] = {"synapse-continuity", "handoff", "activities", "--format", "json"};
    sc_emit_snap_kv(state_dir, "activitiesV2", 5, a_act, true);

    char *a_fst[] = {"synapse-continuity", "file", "streams", "--format", "json"};
    sc_emit_snap_kv(state_dir, "fileStreamsV2", 5, a_fst, true);

    char *a_pm[] = {"synapse-continuity", "peers", "media", "--format", "json"};
    sc_emit_snap_kv(state_dir, "peerMedia", 5, a_pm, true);

    char *a_rs[] = {"synapse-continuity", "ring", "status", "--format", "json"};
    sc_emit_snap_kv(state_dir, "ringStatus", 5, a_rs, true);

    char *a_rl[] = {"synapse-continuity", "ring", "list", "--format", "json"};
    sc_emit_snap_kv(state_dir, "rings", 5, a_rl, true);

    char *a_lm[] = {"synapse-continuity", "media", "players", "--format", "json"};
    sc_emit_snap_kv(state_dir, "localMedia", 5, a_lm, true);

    char *a_cap[8];
    int n_cap = 0;
    a_cap[n_cap++] = "synapse-continuity";
    a_cap[n_cap++] = "capabilities";
    a_cap[n_cap++] = "registry";
    if (sel_peer && sel_peer[0]) { a_cap[n_cap++] = "--peer"; a_cap[n_cap++] = (char *)sel_peer; }
    a_cap[n_cap++] = "--format";
    a_cap[n_cap++] = "json";
    sc_emit_snap_kv(state_dir, "capabilityRegistry", n_cap, a_cap, true);

    fputs("}\n", stdout);
    fflush(stdout);
}

static uint64_t sc_hash_state_files(const char *state_dir) {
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
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        char p[SC_PATH_MAX];
        snprintf(p, sizeof(p), "%s/%s", state_dir, files[i]);
        struct stat st;
        uint64_t v1 = 0ULL, v2 = 0ULL;
        if (stat(p, &st) == 0) {
            v1 = (uint64_t)st.st_size;
            v2 = (uint64_t)st.st_mtime;
        }
        h ^= v1 + (i + 1U); h *= 1099511628211ULL;
        h ^= v2; h *= 1099511628211ULL;
    }
    return h;
}

int main(int argc, char **argv) {
    if (!sc_net_init()) {
        fprintf(stderr, "synapse-continuity: network-init-failed\n");
        return 1;
    }
    int rc = sc_cli_dispatch(argc, argv);
    sc_net_cleanup();
    return rc;
}

static int sc_cli_dispatch(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        puts("Usage: synapse-continuity <identity|device|providers|capabilities|snapshot|watch|trust|peers|transfer|messages|clipboard|file|handoff|ring|media|display|touch|selftest> [--format text|json]");
        return 0;
    }
    if (strcmp(argv[1], "--version") == 0) {
        puts("synapse-continuity " SC_VERSION);
        return 0;
    }

    bool as_json = has_json_flag(argc, argv);
    char state_dir[SC_PATH_MAX];
    if (!sc_default_state_dir(state_dir, sizeof(state_dir))) {
        return print_err(as_json, "state-dir-unavailable");
    }

    const char *cmd = argv[1];
    int rc = 0;

    if (strcmp(cmd, "capabilities") == 0) {
        bool use_v2 = (argc >= 3 && (strcmp(argv[2], "registry") == 0 || strcmp(argv[2], "--v2") == 0)) ||
                      has_flag(argc, argv, "--v2") || opt_val(argc, argv, "--peer", NULL) != NULL;
        if (use_v2) {
            bool as_txt = strcmp(opt_val(argc, argv, "--format", "json"), "text") == 0;
            return sc_emit_capabilities_v2(state_dir, opt_val(argc, argv, "--peer", NULL), as_txt);
        }
        puts("{\"schema\":\"synapse.continuity.capabilities/v1\",\"capabilities\":["
             "{\"id\":\"clipboard/v1\",\"state\":\"partial\"},"
             "{\"id\":\"files-and-urls/v1\",\"state\":\"partial\"},"
             "{\"id\":\"activity-handoff/v1\",\"state\":\"partial\"},"
             "{\"id\":\"device-status/v1\",\"state\":\"partial\"},"
             "{\"id\":\"notifications/v1\",\"state\":\"partial\"},"
             "{\"id\":\"media-control/v1\",\"state\":\"partial\"},"
             "{\"id\":\"find-ring/v1\",\"state\":\"partial\"},"
             "{\"id\":\"input-sharing/v1\",\"state\":\"partial\"}]}");
        return 0;
    } else if (strcmp(cmd, "snapshot") == 0) {
        sc_emit_snapshot(state_dir, 1ULL, opt_val(argc, argv, "--process", NULL),
                         opt_val(argc, argv, "--title", NULL), opt_val(argc, argv, "--peer", NULL));
        return 0;
    } else if (strcmp(cmd, "watch") == 0) {
        const char *proc_name = opt_val(argc, argv, "--process", NULL);
        const char *win_title = opt_val(argc, argv, "--title", NULL);
        const char *sel_peer = opt_val(argc, argv, "--peer", NULL);
        long iv_ms = strtol(opt_val(argc, argv, "--interval-ms", "400"), NULL, 10);
        long hb_ms = strtol(opt_val(argc, argv, "--heartbeat-ms", "5000"), NULL, 10);
        long max_ev = strtol(opt_val(argc, argv, "--max-events", "0"), NULL, 10);
        if (iv_ms < 100L) iv_ms = 100L;
        if (hb_ms < 500L) hb_ms = 500L;

        uint64_t seq = 1ULL;
        uint64_t prev_h = sc_hash_state_files(state_dir);
        sc_emit_snapshot(state_dir, seq, proc_name, win_title, sel_peer);
        long emitted = 1L;
        uint64_t last_hb = sc_now_epoch_ms();

        while (max_ev <= 0L || emitted < max_ev) {
            sc_sleep_ms((unsigned)iv_ms);
            uint64_t cur_h = sc_hash_state_files(state_dir);
            if (cur_h != prev_h) {
                sc_sleep_ms(80U);
                cur_h = sc_hash_state_files(state_dir);
                prev_h = cur_h;
                ++seq;
                sc_emit_snapshot(state_dir, seq, proc_name, win_title, sel_peer);
                ++emitted;
                last_hb = sc_now_epoch_ms();
                continue;
            }
            uint64_t now_m = sc_now_epoch_ms();
            if (now_m >= last_hb + (uint64_t)hb_ms) {
                ++seq;
                printf("{\"schema\":\"synapse.continuity.watch-heartbeat/v1\",\"seq\":%" PRIu64
                       ",\"timestampMs\":%" PRIu64 "}\n",
                       seq, now_m);
                fflush(stdout);
                ++emitted;
                last_hb = now_m;
            }
        }
        return 0;
    } else if (strcmp(cmd, "selftest") == 0) {
        bool ok = sc_crypto_selftest();
        printf("{\"schema\":\"synapse.continuity.selftest/v1\",\"cryptoOk\":%s}\n",
               ok ? "true" : "false");
        rc = ok ? 0 : 1;
    } else if (strcmp(cmd, "identity") == 0) {
        sc_identity id;
        if (!sc_load_or_create_identity(state_dir, &id)) {
            rc = print_err(as_json, "identity-failed");
        } else {
            sc_json *doc = sc_json_new_object();
            sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.identity/v1"));
            sc_json_object_set(doc, "peerId", sc_json_new_string(id.peer_id));
            sc_json_object_set(doc, "pubkeyHex", sc_json_new_string(id.pub_hex));
            sc_json_object_set(doc, "fingerprint", sc_json_new_string(id.fingerprint));
            sc_secure_zero(&id, sizeof(id));
            print_json_and_free(doc);
        }
    } else if (strcmp(cmd, "device") == 0) {
        print_json_and_free(build_device_json(state_dir));
    } else if (strcmp(cmd, "providers") == 0 || strcmp(cmd, "status") == 0) {
        sc_provider_info provs[4];
        size_t n = sc_probe_providers(provs);
        sc_json *doc = sc_json_new_object();
        sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.providers/v1"));
        sc_json *arr = sc_json_new_array();
        for (size_t i = 0; i < n; ++i) {
            sc_json *p = sc_json_new_object();
            sc_json_object_set(p, "id", sc_json_new_string(provs[i].id));
            sc_json_object_set(p, "inventorySupported", sc_json_new_bool(true));
            sc_json_object_set(p, "installed", sc_json_new_bool(provs[i].installed));
            sc_json_object_set(p, "ready", sc_json_new_bool(provs[i].ready));
            sc_json_object_set(p, "state", sc_json_new_string(provs[i].state));
            sc_json_object_set(p, "reason", sc_json_new_string(provs[i].reason));
            sc_json_array_append(arr, p);
        }
        sc_json_object_set(doc, "providers", arr);
        print_json_and_free(doc);
    } else if (strcmp(cmd, "trust") == 0 && argc >= 3) {
        const char *sub = argv[2];
        if (strcmp(sub, "list") == 0) {
            sc_json *doc = load_store(state_dir, "trusted-peers.json", "synapse.continuity.trust-store/v1");
            if (!doc) {
                doc = sc_json_new_object();
                sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.trust-store/v1"));
                sc_json_object_set(doc, "peers", sc_json_new_array());
            }
            print_json_and_free(doc);
        } else if (strcmp(sub, "add") == 0) {
            const char *pid = opt_val(argc, argv, "--peer", "");
            const char *pub = opt_val(argc, argv, "--pubkey", "");
            const char *lbl = opt_val(argc, argv, "--label", "");
            const char *ep_host = opt_val(argc, argv, "--host", "");
            const char *ep_port = opt_val(argc, argv, "--port", "0");
            if (!sc_trust_add_peer(state_dir, pid, pub, lbl)) {
                rc = print_err(as_json, "invalid-trust-add");
            } else {
                (void)continuity_grants_init_peer_defaults(state_dir, pid, sc_now_epoch());
                long pnum = strtol(ep_port, NULL, 10);
                if (ep_host[0] && pnum > 0 && pnum <= 65535) {
                    (void)save_peer_endpoint(state_dir, pid, ep_host, (uint16_t)pnum);
                }
                uint8_t pk[32];
                char fp[72] = {0};
                if (sc_hex_decode_32(pub, pk)) sc_pubkey_fingerprint(pk, fp);
                sc_json *doc = sc_json_new_object();
                sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.trust-add/v1"));
                sc_json_object_set(doc, "added", sc_json_new_bool(true));
                sc_json_object_set(doc, "peerId", sc_json_new_string(pid));
                sc_json_object_set(doc, "fingerprint", sc_json_new_string(fp));
                print_json_and_free(doc);
            }
        } else if (strcmp(sub, "revoke") == 0) {
            const char *pid = opt_val(argc, argv, "--peer", "");
            if (!sc_trust_revoke_peer(state_dir, pid)) {
                rc = print_err(as_json, "trust-revoke-failed");
            } else {
                (void)continuity_grants_revoke_all(state_dir, pid, sc_now_epoch());
                sc_json *doc = sc_json_new_object();
                sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.trust-revoke/v1"));
                sc_json_object_set(doc, "revoked", sc_json_new_bool(true));
                sc_json_object_set(doc, "peerId", sc_json_new_string(pid));
                print_json_and_free(doc);
            }
        } else if (strcmp(sub, "endpoint") == 0) {
            const char *pid = opt_val(argc, argv, "--peer", "");
            const char *host = opt_val(argc, argv, "--host", "");
            long port = strtol(opt_val(argc, argv, "--port", "0"), NULL, 10);
            if (!save_peer_endpoint(state_dir, pid, host, (uint16_t)port)) {
                rc = print_err(as_json, "invalid-endpoint");
            } else {
                printf("{\"schema\":\"synapse.continuity.endpoint-set/v1\",\"saved\":true}\n");
            }
        } else if (strcmp(sub, "invite") == 0) {
            rc = sc_trust_invite(state_dir, argc, argv, as_json);
        } else if (strcmp(sub, "accept-uri") == 0) {
            rc = sc_trust_accept_uri(state_dir, argc, argv, as_json);
        } else {
            rc = print_err(as_json, "unknown-trust-subcommand");
        }
    } else if (strcmp(cmd, "grants") == 0) {
        rc = sc_grants_cli(state_dir, argc, argv, as_json);
    } else if (strcmp(cmd, "agent") == 0 && argc >= 3) {
        const char *sub = argv[2];
        uint64_t now = sc_now_epoch();
        if (strcmp(sub, "integrations") == 0) {
            synapse_agent_integration items[SYNAPSE_AGENT_MAX_INTEGRATIONS];
            size_t count = synapse_agent_probe_integrations(items);
            rc = (as_json ? synapse_agent_integrations_write_json(stdout, items, count)
                          : synapse_agent_integrations_write_text(stdout, items, count)) == 0 ? 0 : 1;
        } else if (strcmp(sub, "list") == 0) {
            synapse_agent_store store;
            if (synapse_agent_store_load(state_dir, &store) != 0) {
                rc = print_err(as_json, "store-load-failed");
            } else {
                rc = (as_json ? synapse_agent_list_write_json(stdout, &store, now)
                              : synapse_agent_list_write_text(stdout, &store, now)) == 0 ? 0 : 1;
            }
        } else if (strcmp(sub, "stage-handoff") == 0) {
            const char *peer = opt_val(argc, argv, "--peer", NULL);
            const char *agent_id = opt_val(argc, argv, "--agent", NULL);
            const char *app_id = opt_val(argc, argv, "--app", NULL);
            const char *uri = opt_val(argc, argv, "--uri", NULL);
            const char *line_s = opt_val(argc, argv, "--line", NULL);
            const char *col_s = opt_val(argc, argv, "--column", NULL);
            const char *rev = opt_val(argc, argv, "--revision", NULL);
            const char *summary = opt_val(argc, argv, "--summary", NULL);
            const char *ttl_s = opt_val(argc, argv, "--ttl", NULL);
            int64_t line = line_s ? strtoll(line_s, NULL, 10) : 0;
            int64_t col = col_s ? strtoll(col_s, NULL, 10) : 0;
            uint64_t ttl = ttl_s ? (uint64_t)strtoull(ttl_s, NULL, 10) : 900U;
            synapse_agent_proposal prop;
            char reason[64] = "";
            if (synapse_agent_stage_handoff(state_dir, peer, agent_id, app_id, uri,
                                            line, col, rev, summary, ttl, now,
                                            &prop, reason, sizeof(reason)) != 0) {
                rc = print_err(as_json, reason[0] ? reason : "stage-failed");
            } else if (!as_json) {
                printf("staged proposal %s for %s (status=%s)\n", prop.id, prop.peer_id, prop.status);
            } else {
                rc = synapse_agent_proposal_write_json(stdout, &prop, now) == 0 ? 0 : 1;
            }
        } else if ((strcmp(sub, "approve") == 0 || strcmp(sub, "reject") == 0) && argc >= 4) {
            bool approve = (strcmp(sub, "approve") == 0);
            synapse_agent_proposal prop;
            char reason[64] = "";
            if (synapse_agent_decide(state_dir, argv[3], approve, now, &prop, reason, sizeof(reason)) != 0) {
                rc = print_err(as_json, reason[0] ? reason : "decide-failed");
            } else if (!as_json) {
                printf("proposal %s -> %s\n", prop.id, prop.status);
            } else {
                rc = synapse_agent_proposal_write_json(stdout, &prop, now) == 0 ? 0 : 1;
            }
        } else {
            rc = print_err(as_json, "unknown-agent-subcommand");
        }
    } else if (strcmp(cmd, "peers") == 0) {
        if (argc >= 3 && strcmp(argv[2], "status") == 0) {
            sc_json *st = load_store(state_dir, "state.json", "synapse.continuity.state/v1");
            sc_json *out = sc_json_new_object();
            sc_json_object_set(out, "schema", sc_json_new_string("synapse.continuity.peers-status/v1"));
            sc_json *arr = sc_json_new_array();
            const sc_json *ps = st ? sc_json_object_get(st, "peerStatus") : NULL;
            for (size_t i = 0; i < sc_json_array_len(ps); ++i) {
                size_t l = 0U;
                char *raw = sc_json_stringify(sc_json_array_at(ps, i), &l);
                if (raw) {
                    sc_json_array_append(arr, sc_json_parse(raw, l));
                    free(raw);
                }
            }
            sc_json_object_set(out, "count", sc_json_new_int((int64_t)sc_json_array_len(arr)));
            sc_json_object_set(out, "reports", arr);
            sc_json_free(st);
            print_json_and_free(out);
        } else if (argc >= 3 && strcmp(argv[2], "media") == 0) {
            sc_json *pm = load_store(state_dir, "peer-media.json", "synapse.continuity.peer-media-store/v1");
            sc_json *out = sc_json_new_object();
            sc_json_object_set(out, "schema", sc_json_new_string("synapse.continuity.peer-media/v1"));
            sc_json *arr = sc_json_new_array();
            const sc_json *reps = pm ? sc_json_object_get(pm, "reports") : NULL;
            for (size_t i = 0; i < sc_json_array_len(reps); ++i) {
                size_t l = 0U;
                char *raw = sc_json_stringify(sc_json_array_at(reps, i), &l);
                if (raw) {
                    sc_json_array_append(arr, sc_json_parse(raw, l));
                    free(raw);
                }
            }
            sc_json_object_set(out, "count", sc_json_new_int((int64_t)sc_json_array_len(arr)));
            sc_json_object_set(out, "reports", arr);
            sc_json_free(pm);
            print_json_and_free(out);
        } else {
            sc_json *ep = load_store(state_dir, "endpoints.json", "synapse.continuity.endpoints/v1");
            sc_json *out = sc_json_new_object();
            sc_json_object_set(out, "schema", sc_json_new_string("synapse.continuity.peers/v1"));
            sc_json *arr = sc_json_new_array();
            const sc_json *eps = ep ? sc_json_object_get(ep, "endpoints") : NULL;
            for (size_t i = 0; i < sc_json_array_len(eps); ++i) {
                const sc_json *e = sc_json_array_at(eps, i);
                sc_json *p = sc_json_new_object();
                sc_json_object_set(p, "id", sc_json_new_string(sc_json_obj_str(e, "peerId", "")));
                sc_json_object_set(p, "display", sc_json_new_string(sc_json_obj_str(e, "peerId", "")));
                sc_json_object_set(p, "address", sc_json_new_string(sc_json_obj_str(e, "host", "")));
                sc_json_object_set(p, "port", sc_json_new_int(sc_json_obj_int(e, "port", 0)));
                sc_json_array_append(arr, p);
            }
            sc_json_object_set(out, "peers", arr);
            sc_json_free(ep);
            print_json_and_free(out);
        }
    } else if (strcmp(cmd, "transfer") == 0 && argc >= 3) {
        const char *sub = argv[2];
        sc_json *st = load_store(state_dir, "state.json", "synapse.continuity.state/v1");
        if (strcmp(sub, "pending") == 0) {
            sc_json *out = sc_json_new_object();
            sc_json_object_set(out, "schema", sc_json_new_string("synapse.continuity.transfers/v1"));
            sc_json *arr = sc_json_new_array();
            const sc_json *trxs = st ? sc_json_object_get(st, "transfers") : NULL;
            for (size_t i = 0; i < sc_json_array_len(trxs); ++i) {
                size_t l = 0U;
                char *raw = sc_json_stringify(sc_json_array_at(trxs, i), &l);
                if (raw) {
                    sc_json_array_append(arr, sc_json_parse(raw, l));
                    free(raw);
                }
            }
            sc_json_object_set(out, "count", sc_json_new_int((int64_t)sc_json_array_len(arr)));
            sc_json_object_set(out, "transfers", arr);
            sc_json_free(st);
            print_json_and_free(out);
        } else if ((strcmp(sub, "accept") == 0 || strcmp(sub, "save") == 0) && argc >= 4) {
            const char *tid = argv[3];
            const char *out_file = opt_val(argc, argv, "--out", NULL);
            sc_json *trxs = st ? sc_json_object_get_mut(st, "transfers") : NULL;
            int found_idx = -1;
            for (size_t i = 0; i < sc_json_array_len(trxs); ++i) {
                if (strcmp(sc_json_obj_str(sc_json_array_at(trxs, i), "id", ""), tid) == 0) {
                    found_idx = (int)i;
                    break;
                }
            }
            if (found_idx < 0) {
                sc_json_free(st);
                rc = print_err(as_json, "unknown-transfer");
            } else {
                const sc_json *t = sc_json_array_at(trxs, (size_t)found_idx);
                const char *p_path = sc_json_obj_str(t, "path", "");
                const char *exp_sha = sc_json_obj_str(t, "sha256", "");
                const char *mime = sc_json_obj_str(t, "mime", "text/plain");
                size_t plen = 0U;
                uint8_t *data = sc_read_file_bounded(p_path, SC_TRANSFER_MAX_BYTES, &plen);
                if (!data) {
                    sc_json_free(st);
                    rc = print_err(as_json, "payload-unavailable");
                } else {
                    uint8_t sha[32];
                    char hex[65];
                    sc_sha256(data, plen, sha);
                    sc_hex_encode(sha, 32U, hex);
                    if (exp_sha[0] && strcmp(exp_sha, hex) != 0) {
                        free(data);
                        sc_json_free(st);
                        rc = print_err(as_json, "payload-sha256-mismatch");
                    } else if (strcmp(sub, "save") == 0) {
                        if (!out_file || !sc_write_file_atomic_private(out_file, data, plen)) {
                            free(data);
                            sc_json_free(st);
                            rc = print_err(as_json, "save-write-failed");
                        } else {
                            char spool_copy[SC_PATH_MAX];
                            snprintf(spool_copy, sizeof(spool_copy), "%s", p_path);
                            sc_json_array_remove(trxs, (size_t)found_idx);
                            save_store(state_dir, "state.json", st);
                            sc_remove_file(spool_copy);
                            free(data);
                            sc_json_free(st);
                            printf("{\"schema\":\"synapse.continuity.transfer-save/v1\",\"id\":");
                            sc_json_fprint_escaped(stdout, tid);
                            printf(",\"saved\":true,\"bytes\":%zu,\"sha256\":\"%s\"}\n", plen, hex);
                        }
                    } else {
                        char proto[32] = {0}, reason[48] = {0};
                        if (!sc_clipboard_write(mime, data, plen, proto, sizeof(proto), reason, sizeof(reason))) {
                            free(data);
                            sc_json_free(st);
                            rc = print_err(as_json, reason[0] ? reason : "clipboard-write-failed");
                        } else {
                            char spool_copy[SC_PATH_MAX];
                            snprintf(spool_copy, sizeof(spool_copy), "%s", p_path);
                            sc_json_array_remove(trxs, (size_t)found_idx);
                            save_store(state_dir, "state.json", st);
                            sc_remove_file(spool_copy);
                            free(data);
                            sc_json_free(st);
                            printf("{\"schema\":\"synapse.continuity.transfer-accept/v1\",\"id\":");
                            sc_json_fprint_escaped(stdout, tid);
                            printf(",\"applied\":true,\"retained\":true}\n");
                        }
                    }
                }
            }
        } else {
            sc_json_free(st);
            rc = print_err(as_json, "unknown-transfer-subcommand");
        }
    } else if (strcmp(cmd, "messages") == 0) {
        sc_json *st = load_store(state_dir, "state.json", "synapse.continuity.state/v1");
        sc_json *out = sc_json_new_object();
        sc_json_object_set(out, "schema", sc_json_new_string("synapse.continuity.messages/v1"));
        sc_json *arr = sc_json_new_array();
        const sc_json *msgs = st ? sc_json_object_get(st, "messages") : NULL;
        for (size_t i = 0; i < sc_json_array_len(msgs); ++i) {
            size_t l = 0U;
            char *raw = sc_json_stringify(sc_json_array_at(msgs, i), &l);
            if (raw) {
                sc_json_array_append(arr, sc_json_parse(raw, l));
                free(raw);
            }
        }
        sc_json_object_set(out, "count", sc_json_new_int((int64_t)sc_json_array_len(arr)));
        sc_json_object_set(out, "messages", arr);
        sc_json_free(st);
        print_json_and_free(out);
    } else if (strcmp(cmd, "message") == 0 && argc >= 4) {
        const char *sub = argv[2];
        const char *mid = argv[3];
        sc_json *st = load_store(state_dir, "state.json", "synapse.continuity.state/v1");
        sc_json *msgs = st ? sc_json_object_get_mut(st, "messages") : NULL;
        int idx = -1;
        for (size_t i = 0; i < sc_json_array_len(msgs); ++i) {
            if (strcmp(sc_json_obj_str(sc_json_array_at(msgs, i), "id", ""), mid) == 0) {
                idx = (int)i;
                break;
            }
        }
        if (idx < 0) {
            sc_json_free(st);
            rc = print_err(as_json, "unknown-message");
        } else if (strcmp(sub, "copy") == 0) {
            const char *body = sc_json_obj_str(sc_json_array_at(msgs, (size_t)idx), "body", "");
            char proto[32] = {0}, reason[48] = {0};
            bool ok = sc_clipboard_write("text/plain;charset=utf-8", (const uint8_t *)body,
                                         strlen(body), proto, sizeof(proto), reason, sizeof(reason));
            sc_json_free(st);
            if (!ok) rc = print_err(as_json, reason[0] ? reason : "clipboard-failed");
            else printf("{\"schema\":\"synapse.continuity.message-copy/v1\",\"copied\":true,\"retained\":true}\n");
        } else if (strcmp(sub, "dismiss") == 0) {
            sc_json_array_remove(msgs, (size_t)idx);
            save_store(state_dir, "state.json", st);
            sc_json_free(st);
            printf("{\"schema\":\"synapse.continuity.message-dismiss/v1\",\"dismissed\":true}\n");
        } else if (strcmp(sub, "notify") == 0) {
            const sc_json *m = sc_json_array_at(msgs, (size_t)idx);
            (void)sc_trigger_notification(sc_json_obj_str(m, "title", "Synapse Continuity"),
                                          sc_json_obj_str(m, "body", ""));
            sc_json_free(st);
            printf("{\"schema\":\"synapse.continuity.message-notify/v1\",\"notified\":true}\n");
        } else {
            sc_json_free(st);
            rc = print_err(as_json, "unknown-message-subcommand");
        }
    } else if (strcmp(cmd, "file") == 0 && argc >= 3 && strcmp(argv[2], "streams") == 0) {
        synapse_file_stream_record items[SYNAPSE_FILE_STREAM_MAX_RECORDS];
        size_t count = 0U;
        if (synapse_fstr_load_all(state_dir, items, &count) != 0) rc = print_err(as_json, "file-stream-store-corrupt");
        else if (as_json) (void)synapse_fstr_write_list_json(stdout, items, count);
        else (void)synapse_fstr_write_list_text(stdout, items, count);
    } else if (strcmp(cmd, "file") == 0 && argc >= 4 &&
               (strcmp(argv[2], "stream-pause") == 0 || strcmp(argv[2], "stream-cancel") == 0)) {
        bool cancel = (strcmp(argv[2], "stream-cancel") == 0);
        char reason[64] = {0};
        if (synapse_fstr_pause_or_cancel(state_dir, argv[3], cancel, reason, sizeof(reason)) != 0)
            rc = print_err(as_json, reason[0] ? reason : "control-failed");
        else
            printf("{\"schema\":\"synapse.continuity.file-stream-control/v2\",\"transferId\":\"%s\",\"state\":\"%s\"}\n",
                   argv[3], cancel ? "cancelled" : "paused");
    } else if (strcmp(cmd, "file") == 0 && argc >= 4 && strcmp(argv[2], "stream-save") == 0) {
        const char *out_path = opt_val(argc, argv, "--out", NULL);
        const char *dup_s = opt_val(argc, argv, "--on-duplicate", "rename");
        synapse_dup_policy policy = SYNAPSE_DUP_RENAME;
        char final_path[1024] = {0}, action[32] = {0}, reason[64] = {0};
        if (!out_path || !synapse_fstr_dup_policy_parse(dup_s, &policy)) {
            rc = print_err(as_json, "invalid-stream-save-args");
        } else if (synapse_fstr_save(state_dir, argv[3], out_path, policy,
                                     final_path, sizeof(final_path),
                                     action, sizeof(action), reason, sizeof(reason)) != 0) {
            rc = print_err(as_json, reason[0] ? reason : "save-failed");
        } else {
            sc_json *doc = sc_json_new_object();
            sc_json_object_set(doc, "schema", sc_json_new_string(SYNAPSE_FILE_STREAM_SAVE_SCHEMA_V2));
            sc_json_object_set(doc, "transferId", sc_json_new_string(argv[3]));
            sc_json_object_set(doc, "action", sc_json_new_string(action));
            sc_json_object_set(doc, "savedPath", sc_json_new_string(final_path));
            print_json_and_free(doc);
        }
    } else if (strcmp(cmd, "file") == 0 && argc >= 3 &&
               (strcmp(argv[2], "stream-send") == 0 || strcmp(argv[2], "stream-send-dir") == 0)) {
        const char *path = opt_val(argc, argv, "--path", opt_val(argc, argv, "--dir", NULL));
        const char *tid_opt = opt_val(argc, argv, "--transfer-id", NULL);
        const char *dup_s = opt_val(argc, argv, "--on-duplicate", "rename");
        char host[64] = {0};
        uint16_t port = 0U;
        for (int i = 3; i + 1 < argc; ++i) {
            if (argv[i][0] == '-') {
                if (strcmp(argv[i], "--crypto") != 0) ++i;
                continue;
            }
            long p = strtol(argv[i + 1], NULL, 10);
            if (p > 0 && p <= 65535) { snprintf(host, sizeof(host), "%s", argv[i]); port = (uint16_t)p; break; }
        }
        if (!host[0] && opt_val(argc, argv, "--peer", NULL))
            (void)sc_trust_resolve_endpoint(state_dir, opt_val(argc, argv, "--peer", ""), host, sizeof(host), &port);
        if (!path || !host[0] || port == 0U) {
            rc = print_err(as_json, "invalid-stream-send-args");
        } else {
            sc_stream_item *items = (sc_stream_item *)calloc(256U, sizeof(sc_stream_item));
            size_t item_count = 0U;
            if (!items) {
                rc = print_err(as_json, "out-of-memory");
            } else {
                char base_name[256] = {0};
                sc_sanitize_basename(path, base_name, sizeof(base_name));
                if (sc_path_is_dir(path)) {
                    sc_collect_dir_files(path, base_name, items, &item_count, 256U, 0);
                } else {
                    snprintf(items[0].disk_path, sizeof(items[0].disk_path), "%s", path);
                    snprintf(items[0].rel_path, sizeof(items[0].rel_path), "%s", base_name);
                    item_count = 1U;
                }
                if (item_count == 0U) {
                    free(items);
                    rc = print_err(as_json, "empty-directory");
                } else {
                    char batch_id[48];
                    if (tid_opt && tid_opt[0]) snprintf(batch_id, sizeof(batch_id), "%s", tid_opt);
                    else snprintf(batch_id, sizeof(batch_id), "fstr-%" PRIu64 "-%04x",
                                  sc_now_epoch(), (unsigned)(sc_process_id() & 0xFFFF));
                    bool all_ok = true;
                    uint64_t total_sent = 0U;
                    printf("{\"schema\":\"" SYNAPSE_FILE_STREAM_SEND_SCHEMA_V2 "\",\"batchId\":\"%s\",\"files\":[", batch_id);
                    for (size_t k = 0U; k < item_count; ++k) {
                        char tid[64], rpeer[48] = {0}, sha[65] = {0}, reason[64] = {0};
                        if (item_count == 1U) snprintf(tid, sizeof(tid), "%s", batch_id);
                        else snprintf(tid, sizeof(tid), "%s-%zu", batch_id, k);
                        uint64_t sent = 0U, resumed = 0U, speed = 0U;
                        bool ok = sc_syc4_file_stream_send(state_dir, host, port, items[k].disk_path,
                                                           tid, batch_id, items[k].rel_path,
                                                           (uint32_t)k, (uint32_t)item_count, dup_s,
                                                           rpeer, sizeof(rpeer), sha, sizeof(sha),
                                                           &sent, &resumed, &speed, reason, sizeof(reason));
                        if (!ok) all_ok = false;
                        total_sent += sent;
                        if (k > 0U) fputc(',', stdout);
                        printf("{\"transferId\":\"%s\",\"relativePath\":", tid);
                        sc_json_fprint_escaped(stdout, items[k].rel_path);
                        printf(",\"ok\":%s,\"bytesSent\":%" PRIu64 ",\"resumedFrom\":%" PRIu64
                               ",\"speedBps\":%" PRIu64 ",\"sha256\":\"%s\",\"reason\":\"%s\"}",
                               ok ? "true" : "false", sent, resumed, speed, sha, reason);
                    }
                    printf("],\"ok\":%s,\"totalBytesSent\":%" PRIu64 "}\n",
                           all_ok ? "true" : "false", total_sent);
                    free(items);
                    if (!all_ok) rc = 1;
                }
            }
        }
    } else if (strcmp(cmd, "file") == 0 && argc >= 3 && strcmp(argv[2], "send") == 0) {
        const char *fpath = opt_val(argc, argv, "--file", NULL);
        const char *mime = opt_val(argc, argv, "--mime", "application/octet-stream");
        char host[64] = {0};
        uint16_t port = 0U;
        if (!fpath || !resolve_target(state_dir, argc, argv, 3, host, sizeof(host), &port)) {
            rc = print_err(as_json, "peer-unaddressable");
        } else {
            size_t flen = 0U;
            uint8_t *data = sc_read_file_bounded(fpath, SC_TRANSFER_MAX_BYTES, &flen);
            char fname[256] = {0};
            if (!data || flen == 0U || !sc_sanitize_basename(fpath, fname, sizeof(fname))) {
                free(data);
                rc = print_err(as_json, "file-read-failed");
            } else {
                char rpeer[48] = {0}, reason[64] = {0};
                bool ok = sc_syc4_send_payload(state_dir, host, port, mime, fname,
                                               data, flen, true, rpeer, sizeof(rpeer),
                                               reason, sizeof(reason));
                free(data);
                if (!ok) rc = print_err(as_json, reason);
                else {
                    printf("{\"schema\":\"synapse.continuity.file-send/v1\",\"sent\":true,\"peer\":");
                    sc_json_fprint_escaped(stdout, rpeer);
                    printf(",\"fileName\":");
                    sc_json_fprint_escaped(stdout, fname);
                    printf(",\"bytes\":%zu}\n", flen);
                }
            }
        }
    } else if (strcmp(cmd, "clipboard") == 0) {
        if (argc >= 3 && strcmp(argv[2], "history") == 0) {
            const char *sub = (argc >= 4) ? argv[3] : "list";
            if (strcmp(sub, "list") == 0) {
                const char *query = opt_val(argc, argv, "--query", NULL);
                const char *kind = opt_val(argc, argv, "--kind", "all");
                bool include_preview = has_flag(argc, argv, "--include-preview");
                rc = (synapse_cliphist_write_json(stdout, state_dir, query, kind, include_preview) == 0) ? 0 : 2;
            } else if (strcmp(sub, "add") == 0) {
                const char *mime = opt_val(argc, argv, "--mime", "text/plain");
                const char *fpath = opt_val(argc, argv, "--file", NULL);
                const char *origin = opt_val(argc, argv, "--origin", "local");
                const char *hint = opt_val(argc, argv, "--sensitive-hint", NULL);
                size_t flen = 0U;
                uint8_t *buf = fpath ? sc_read_file_bounded(fpath, SYNAPSE_CLIPSYNC_MAX_BYTES, &flen) : NULL;
                if (!buf || flen == 0U) {
                    free(buf);
                    rc = print_err(as_json, "file-open-or-bounds");
                } else {
                    synapse_cliphist_entry ent;
                    char reason[64] = {0};
                    if (synapse_cliphist_record(state_dir, origin, origin, mime, buf, flen,
                                                hint, (uint64_t)time(NULL), &ent,
                                                reason, sizeof(reason)) != 0) {
                        rc = print_err(as_json, reason[0] ? reason : "record-failed");
                    } else {
                        printf("{\"schema\":\"%s\",\"id\":\"%s\",\"kind\":\"%s\",\"bytes\":%llu,"
                               "\"width\":%u,\"height\":%u,\"reason\":\"%s\"}\n",
                               SYNAPSE_CLIPHIST_SCHEMA_V1, ent.id, ent.kind,
                               (unsigned long long)ent.bytes, ent.width, ent.height,
                               reason[0] ? reason : "ok");
                    }
                    free(buf);
                }
            } else if (strcmp(sub, "pin") == 0 && argc >= 5) {
                bool pinned = !has_flag(argc, argv, "--unpin");
                if (synapse_cliphist_set_pin(state_dir, argv[4], pinned) != 0) {
                    rc = print_err(as_json, "not-found");
                } else {
                    printf("{\"schema\":\"%s\",\"id\":\"%s\",\"pinned\":%s}\n",
                           SYNAPSE_CLIPHIST_SCHEMA_V1, argv[4], pinned ? "true" : "false");
                }
            } else if (strcmp(sub, "delete") == 0 && argc >= 5) {
                if (synapse_cliphist_delete(state_dir, argv[4]) != 0) {
                    rc = print_err(as_json, "not-found");
                } else {
                    printf("{\"schema\":\"%s\",\"id\":\"%s\",\"deleted\":true}\n",
                           SYNAPSE_CLIPHIST_SCHEMA_V1, argv[4]);
                }
            } else if (strcmp(sub, "clear") == 0) {
                bool include_pinned = has_flag(argc, argv, "--all");
                if (synapse_cliphist_clear(state_dir, include_pinned) != 0) {
                    rc = print_err(as_json, "clear-failed");
                } else {
                    printf("{\"schema\":\"%s\",\"cleared\":true,\"includePinned\":%s}\n",
                           SYNAPSE_CLIPHIST_SCHEMA_V1, include_pinned ? "true" : "false");
                }
            } else if (strcmp(sub, "restore") == 0 && argc >= 5) {
                const char *out_path = opt_val(argc, argv, "--out", NULL);
                synapse_cliphist_entry ent;
                char reason[64] = {0};
                if (synapse_cliphist_restore(state_dir, argv[4], out_path, &ent, reason, sizeof(reason)) != 0) {
                    rc = print_err(as_json, reason[0] ? reason : "restore-failed");
                } else {
                    printf("{\"schema\":\"%s\",\"id\":\"%s\",\"restored\":true,\"mime\":\"%s\",\"bytes\":%llu}\n",
                           SYNAPSE_CLIPHIST_SCHEMA_V1, ent.id, ent.mime, (unsigned long long)ent.bytes);
                }
            } else {
                rc = print_err(as_json, "unknown-clipboard-history-subcommand");
            }
        } else if (argc >= 3 && strcmp(argv[2], "send") == 0) {
            const char *req_mime = opt_val(argc, argv, "--mime", "text/plain;charset=utf-8");
            char host[64] = {0};
            uint16_t port = 0U;
            if (!resolve_target(state_dir, argc, argv, 3, host, sizeof(host), &port)) {
                rc = print_err(as_json, "peer-unaddressable");
            } else {
                uint8_t *data = NULL;
                size_t len = 0U;
                char got_mime[64] = {0}, proto[32] = {0}, reason[48] = {0};
                if (!sc_clipboard_read(&data, &len, got_mime, sizeof(got_mime),
                                       proto, sizeof(proto), reason, sizeof(reason))) {
                    rc = print_err(as_json, reason[0] ? reason : "clipboard-empty");
                } else {
                    char rpeer[48] = {0}, sreason[64] = {0};
                    bool ok = sc_syc4_send_payload(state_dir, host, port, req_mime, NULL,
                                                   data, len, true, rpeer, sizeof(rpeer),
                                                   sreason, sizeof(sreason));
                    sc_secure_zero(data, len);
                    free(data);
                    if (!ok) rc = print_err(as_json, sreason);
                    else printf("{\"schema\":\"synapse.continuity.clipboard-send/v1\",\"sent\":true,\"bytes\":%zu}\n", len);
                }
            }
        } else {
            char proto[32] = {0}, reason[48] = {0};
            bool ok = sc_clipboard_probe(proto, sizeof(proto), reason, sizeof(reason));
            printf("{\"schema\":\"synapse.continuity.clipboard/v1\",\"ready\":%s,\"retained\":false,"
                   "\"protocol\":\"%s\",\"reason\":\"%s\"}\n",
                   ok ? "true" : "false", proto, reason);
        }
    } else if (strcmp(cmd, "ntransport") == 0 && argc >= 3 && strcmp(argv[2], "send") == 0) {
        char host[64] = {0};
        uint16_t port = 0U;
        if (!resolve_target(state_dir, argc, argv, 3, host, sizeof(host), &port)) {
            rc = print_err(as_json, "peer-unaddressable");
        } else if (has_flag(argc, argv, "--device")) {
            sc_json *dev = build_device_json(state_dir);
            size_t len = 0U;
            char *raw = sc_json_stringify(dev, &len);
            sc_json_free(dev);
            char rpeer[48] = {0}, reason[64] = {0};
            bool ok = raw && sc_syc4_send_payload(state_dir, host, port, SC_MIME_DEVICE, NULL,
                                                  (const uint8_t *)raw, len, true,
                                                  rpeer, sizeof(rpeer), reason, sizeof(reason));
            free(raw);
            if (!ok) rc = print_err(as_json, reason);
            else printf("{\"schema\":\"synapse.continuity.device-send/v1\",\"sent\":true}\n");
        } else if (has_flag(argc, argv, "--message")) {
            const char *in_file = opt_val(argc, argv, "--in", NULL);
            const char *title = opt_val(argc, argv, "--title", "");
            size_t blen = 0U;
            uint8_t *body = in_file ? sc_read_file_bounded(in_file, 4096U, &blen) : NULL;
            if (!body || blen == 0U) {
                free(body);
                rc = print_err(as_json, "message-body-missing");
            } else {
                sc_json *m = sc_json_new_object();
                sc_json_object_set(m, "schema", sc_json_new_string("synapse.continuity.message-item/v1"));
                sc_json_object_set(m, "kind", sc_json_new_string(has_flag(argc, argv, "--url") ? "url" : "text"));
                sc_json_object_set(m, "title", sc_json_new_string(title));
                sc_json_object_set(m, "body", sc_json_new_string((const char *)body));
                free(body);
                size_t len = 0U;
                char *raw = sc_json_stringify(m, &len);
                sc_json_free(m);
                char rpeer[48] = {0}, reason[64] = {0};
                bool ok = raw && sc_syc4_send_payload(state_dir, host, port, SC_MIME_MESSAGE, NULL,
                                                      (const uint8_t *)raw, len, true,
                                                      rpeer, sizeof(rpeer), reason, sizeof(reason));
                free(raw);
                if (!ok) rc = print_err(as_json, reason);
                else printf("{\"schema\":\"synapse.continuity.message-send/v1\",\"sent\":true}\n");
            }
        } else {
            rc = print_err(as_json, "unsupported-ntransport-mode");
        }
    } else if (strcmp(cmd, "handoff") == 0 && argc >= 3) {
        const char *sub = argv[2];
        if (strcmp(sub, "activities") == 0) {
            synapse_activity_v2 items[SYNAPSE_ACTIVITY_MAX_RECORDS];
            size_t count = 0U;
            if (synapse_activity_load_all(state_dir, items, &count) != 0) {
                rc = print_err(as_json, "activity-store-corrupt");
            } else if (as_json) {
                (void)synapse_activity_write_list_json(stdout, items, count, sc_now_epoch());
            } else {
                (void)synapse_activity_write_list_text(stdout, items, count, sc_now_epoch());
            }
        } else if (strcmp(sub, "dismiss-v2") == 0 && argc >= 4) {
            char reason[64] = {0};
            if (synapse_activity_remove(state_dir, argv[3], reason, sizeof(reason)) != 0) {
                rc = print_err(as_json, reason[0] ? reason : "remove-failed");
            } else {
                printf("{\"schema\":\"synapse.continuity.activity-dismiss/v2\",\"ok\":true,\"id\":\"%s\"}\n", argv[3]);
            }
        } else if (strcmp(sub, "handler") == 0 && argc >= 4) {
            const char *gsub = argv[3];
            if (strcmp(gsub, "list") == 0) {
                synapse_activity_handler hs[SYNAPSE_ACTIVITY_MAX_HANDLERS];
                size_t count = 0U;
                if (synapse_activity_handler_load_all(state_dir, hs, &count) != 0) {
                    rc = print_err(as_json, "handler-store-corrupt");
                } else {
                    (void)synapse_activity_handlers_write_json(stdout, hs, count);
                }
            } else if (strcmp(gsub, "remove") == 0) {
                const char *app = opt_val(argc, argv, "--app", "");
                if (synapse_activity_handler_remove(state_dir, app) != 0) {
                    rc = print_err(as_json, "handler-remove-failed");
                } else {
                    printf("{\"schema\":\"synapse.continuity.activity-handler-remove/v1\",\"removed\":true}\n");
                }
            } else if (strcmp(gsub, "register") == 0) {
                synapse_activity_handler h;
                memset(&h, 0, sizeof(h));
                for (int i = 4; i < argc; ++i) {
                    if (strcmp(argv[i], "--app") == 0 && i + 1 < argc) snprintf(h.app_id, sizeof(h.app_id), "%s", argv[++i]);
                    else if (strcmp(argv[i], "--family") == 0 && i + 1 < argc) {
                        if (synapse_activity_family_parse(argv[++i], &h.family)) h.match_family = true;
                        else { rc = print_err(as_json, "handler-family"); break; }
                    } else if (strcmp(argv[i], "--exec") == 0 && i + 1 < argc) snprintf(h.executable, sizeof(h.executable), "%s", argv[++i]);
                    else if (strcmp(argv[i], "--workspace-root") == 0 && i + 1 < argc) snprintf(h.workspace_root, sizeof(h.workspace_root), "%s", argv[++i]);
                    else if (strcmp(argv[i], "--arg") == 0 && i + 1 < argc) {
                        if (h.arg_count < SYNAPSE_ACTIVITY_MAX_ARGS) snprintf(h.args[h.arg_count++], sizeof(h.args[0]), "%s", argv[++i]);
                        else { rc = print_err(as_json, "handler-arg-count"); break; }
                    }
                }
                if (rc == 0) {
                    char reason[64] = {0};
                    if (synapse_activity_handler_register(state_dir, &h, reason, sizeof(reason)) != 0) {
                        rc = print_err(as_json, reason[0] ? reason : "handler-register-failed");
                    } else {
                        printf("{\"schema\":\"synapse.continuity.activity-handler-register/v1\",\"status\":\"%s\",\"appId\":\"%s\"}\n",
                               reason, h.app_id);
                    }
                }
            } else {
                rc = print_err(as_json, "unknown-handler-subcommand");
            }
        } else if (strcmp(sub, "resume") == 0 && argc >= 4) {
            const char *aid = argv[3];
            const char *local_file = opt_val(argc, argv, "--local-file", NULL);
            const char *pol_s = opt_val(argc, argv, "--on-conflict", "abort");
            bool dry_run = has_flag(argc, argv, "--dry-run");
            bool do_launch = has_flag(argc, argv, "--launch");
            bool assume_yes = has_flag(argc, argv, "--yes");
            synapse_conflict_policy policy = SYNAPSE_CONFLICT_POLICY_ABORT;
            synapse_activity_v2 item;
            if (!synapse_conflict_policy_parse(pol_s, &policy)) {
                rc = print_err(as_json, "invalid-conflict-policy");
            } else if (synapse_activity_find(state_dir, aid, &item) != 0) {
                rc = print_err(as_json, "unknown-activity");
            } else if (sc_now_epoch() >= item.expires_at) {
                rc = print_err(as_json, "activity-expired");
            } else {
                synapse_activity_resume_plan plan;
                (void)synapse_activity_plan_resume(state_dir, &item, local_file, policy, &plan);
                if (dry_run || plan.requires_resolution) {
                    (void)synapse_activity_resume_plan_write_json(stdout, &item, &plan, false, false);
                    if (plan.requires_resolution) rc = 1;
                } else {
                    bool confirmed = assume_yes;
                    if (!confirmed) {
                        fprintf(stderr, "synapse-continuity: resume activity %s (app %s)? [y/N]: ",
                                item.id, item.app_id);
                        char ans[8];
                        confirmed = (fgets(ans, sizeof(ans), stdin) != NULL && (ans[0] == 'y' || ans[0] == 'Y'));
                    }
                    if (!confirmed) {
                        rc = print_err(as_json, "declined");
                    } else {
                        bool launched = (do_launch && plan.can_launch) ? (synapse_activity_execute_plan(&plan) == 0) : false;
                        bool consumed = false;
                        if (!plan.keep_pending) {
                            char r[64] = {0};
                            consumed = (synapse_activity_remove(state_dir, aid, r, sizeof(r)) == 0);
                        }
                        (void)synapse_activity_resume_plan_write_json(stdout, &item, &plan, consumed, launched);
                    }
                }
            }
        } else if (strcmp(sub, "publish") == 0) {
            synapse_activity_v2 item;
            memset(&item, 0, sizeof(item));
            item.ttl_seconds = SYNAPSE_ACTIVITY_TTL_DEFAULT_SEC;
            item.open_mode = SYNAPSE_OPEN_MODE_EDIT;
            const char *fam_s = opt_val(argc, argv, "--family", "code-ide");
            const char *mode_s = opt_val(argc, argv, "--open-mode", "edit");
            const char *local_file = opt_val(argc, argv, "--local-file", NULL);
            const char *sel_s = opt_val(argc, argv, "--sel", NULL);
            char host[64] = {0};
            uint16_t port = 0U;
            if (!synapse_activity_family_parse(fam_s, &item.family) ||
                !synapse_activity_open_mode_parse(mode_s, &item.open_mode)) {
                rc = print_err(as_json, "invalid-activity-enum");
            } else {
                snprintf(item.app_id, sizeof(item.app_id), "%s", opt_val(argc, argv, "--app", "org.synapse.editor"));
                snprintf(item.resource_id, sizeof(item.resource_id), "%s", opt_val(argc, argv, "--resource", ""));
                snprintf(item.uri, sizeof(item.uri), "%s", opt_val(argc, argv, "--uri", ""));
                snprintf(item.relative_path, sizeof(item.relative_path), "%s", opt_val(argc, argv, "--relative-path", ""));
                snprintf(item.document_revision, sizeof(item.document_revision), "%s", opt_val(argc, argv, "--revision", ""));
                snprintf(item.title, sizeof(item.title), "%s", opt_val(argc, argv, "--title", ""));
                snprintf(item.logical_state_json, sizeof(item.logical_state_json), "%s", opt_val(argc, argv, "--state-json", "{}"));
                item.page = (int32_t)strtol(opt_val(argc, argv, "--page", "0"), NULL, 10);
                item.cursor_line = (int32_t)strtol(opt_val(argc, argv, "--line", "0"), NULL, 10);
                item.cursor_column = (int32_t)strtol(opt_val(argc, argv, "--col", "0"), NULL, 10);
                item.playback_position_ms = (int64_t)strtoll(opt_val(argc, argv, "--pos-ms", "0"), NULL, 10);
                item.ttl_seconds = (uint32_t)strtoul(opt_val(argc, argv, "--ttl", "600"), NULL, 10);
                if (sel_s) {
                    int sl = 0, sc = 0, el = 0, ec = 0;
                    if (sscanf(sel_s, "%d:%d-%d:%d", &sl, &sc, &el, &ec) == 4) {
                        item.selection_start_line = sl; item.selection_start_col = sc;
                        item.selection_end_line = el; item.selection_end_col = ec;
                    }
                }
                if (local_file && !item.document_revision[0] &&
                    synapse_activity_hash_file_sha256(local_file, item.document_revision) != 0) {
                    rc = print_err(as_json, "local-file-hash-failed");
                } else {
                    /* Skip known option values when locating positional <host> <port>. */
                    for (int i = 3; i + 1 < argc; ++i) {
                        if (argv[i][0] == '-') {
                            if (strcmp(argv[i], "--crypto") != 0) ++i;
                            continue;
                        }
                        long p = strtol(argv[i + 1], NULL, 10);
                        if (p > 0 && p <= 65535) {
                            snprintf(host, sizeof(host), "%s", argv[i]);
                            port = (uint16_t)p;
                            break;
                        }
                    }
                    if (!host[0] && opt_val(argc, argv, "--peer", NULL)) {
                        (void)sc_trust_resolve_endpoint(state_dir, opt_val(argc, argv, "--peer", ""),
                                                        host, sizeof(host), &port);
                    }
                    uint64_t now = sc_now_epoch();
                    item.created_at = now;
                    item.expires_at = now + item.ttl_seconds;
                    char doc_buf[SYNAPSE_ACTIVITY_DOC_MAX];
                    if (!host[0] || port == 0U) {
                        rc = print_err(as_json, "peer-unaddressable");
                    } else if (synapse_activity_to_wire_json(&item, doc_buf, sizeof(doc_buf)) != 0) {
                        rc = print_err(as_json, "invalid-activity-v2");
                    } else {
                        char rpeer[48] = {0}, reason[64] = {0};
                        size_t dlen = strlen(doc_buf);
                        bool ok = sc_syc4_send_payload(state_dir, host, port, SYNAPSE_ACTIVITY_MIME_V2, NULL,
                                                       (const uint8_t *)doc_buf, dlen, true,
                                                       rpeer, sizeof(rpeer), reason, sizeof(reason));
                        if (!ok) rc = print_err(as_json, reason);
                        else printf("{\"schema\":\"synapse.continuity.activity-publish/v2\",\"sent\":true,"
                                    "\"encrypted\":true,\"appId\":\"%s\",\"family\":\"%s\","
                                    "\"resourceId\":\"%s\",\"documentRevision\":\"%s\",\"bytes\":%zu}\n",
                                    item.app_id, synapse_activity_family_name(item.family),
                                    item.resource_id, item.document_revision, dlen);
                    }
                }
            }
        } else if (strcmp(sub, "list") == 0) {
            uint64_t now = sc_now_epoch();
            sc_json *store = load_store(state_dir, "activity-handoffs.json",
                                        "synapse.continuity.handoff-store/v1");
            sc_json *out = sc_json_new_object();
            sc_json_object_set(out, "schema", sc_json_new_string("synapse.continuity.handoffs/v1"));
            sc_json *arr = sc_json_new_array();
            const sc_json *items = store ? sc_json_object_get(store, "items") : NULL;
            for (size_t i = 0; i < sc_json_array_len(items); ++i) {
                size_t l = 0U;
                char *raw = sc_json_stringify(sc_json_array_at(items, i), &l);
                if (raw) {
                    sc_json *cp = sc_json_parse(raw, l);
                    free(raw);
                    bool exp = (uint64_t)sc_json_obj_int(cp, "expiresAt", 0) <= now;
                    sc_json_object_set(cp, "expired", sc_json_new_bool(exp));
                    sc_json_array_append(arr, cp);
                }
            }
            sc_json_object_set(out, "count", sc_json_new_int((int64_t)sc_json_array_len(arr)));
            sc_json_object_set(out, "handoffs", arr);
            sc_json_free(store);
            print_json_and_free(out);
        } else if (strcmp(sub, "send") == 0) {
            const char *app = opt_val(argc, argv, "--app", "org.synapse.browser");
            const char *uri = opt_val(argc, argv, "--uri", "");
            const char *title = opt_val(argc, argv, "--title", "");
            long ttl = strtol(opt_val(argc, argv, "--ttl", "300"), NULL, 10);
            char host[64] = {0};
            uint16_t port = 0U;
            if (!sc_uri_safe_allowlisted(uri) || ttl < 30 || ttl > 3600) {
                rc = print_err(as_json, "invalid-handoff-request");
            } else if (!resolve_target(state_dir, argc, argv, 3, host, sizeof(host), &port)) {
                rc = print_err(as_json, "peer-unaddressable");
            } else {
                uint64_t now = sc_now_epoch();
                sc_json *h = sc_json_new_object();
                sc_json_object_set(h, "schema", sc_json_new_string("synapse.continuity.handoff/v1"));
                sc_json_object_set(h, "appId", sc_json_new_string(app));
                sc_json_object_set(h, "uri", sc_json_new_string(uri));
                sc_json_object_set(h, "title", sc_json_new_string(title));
                sc_json_object_set(h, "createdAt", sc_json_new_int((int64_t)now));
                sc_json_object_set(h, "expiresAt", sc_json_new_int((int64_t)now + ttl));
                sc_json_object_set(h, "ttlSeconds", sc_json_new_int(ttl));
                size_t len = 0U;
                char *raw = sc_json_stringify(h, &len);
                sc_json_free(h);
                char rpeer[48] = {0}, reason[64] = {0};
                bool ok = raw && sc_syc4_send_payload(state_dir, host, port, SC_MIME_HANDOFF, NULL,
                                                      (const uint8_t *)raw, len, true,
                                                      rpeer, sizeof(rpeer), reason, sizeof(reason));
                free(raw);
                if (!ok) rc = print_err(as_json, reason);
                else printf("{\"schema\":\"synapse.continuity.handoff-send/v1\",\"sent\":true}\n");
            }
        } else if ((strcmp(sub, "accept") == 0 || strcmp(sub, "dismiss") == 0) && argc >= 4) {
            const char *hid = argv[3];
            sc_json *store = load_store(state_dir, "activity-handoffs.json",
                                        "synapse.continuity.handoff-store/v1");
            sc_json *items = store ? sc_json_object_get_mut(store, "items") : NULL;
            int idx = -1;
            for (size_t i = 0; i < sc_json_array_len(items); ++i) {
                if (strcmp(sc_json_obj_str(sc_json_array_at(items, i), "id", ""), hid) == 0) {
                    idx = (int)i;
                    break;
                }
            }
            if (idx < 0) {
                sc_json_free(store);
                rc = print_err(as_json, "unknown-handoff");
            } else {
                const sc_json *it = sc_json_array_at(items, (size_t)idx);
                char uri[1025] = {0};
                snprintf(uri, sizeof(uri), "%s", sc_json_obj_str(it, "uri", ""));
                bool opened = false;
                if (strcmp(sub, "accept") == 0 && has_flag(argc, argv, "--open")) {
                    opened = sc_open_allowlisted_uri(uri);
                }
                sc_json_array_remove(items, (size_t)idx);
                save_store(state_dir, "activity-handoffs.json", store);
                sc_json_free(store);
                printf("{\"schema\":\"synapse.continuity.handoff-%s/v1\",\"ok\":true,\"opened\":%s}\n",
                       sub, opened ? "true" : "false");
            }
        } else {
            rc = print_err(as_json, "unknown-handoff-subcommand");
        }
    } else if (strcmp(cmd, "ring") == 0 && argc >= 3) {
        const char *sub = argv[2];
        uint64_t now = sc_now_epoch();
        sc_json *store = load_store(state_dir, "find-ring.json", "synapse.continuity.ring-store/v1");
        if (!store) {
            store = sc_json_new_object();
            sc_json_object_set(store, "schema", sc_json_new_string("synapse.continuity.ring-store/v1"));
            sc_json_object_set(store, "armed", sc_json_new_bool(false));
            sc_json_object_set(store, "armedUntil", sc_json_new_int(0));
            sc_json_object_set(store, "requireVerified", sc_json_new_bool(true));
            sc_json_object_set(store, "events", sc_json_new_array());
        }
        if (strcmp(sub, "status") == 0) {
            uint64_t until = (uint64_t)sc_json_obj_int(store, "armedUntil", 0);
            bool armed = sc_json_obj_bool(store, "armed", false) && until > now;
            bool req_ver = sc_json_obj_bool(store, "requireVerified", true);
            printf("{\"schema\":\"synapse.continuity.ring-status/v1\",\"armed\":%s,"
                   "\"armedUntil\":%" PRIu64 ",\"requireVerified\":%s}\n",
                   armed ? "true" : "false", armed ? until : 0U, req_ver ? "true" : "false");
            sc_json_free(store);
        } else if (strcmp(sub, "arm") == 0) {
            long dur = strtol(opt_val(argc, argv, "--duration", "3600"), NULL, 10);
            if (dur < 60) dur = 60;
            if (dur > 86400) dur = 86400;
            sc_json_object_set(store, "armed", sc_json_new_bool(true));
            sc_json_object_set(store, "armedUntil", sc_json_new_int((int64_t)now + dur));
            sc_json_object_set(store, "requireVerified",
                               sc_json_new_bool(has_flag(argc, argv, "--require-verified")));
            save_store(state_dir, "find-ring.json", store);
            sc_json_free(store);
            printf("{\"schema\":\"synapse.continuity.ring-status/v1\",\"armed\":true}\n");
        } else if (strcmp(sub, "disarm") == 0) {
            sc_json_object_set(store, "armed", sc_json_new_bool(false));
            sc_json_object_set(store, "armedUntil", sc_json_new_int(0));
            save_store(state_dir, "find-ring.json", store);
            sc_json_free(store);
            printf("{\"schema\":\"synapse.continuity.ring-status/v1\",\"armed\":false}\n");
        } else if (strcmp(sub, "list") == 0) {
            sc_json *out = sc_json_new_object();
            sc_json_object_set(out, "schema", sc_json_new_string("synapse.continuity.rings/v1"));
            sc_json *arr = sc_json_new_array();
            const sc_json *evs = sc_json_object_get(store, "events");
            for (size_t i = 0; i < sc_json_array_len(evs); ++i) {
                size_t l = 0U;
                char *raw = sc_json_stringify(sc_json_array_at(evs, i), &l);
                if (raw) { sc_json_array_append(arr, sc_json_parse(raw, l)); free(raw); }
            }
            sc_json_object_set(out, "count", sc_json_new_int((int64_t)sc_json_array_len(arr)));
            sc_json_object_set(out, "events", arr);
            sc_json_free(store);
            print_json_and_free(out);
        } else if (strcmp(sub, "send") == 0) {
            sc_json_free(store);
            const char *note = opt_val(argc, argv, "--note", "");
            char host[64] = {0};
            uint16_t port = 0U;
            if (!resolve_target(state_dir, argc, argv, 3, host, sizeof(host), &port)) {
                rc = print_err(as_json, "peer-unaddressable");
            } else {
                sc_json *r = sc_json_new_object();
                sc_json_object_set(r, "schema", sc_json_new_string("synapse.continuity.ring-request/v1"));
                sc_json_object_set(r, "note", sc_json_new_string(note));
                sc_json_object_set(r, "requestedAt", sc_json_new_int((int64_t)now));
                size_t len = 0U;
                char *raw = sc_json_stringify(r, &len);
                sc_json_free(r);
                char rpeer[48] = {0}, reason[64] = {0};
                bool ok = raw && sc_syc4_send_payload(state_dir, host, port, SC_MIME_RING, NULL,
                                                      (const uint8_t *)raw, len, true,
                                                      rpeer, sizeof(rpeer), reason, sizeof(reason));
                free(raw);
                if (!ok) rc = print_err(as_json, reason);
                else printf("{\"schema\":\"synapse.continuity.ring-send/v1\",\"sent\":true}\n");
            }
        } else if (strcmp(sub, "alert") == 0 && argc >= 4) {
            sc_json_free(store);
            (void)sc_trigger_attention_ring(argv[3], "Attention ring");
            printf("{\"schema\":\"synapse.continuity.ring-alert/v1\",\"alerted\":true}\n");
        } else {
            sc_json_free(store);
            rc = print_err(as_json, "unknown-ring-subcommand");
        }
    } else if (strcmp(cmd, "media") == 0 && argc >= 3) {
        const char *sub = argv[2];
        if (strcmp(sub, "players") == 0) {
            sc_media_player players[SC_MAX_MEDIA_PLAYERS];
            size_t count = sc_probe_media_players(players, SC_MAX_MEDIA_PLAYERS);
            if (!as_json) {
                printf("players: %zu\n", count);
                for (size_t i = 0U; i < count; ++i) {
                    printf("  %s %s [%s] %s\n",
                           players[i].id, players[i].identity,
                           players[i].playback_status, players[i].title);
                }
            } else {
                sc_json *doc = sc_json_new_object();
                sc_json_object_set(doc, "schema", sc_json_new_string("synapse.continuity.media-players/v1"));
                sc_json_object_set(doc, "available", sc_json_new_bool(true));
                sc_json_object_set(doc, "count", sc_json_new_int((int64_t)count));
                sc_json *arr = sc_json_new_array();
                for (size_t i = 0U; i < count; ++i) {
                    sc_json *p = sc_json_new_object();
                    sc_json_object_set(p, "id", sc_json_new_string(players[i].id));
                    sc_json_object_set(p, "identity", sc_json_new_string(players[i].identity));
                    sc_json_object_set(p, "title", sc_json_new_string(players[i].title));
                    sc_json_object_set(p, "playbackStatus", sc_json_new_string(players[i].playback_status));
                    sc_json_object_set(p, "canControl", sc_json_new_bool(players[i].can_control));
                    sc_json_array_append(arr, p);
                }
                sc_json_object_set(doc, "players", arr);
                print_json_and_free(doc);
            }
        } else if (strcmp(sub, "send") == 0) {
            char host[64] = {0};
            uint16_t port = 0U;
            if (!resolve_target(state_dir, argc, argv, 3, host, sizeof(host), &port)) {
                rc = print_err(as_json, "peer-unaddressable");
            } else {
                sc_identity id;
                (void)sc_load_or_create_identity(state_dir, &id);
                sc_media_player players[SC_MAX_MEDIA_PLAYERS];
                size_t count = sc_probe_media_players(players, SC_MAX_MEDIA_PLAYERS);
                sc_json *rep = sc_json_new_object();
                sc_json_object_set(rep, "schema", sc_json_new_string("synapse.continuity.peer-media-report/v1"));
                sc_json_object_set(rep, "peer", sc_json_new_string(id.peer_id));
                sc_json_object_set(rep, "available", sc_json_new_bool(true));
                sc_json_object_set(rep, "playerCount", sc_json_new_int((int64_t)count));
                sc_json *arr = sc_json_new_array();
                for (size_t i = 0U; i < count; ++i) {
                    sc_json *p = sc_json_new_object();
                    sc_json_object_set(p, "id", sc_json_new_string(players[i].id));
                    sc_json_object_set(p, "identity", sc_json_new_string(players[i].identity));
                    sc_json_object_set(p, "title", sc_json_new_string(players[i].title));
                    sc_json_object_set(p, "playbackStatus", sc_json_new_string(players[i].playback_status));
                    sc_json_object_set(p, "canControl", sc_json_new_bool(players[i].can_control));
                    sc_json_array_append(arr, p);
                }
                sc_json_object_set(rep, "players", arr);
                sc_secure_zero(&id, sizeof(id));
                size_t len = 0U;
                char *raw = sc_json_stringify(rep, &len);
                sc_json_free(rep);
                char rpeer[48] = {0}, reason[64] = {0};
                bool ok = raw && sc_syc4_send_payload(state_dir, host, port, SC_MIME_MEDIA, NULL,
                                                      (const uint8_t *)raw, len, true,
                                                      rpeer, sizeof(rpeer), reason, sizeof(reason));
                free(raw);
                if (!ok) rc = print_err(as_json, reason);
                else printf("{\"schema\":\"synapse.continuity.media-send/v1\",\"sent\":true,\"players\":%zu}\n", count);
            }
        } else if (strcmp(sub, "command") == 0) {
            if (argc < 5) {
                rc = print_err(as_json, "missing-media-arguments");
            } else {
                const char *player_id = argv[3];
                const char *action = argv[4];
                char reason[64] = {0};
                if (!sc_media_transport_command(player_id, action, reason, sizeof(reason))) {
                    rc = print_err(as_json, reason[0] ? reason : "unsupported-media-action");
                } else if (!as_json) {
                    printf("media command ok: player=%s action=%s reason=%s\n", player_id, action, reason);
                } else {
                    sc_json *res = sc_json_new_object();
                    sc_json_object_set(res, "schema", sc_json_new_string("synapse.continuity.media-command/v1"));
                    sc_json_object_set(res, "ok", sc_json_new_bool(true));
                    sc_json_object_set(res, "accepted", sc_json_new_bool(true));
                    sc_json_object_set(res, "playerId", sc_json_new_string(player_id));
                    sc_json_object_set(res, "action", sc_json_new_string(action));
                    sc_json_object_set(res, "reason", sc_json_new_string(reason));
                    print_json_and_free(res);
                }
            }
        } else {
            rc = print_err(as_json, "unsupported-media-command");
        }
    } else if (strcmp(cmd, "display") == 0 || strcmp(cmd, "touch") == 0) {
        sc_json *td = load_store(state_dir, "touch-display.json", "synapse.continuity.touch-display/v1");
        if (!td) {
            td = sc_json_new_object();
            sc_json_object_set(td, "schema", sc_json_new_string("synapse.continuity.touch-display/v1"));
            sc_json_object_set(td, "configured", sc_json_new_bool(false));
            sc_json *disp = sc_json_new_object();
            sc_json_object_set(disp, "id", sc_json_new_string(""));
            sc_json_object_set(disp, "label", sc_json_new_string(""));
            sc_json_object_set(td, "display", disp);
            sc_json *pwr = sc_json_new_object();
            sc_json_object_set(pwr, "state", sc_json_new_string("active"));
            sc_json_object_set(pwr, "brightness", sc_json_new_int(80));
            sc_json_object_set(pwr, "wakeOnTouch", sc_json_new_bool(true));
            sc_json_object_set(td, "power", pwr);
            sc_json *inp = sc_json_new_object();
            sc_json_object_set(inp, "touchEnabled", sc_json_new_bool(true));
            sc_json_object_set(inp, "pointerEnabled", sc_json_new_bool(false));
            sc_json_object_set(inp, "keyboardEnabled", sc_json_new_bool(false));
            sc_json_object_set(inp, "leaseExpiresAt", sc_json_new_int(0));
            sc_json_object_set(td, "inputPolicy", inp);
            sc_json_object_set(td, "manualPin", sc_json_new_bool(false));
            sc_json_object_set(td, "activeProfileId", sc_json_new_string(""));
        }
        const char *sub = (argc >= 3) ? argv[2] : "status";
        uint64_t now = sc_now_epoch();
        if (strcmp(sub, "dashboard") == 0) {
            const char *dsub = (argc >= 4) ? argv[3] : "list";
            if (strcmp(dsub, "list") == 0) {
                bool mpin = sc_json_obj_bool(td, "manualPin", false);
                sc_json_free(td);
                printf("{\"schema\":\"synapse.continuity.touch-dashboards/v1\",\"manualPin\":%s,\"profiles\":[]}\n",
                       mpin ? "true" : "false");
            } else if (strcmp(dsub, "resolve") == 0) {
                bool mpin = sc_json_obj_bool(td, "manualPin", false);
                const char *pid = sc_json_obj_str(td, "activeProfileId", "");
                bool matched = mpin && pid[0] != '\0';
                sc_json *res = sc_json_new_object();
                sc_json_object_set(res, "schema", sc_json_new_string("synapse.continuity.touch-resolve/v1"));
                sc_json_object_set(res, "matched", sc_json_new_bool(matched));
                sc_json_object_set(res, "profileId", sc_json_new_string(matched ? pid : ""));
                sc_json_object_set(res, "reason", sc_json_new_string(matched ? "manual-pin" : "no-matching-profile"));
                sc_json_free(td);
                print_json_and_free(res);
            } else if (strcmp(dsub, "activate") == 0) {
                if (has_flag(argc, argv, "--auto")) {
                    sc_json_object_set(td, "manualPin", sc_json_new_bool(false));
                    sc_json_object_set(td, "activeProfileId", sc_json_new_string(""));
                } else {
                    const char *pid = opt_val(argc, argv, "--id", "");
                    sc_json_object_set(td, "manualPin", sc_json_new_bool(pid[0] != '\0'));
                    sc_json_object_set(td, "activeProfileId", sc_json_new_string(pid));
                }
                save_store(state_dir, "touch-display.json", td);
                sc_json_free(td);
                printf("{\"schema\":\"synapse.continuity.touch-activate/v1\",\"activated\":true}\n");
            } else {
                sc_json_free(td);
                rc = print_err(as_json, "unknown-dashboard-subcommand");
            }
        } else if (strcmp(sub, "power") == 0) {
            const char *st = opt_val(argc, argv, "--state", "active");
            long br = strtol(opt_val(argc, argv, "--brightness", "-1"), NULL, 10);
            sc_json *pwr = sc_json_object_get_mut(td, "power");
            if (pwr) {
                sc_json_object_set(pwr, "state", sc_json_new_string(st));
                if (br >= 0 && br <= 100) sc_json_object_set(pwr, "brightness", sc_json_new_int(br));
            }
            save_store(state_dir, "touch-display.json", td);
            print_json_and_free(td);
        } else if (strcmp(sub, "touch-wake") == 0) {
            sc_json *pwr = sc_json_object_get_mut(td, "power");
            if (pwr) sc_json_object_set(pwr, "state", sc_json_new_string("active"));
            save_store(state_dir, "touch-display.json", td);
            print_json_and_free(td);
        } else if (strcmp(sub, "grant-input") == 0) {
            long ttl = strtol(opt_val(argc, argv, "--ttl", "60"), NULL, 10);
            if (ttl < 15) ttl = 15;
            if (ttl > 3600) ttl = 3600;
            sc_json *inp = sc_json_object_get_mut(td, "inputPolicy");
            if (inp) {
                sc_json_object_set(inp, "pointerEnabled", sc_json_new_bool(has_flag(argc, argv, "--pointer")));
                sc_json_object_set(inp, "keyboardEnabled", sc_json_new_bool(has_flag(argc, argv, "--keyboard")));
                sc_json_object_set(inp, "leaseExpiresAt", sc_json_new_int((int64_t)(now + (uint64_t)ttl)));
            }
            save_store(state_dir, "touch-display.json", td);
            print_json_and_free(td);
        } else if (strcmp(sub, "revoke-input") == 0) {
            sc_json *inp = sc_json_object_get_mut(td, "inputPolicy");
            if (inp) {
                sc_json_object_set(inp, "pointerEnabled", sc_json_new_bool(false));
                sc_json_object_set(inp, "keyboardEnabled", sc_json_new_bool(false));
                sc_json_object_set(inp, "leaseExpiresAt", sc_json_new_int(0));
            }
            save_store(state_dir, "touch-display.json", td);
            print_json_and_free(td);
        } else {
            print_json_and_free(td);
        }
    } else if (strcmp(cmd, "input") == 0 && argc >= 3 && strcmp(argv[2], "topology") == 0) {
        const char *sub = (argc >= 4) ? argv[3] : "show";
        uint64_t now = sc_now_epoch();
        if (strcmp(sub, "show") == 0) {
            synapse_input_topology topo;
            synapse_input_topo_load(state_dir, &topo);
            rc = synapse_input_topo_write_json(stdout, &topo) == 0 ? 0 : 1;
        } else if (strcmp(sub, "place") == 0) {
            const char *peer = opt_val(argc, argv, "--peer", NULL);
            const char *label = opt_val(argc, argv, "--label", NULL);
            const char *edge_s = opt_val(argc, argv, "--edge", NULL);
            const char *w_s = opt_val(argc, argv, "--width", NULL);
            const char *h_s = opt_val(argc, argv, "--height", NULL);
            const char *dpi_s = opt_val(argc, argv, "--dpi", NULL);
            const char *layout = opt_val(argc, argv, "--layout", NULL);
            synapse_topo_edge edge = SYNAPSE_TOPO_EDGE_RIGHT;
            if (!peer || !edge_s || !synapse_topo_edge_parse(edge_s, &edge)) {
                rc = print_err(as_json, "invalid-arguments");
            } else {
                int32_t w = w_s ? (int32_t)strtol(w_s, NULL, 10) : 1920;
                int32_t h = h_s ? (int32_t)strtol(h_s, NULL, 10) : 1080;
                double dpi = dpi_s ? strtod(dpi_s, NULL) : 1.0;
                char reason[64] = "";
                if (synapse_input_topo_place_relative(state_dir, peer, label, edge, w, h, dpi, layout,
                                                      now, reason, sizeof(reason)) != 0) {
                    rc = print_err(as_json, reason[0] ? reason : "place-failed");
                } else {
                    synapse_input_topology topo;
                    synapse_input_topo_load(state_dir, &topo);
                    rc = synapse_input_topo_write_json(stdout, &topo) == 0 ? 0 : 1;
                }
            }
        } else if (strcmp(sub, "remove-device") == 0) {
            const char *peer = opt_val(argc, argv, "--peer", NULL);
            if (!peer || synapse_input_topo_remove_device(state_dir, peer) != 0) {
                rc = print_err(as_json, "not-found");
            } else {
                synapse_input_topology topo;
                synapse_input_topo_load(state_dir, &topo);
                rc = synapse_input_topo_write_json(stdout, &topo) == 0 ? 0 : 1;
            }
        } else if (strcmp(sub, "set-hotkey") == 0) {
            const char *chord = opt_val(argc, argv, "--chord", NULL);
            if (!chord || synapse_input_topo_set_hotkey(state_dir, chord, now) != 0) {
                rc = print_err(as_json, "invalid-hotkey");
            } else {
                synapse_input_topology topo;
                synapse_input_topo_load(state_dir, &topo);
                rc = synapse_input_topo_write_json(stdout, &topo) == 0 ? 0 : 1;
            }
        } else if (strcmp(sub, "resolve") == 0) {
            const char *from = opt_val(argc, argv, "--from", "local");
            const char *edge_s = opt_val(argc, argv, "--edge", NULL);
            const char *pos_s = opt_val(argc, argv, "--pos", "0");
            const char *drag = opt_val(argc, argv, "--drag-file", NULL);
            synapse_topo_edge edge = SYNAPSE_TOPO_EDGE_RIGHT;
            if (!edge_s || !synapse_topo_edge_parse(edge_s, &edge)) {
                rc = print_err(as_json, "invalid-edge");
            } else {
                synapse_input_topology topo;
                synapse_input_topo_load(state_dir, &topo);
                synapse_topo_crossing_result res;
                synapse_input_topo_resolve_crossing(&topo, from, edge, strtod(pos_s, NULL), &res);
                rc = synapse_input_topo_write_crossing_json(stdout, &res, drag) == 0 ? 0 : 1;
            }
        } else if (strcmp(sub, "emergency-return") == 0) {
            printf("{\"schema\":\"%s\",\"releasedAll\":true,\"state\":\"local\"}\n",
                   SYNAPSE_INPUT_TOPO_SCHEMA_V2);
            rc = 0;
        } else {
            rc = print_err(as_json, "unknown-topology-subcommand");
        }
    } else {
        rc = print_err(as_json, "unknown-command");
    }

    return rc;
}
