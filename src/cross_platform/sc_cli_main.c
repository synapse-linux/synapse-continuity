// SPDX-License-Identifier: MIT
// Cross-platform C17 CLI & JSON contract host (synapse-continuity / synapse-continuity.exe)
// for Windows 10/11, macOS, and Universal Linux. Consumed identically by the Qt6 QML
// graphical surfaces and the standalone Win32 native GUI.

#include "sc_crypto.h"
#include "sc_json.h"
#include "sc_platform.h"
#include "sc_wire.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        puts("Usage: synapse-continuity <identity|device|providers|trust|peers|transfer|messages|clipboard|file|handoff|ring|media|display|touch|selftest> [--format text|json]");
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
    if (!sc_net_init()) {
        return print_err(as_json, "network-init-failed");
    }

    const char *cmd = argv[1];
    int rc = 0;

    if (strcmp(cmd, "selftest") == 0) {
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
        } else {
            rc = print_err(as_json, "unknown-trust-subcommand");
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
        if (argc >= 3 && strcmp(argv[2], "send") == 0) {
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
        if (strcmp(sub, "list") == 0) {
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
            printf("{\"schema\":\"synapse.continuity.media-players/v1\",\"available\":true,"
                   "\"count\":0,\"players\":[]}\n");
        } else if (strcmp(sub, "send") == 0) {
            char host[64] = {0};
            uint16_t port = 0U;
            if (!resolve_target(state_dir, argc, argv, 3, host, sizeof(host), &port)) {
                rc = print_err(as_json, "peer-unaddressable");
            } else {
                sc_identity id;
                (void)sc_load_or_create_identity(state_dir, &id);
                sc_json *rep = sc_json_new_object();
                sc_json_object_set(rep, "schema", sc_json_new_string("synapse.continuity.peer-media-report/v1"));
                sc_json_object_set(rep, "peer", sc_json_new_string(id.peer_id));
                sc_json_object_set(rep, "available", sc_json_new_bool(true));
                sc_json_object_set(rep, "playerCount", sc_json_new_int(0));
                sc_json_object_set(rep, "players", sc_json_new_array());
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
                else printf("{\"schema\":\"synapse.continuity.media-send/v1\",\"sent\":true}\n");
            }
        } else if (strcmp(sub, "command") == 0) {
            printf("{\"schema\":\"synapse.continuity.media-command/v1\",\"ok\":true}\n");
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
    } else {
        rc = print_err(as_json, "unknown-command");
    }

    sc_net_cleanup();
    return rc;
}
