// SPDX-License-Identifier: MIT
// M06 unit tests for pure-C17 Universal Opt-In Multi-MIME Clipboard Sync v2.
#include "clipboard_sync_v2.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define mk_dir(p) _mkdir(p)
#else
#include <unistd.h>
#define mk_dir(p) mkdir((p), 0700)
#endif

static void assert_zero_leak(const char *state_dir, const char *secret_sentinel) {
    char tmp_path[512];
    snprintf(tmp_path, sizeof(tmp_path), "%s/leak-check.json", state_dir);
    FILE *fp = fopen(tmp_path, "wb+");
    assert(fp != NULL);
    synapse_clipsync_write_status_json(fp, state_dir, 1000U);
    synapse_clipsync_write_list_json(fp, state_dir, 1000U);
    synapse_clipsync_write_snapshot_summary_json(fp, state_dir, 1000U);
    long sz = ftell(fp);
    assert(sz > 0);
    fseek(fp, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1U);
    assert(buf != NULL);
    size_t got = fread(buf, 1U, (size_t)sz, fp);
    fclose(fp);
    buf[got] = '\0';
    assert(strstr(buf, secret_sentinel) == NULL);
    free(buf);
    remove(tmp_path);
}

int main(void) {
    const char *dir = "/tmp/synapse-m06-clipsync-unit";
    mk_dir(dir);

    /* 1. Opt-in default-off refusal */
    synapse_clipsync_config cfg;
    assert(synapse_clipsync_config_load(dir, &cfg) == 0);
    const char *reason = NULL;
    assert(!synapse_clipsync_peer_can_receive(&cfg, "peer-alpha", 1000U, &reason));
    assert(strcmp(reason, "opt-in-required") == 0);
    assert(!synapse_clipsync_peer_can_send(&cfg, "peer-alpha", 1000U, &reason));

    /* 2. Directional enforcement + single-owner lease handoff */
    assert(synapse_clipsync_config_set_peer(dir, "peer-alpha", SYNAPSE_CLIPDIR_SEND, 120U, true, 1000U) == 0);
    synapse_clipsync_config_load(dir, &cfg);
    assert(synapse_clipsync_peer_can_send(&cfg, "peer-alpha", 1000U, &reason));
    assert(!synapse_clipsync_peer_can_receive(&cfg, "peer-alpha", 1000U, &reason));
    assert(strcmp(reason, "direction-receive-disabled") == 0);

    assert(synapse_clipsync_config_set_peer(dir, "peer-beta", SYNAPSE_CLIPDIR_BIDIRECTIONAL, 300U, true, 1001U) == 0);
    synapse_clipsync_config_load(dir, &cfg);
    assert(synapse_clipsync_peer_can_send(&cfg, "peer-beta", 1001U, &reason));
    assert(synapse_clipsync_peer_can_receive(&cfg, "peer-beta", 1001U, &reason));
    assert(!synapse_clipsync_peer_can_send(&cfg, "peer-alpha", 1001U, &reason));
    assert(strcmp(reason, "send-owner-conflict") == 0);

    /* 3. Sensitive-content exclusion */
    const char *secret = "TOP_SECRET_SENTINEL_998877";
    synapse_clipsync_rep_input srep = {
        .mime = "text/plain",
        .data = (const uint8_t *)secret,
        .data_len = strlen(secret),
    };
    char *env = NULL;
    size_t env_len = 0U;
    char id[48], sha[65], rbuf[64];
    assert(synapse_clipsync_build_envelope("peer-alpha", &srep, 1U, 300U,
                                           "x-kde-passwordManagerHint", 1000U,
                                           id, sizeof(id), sha, sizeof(sha),
                                           &env, &env_len, rbuf, sizeof(rbuf)) != 0);
    assert(strcmp(rbuf, "excluded-sensitive") == 0);
    assert(synapse_clipsync_is_sensitive("org.nspasteboard.ConcealedType"));
    assert(synapse_clipsync_is_sensitive("ExcludeClipboardContentFromMonitorProcessing"));

    /* 4. Multi-MIME bundle build + receive + zero-leak check */
    const char *plain = "Hello Synapse Continuity M06 SENTINEL_PAYLOAD_XYZZY";
    const char *html = "<b>Hello Synapse M06</b>";
    synapse_clipsync_rep_input reps[2] = {
        {.mime = "text/plain", .data = (const uint8_t *)plain, .data_len = strlen(plain)},
        {.mime = "text/html", .data = (const uint8_t *)html, .data_len = strlen(html)},
    };
    assert(synapse_clipsync_build_envelope("peer-beta", reps, 2U, 60U,
                                           NULL, 1000U,
                                           id, sizeof(id), sha, sizeof(sha),
                                           &env, &env_len, rbuf, sizeof(rbuf)) == 0);
    assert(env != NULL && env_len > 0U);

    /* Self-origin loop rejection */
    synapse_clipsync_item item;
    assert(synapse_clipsync_receive(dir, "peer-beta", "peer-beta", env, env_len,
                                    true, "trusted", 1005U,
                                    &item, rbuf, sizeof(rbuf)) != 0);
    assert(strcmp(rbuf, "duplicate-loop-suppressed") == 0);

    /* Valid receive */
    assert(synapse_clipsync_receive(dir, "peer-local", "peer-beta", env, env_len,
                                    true, "trusted", 1005U,
                                    &item, rbuf, sizeof(rbuf)) == 0);
    assert(item.rep_count == 2U);
    assert_zero_leak(dir, "SENTINEL_PAYLOAD_XYZZY");

    /* Duplicate SHA-256 anti-loop suppression */
    assert(synapse_clipsync_receive(dir, "peer-local", "peer-beta", env, env_len,
                                    true, "trusted", 1006U,
                                    &item, rbuf, sizeof(rbuf)) != 0);
    assert(strcmp(rbuf, "duplicate-loop-suppressed") == 0);
    free(env);

    /* 5. Apply + SHA-256 verified write */
    const char *out_file = "/tmp/synapse-m06-clipsync-unit/applied.txt";
    assert(synapse_clipsync_apply(dir, item.id, out_file, 1010U,
                                  &item, rbuf, sizeof(rbuf)) == 0);
    FILE *af = fopen(out_file, "rb");
    assert(af != NULL);
    char check[128] = {0};
    size_t n = fread(check, 1U, sizeof(check) - 1U, af);
    fclose(af);
    assert(n == strlen(plain) && memcmp(check, plain, n) == 0);
    remove(out_file);

    /* 6. Temporary pause + resume */
    assert(synapse_clipsync_set_pause(dir, 120U, 1020U) == 0);
    synapse_clipsync_config_load(dir, &cfg);
    assert(!synapse_clipsync_peer_can_receive(&cfg, "peer-beta", 1050U, &reason));
    assert(strcmp(reason, "clipboard-sync-paused") == 0);
    assert(synapse_clipsync_set_pause(dir, 0U, 1051U) == 0);
    synapse_clipsync_config_load(dir, &cfg);
    assert(synapse_clipsync_peer_can_receive(&cfg, "peer-beta", 1051U, &reason));

    /* 7. All 5 MIME types allowlisted */
    assert(synapse_clipsync_mime_allowed("text/plain"));
    assert(synapse_clipsync_mime_allowed("text/uri-list"));
    assert(synapse_clipsync_mime_allowed("text/html"));
    assert(synapse_clipsync_mime_allowed("image/png"));
    assert(synapse_clipsync_mime_allowed(SYNAPSE_CLIPSYNC_FILE_REFS_MIME));
    assert(!synapse_clipsync_mime_allowed("application/x-executable"));

    printf("clipboard-sync-v2-unit=PASS\n");
    return 0;
}
