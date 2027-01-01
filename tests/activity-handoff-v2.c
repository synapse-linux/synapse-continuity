// SPDX-License-Identifier: MIT
// M07 pure-C17 regression tests for Activity Handoff v2 & Public SDK:
//   - Round-trip JSON serialization/deserialization of all anchors
//   - Hostile input rejection (path traversal, drive letters, unsafe URI, nested JSON, bad TTL)
//   - Streaming SHA-256 vector verification
//   - Revision conflict detection & all 4 conflict policies (abort, transfer-latest-first,
//     open-local-at-anchor, open-side-by-side)
//   - Safe non-shell execv() launch (no shell interpolation even with `$(id);echo pwned` in title)
#define _POSIX_C_SOURCE 200809L

#include "synapse/continuity_handoff_sdk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static void test_sha256_vector(const char *dir) {
    char p[512];
    snprintf(p, sizeof(p), "%s/abc.txt", dir);
    FILE *fp = fopen(p, "wb");
    CHECK(fp != NULL);
    if (fp) { fputs("abc", fp); fclose(fp); }
    char rev[96] = {0};
    CHECK(synapse_activity_hash_file_sha256(p, rev) == 0);
    /* FIPS 180-4 SHA-256("abc") */
    CHECK(strcmp(rev, "sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    unlink(p);
}

static void test_roundtrip_and_hostile(void) {
    synapse_activity_v2 in;
    memset(&in, 0, sizeof(in));
    snprintf(in.resource_id, sizeof(in.resource_id), "res-engine-01");
    snprintf(in.app_id, sizeof(in.app_id), "org.paranoid.ide");
    in.family = SYNAPSE_ACTIVITY_FAMILY_CODE_IDE;
    snprintf(in.relative_path, sizeof(in.relative_path), "src/engine.c");
    snprintf(in.document_revision, sizeof(in.document_revision),
             "sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    snprintf(in.title, sizeof(in.title), "Engine $(id);echo pwned");
    in.cursor_line = 142;
    in.cursor_column = 18;
    in.selection_start_line = 142;
    in.selection_start_col = 5;
    in.selection_end_line = 142;
    in.selection_end_col = 29;
    in.open_mode = SYNAPSE_OPEN_MODE_EDIT;
    snprintf(in.logical_state_json, sizeof(in.logical_state_json), "{\"branch\":\"develop\",\"zoom\":110}");
    in.ttl_seconds = 600;
    in.created_at = 1798700000ULL;
    in.expires_at = 1798700600ULL;

    char wire[SYNAPSE_ACTIVITY_DOC_MAX];
    CHECK(synapse_activity_to_wire_json(&in, wire, sizeof(wire)) == 0);

    synapse_activity_v2 out;
    char reason[64] = {0};
    CHECK(synapse_activity_from_wire_json(wire, strlen(wire), &out, reason, sizeof(reason)) == 0);
    CHECK(strcmp(out.resource_id, "res-engine-01") == 0);
    CHECK(strcmp(out.app_id, "org.paranoid.ide") == 0);
    CHECK(out.family == SYNAPSE_ACTIVITY_FAMILY_CODE_IDE);
    CHECK(strcmp(out.relative_path, "src/engine.c") == 0);
    CHECK(strcmp(out.document_revision, in.document_revision) == 0);
    CHECK(out.cursor_line == 142 && out.cursor_column == 18);
    CHECK(out.selection_start_line == 142 && out.selection_end_col == 29);
    CHECK(out.open_mode == SYNAPSE_OPEN_MODE_EDIT);
    CHECK(strcmp(out.logical_state_json, "{\"branch\":\"develop\",\"zoom\":110}") == 0);

    /* Hostile validators */
    CHECK(!synapse_activity_relative_path_valid("../etc/passwd"));
    CHECK(!synapse_activity_relative_path_valid("/etc/passwd"));
    CHECK(!synapse_activity_relative_path_valid("C:\\Windows\\win.ini"));
    CHECK(!synapse_activity_relative_path_valid("src/../../evil.c"));
    CHECK(synapse_activity_relative_path_valid("src/engine.c"));

    CHECK(!synapse_activity_uri_valid("javascript:alert(1)"));
    CHECK(!synapse_activity_uri_valid("file:///etc/passwd"));
    CHECK(synapse_activity_uri_valid("https://synapse-linux.github.io/continuity/"));
    CHECK(synapse_activity_uri_valid("workspace://synapse-linux/docs/roadmap.md"));

    CHECK(!synapse_activity_logical_state_valid("{\"nested\":{\"a\":1}}"));
    CHECK(!synapse_activity_logical_state_valid("[1,2,3]"));
    CHECK(synapse_activity_logical_state_valid("{\"page\":42,\"dark\":true,\"note\":\"ok\"}"));

    /* Bad TTL rejected */
    in.ttl_seconds = 5;
    CHECK(synapse_activity_to_wire_json(&in, wire, sizeof(wire)) != 0);
}

static void test_conflict_and_safe_launch(const char *dir) {
    char ws[512], src[600], handler_sh[512], out_argv[512];
    snprintf(ws, sizeof(ws), "%s/ws", dir);
    mkdir(ws, 0700);
    snprintf(src, sizeof(src), "%s/engine.c", ws);
    FILE *fp = fopen(src, "wb");
    CHECK(fp != NULL);
    if (fp) { fputs("int main(void){return 0;}\n", fp); fclose(fp); }

    char rev[96] = {0};
    CHECK(synapse_activity_hash_file_sha256(src, rev) == 0);

    /* Safe handler script that records its exact argv lines to a file. */
    snprintf(handler_sh, sizeof(handler_sh), "%s/mock-ide.sh", dir);
    snprintf(out_argv, sizeof(out_argv), "%s/argv.txt", dir);
    fp = fopen(handler_sh, "wb");
    CHECK(fp != NULL);
    if (fp) {
        fprintf(fp, "#!/bin/sh\nfor a in \"$@\"; do printf '%%s\\n' \"$a\"; done > \"%s\"\n", out_argv);
        fclose(fp);
    }
    chmod(handler_sh, 0700);

    synapse_activity_handler h;
    memset(&h, 0, sizeof(h));
    snprintf(h.app_id, sizeof(h.app_id), "org.paranoid.ide");
    snprintf(h.executable, sizeof(h.executable), "%s", handler_sh);
    snprintf(h.workspace_root, sizeof(h.workspace_root), "%s", ws);
    snprintf(h.args[0], sizeof(h.args[0]), "{file}");
    snprintf(h.args[1], sizeof(h.args[1]), "{line}:{column}");
    snprintf(h.args[2], sizeof(h.args[2]), "{revision}");
    snprintf(h.args[3], sizeof(h.args[3]), "{title}");
    h.arg_count = 4;
    char reason[64] = {0};
    CHECK(synapse_activity_handler_register(dir, &h, reason, sizeof(reason)) == 0);

    /* Record incoming activity */
    synapse_activity_v2 in;
    memset(&in, 0, sizeof(in));
    snprintf(in.app_id, sizeof(in.app_id), "org.paranoid.ide");
    in.family = SYNAPSE_ACTIVITY_FAMILY_CODE_IDE;
    snprintf(in.relative_path, sizeof(in.relative_path), "engine.c");
    snprintf(in.document_revision, sizeof(in.document_revision), "%s", rev);
    snprintf(in.title, sizeof(in.title), "Safe $(id);echo PWNED");
    in.cursor_line = 77;
    in.cursor_column = 9;
    in.open_mode = SYNAPSE_OPEN_MODE_EDIT;
    in.ttl_seconds = 600;
    char wire[SYNAPSE_ACTIVITY_DOC_MAX];
    CHECK(synapse_activity_to_wire_json(&in, wire, sizeof(wire)) == 0);

    synapse_activity_v2 rec;
    CHECK(synapse_activity_record(dir, "peer-alpha0000001", wire, strlen(wire),
                                  true, "verified", 1798700000ULL, &rec, reason, sizeof(reason)) == 0);

    /* 1. Matched revision -> launches handler with literal argv (no shell eval!) */
    synapse_activity_resume_plan plan;
    CHECK(synapse_activity_plan_resume(dir, &rec, NULL, SYNAPSE_CONFLICT_POLICY_ABORT, &plan) == 0);
    CHECK(plan.conflict_status == SYNAPSE_CONFLICT_MATCHED);
    CHECK(!plan.requires_resolution && plan.can_launch && !plan.keep_pending);
    CHECK(synapse_activity_execute_plan(&plan) == 0);
    fp = fopen(out_argv, "rb");
    CHECK(fp != NULL);
    if (fp) {
        char buf[1024] = {0};
        size_t rd = fread(buf, 1, sizeof(buf) - 1, fp);
        fclose(fp);
        buf[rd] = '\0';
        CHECK(strstr(buf, "77:9\n") != NULL);
        CHECK(strstr(buf, "Safe $(id);echo PWNED\n") != NULL);
    }

    /* 2. Modify 1 byte -> revision-mismatch aborts by default & keeps pending */
    fp = fopen(src, "wb");
    if (fp) { fputs("int main(void){return 1;}\n", fp); fclose(fp); }
    CHECK(synapse_activity_plan_resume(dir, &rec, NULL, SYNAPSE_CONFLICT_POLICY_ABORT, &plan) == 0);
    CHECK(plan.conflict_status == SYNAPSE_CONFLICT_MISMATCH);
    CHECK(plan.requires_resolution && !plan.can_launch && plan.keep_pending);

    /* 3. transfer-latest-first also keeps pending */
    CHECK(synapse_activity_plan_resume(dir, &rec, NULL, SYNAPSE_CONFLICT_POLICY_TRANSFER_FIRST, &plan) == 0);
    CHECK(plan.requires_resolution && plan.keep_pending);

    /* 4. open-side-by-side creates 0600 conflict sidecar JSON */
    CHECK(synapse_activity_plan_resume(dir, &rec, NULL, SYNAPSE_CONFLICT_POLICY_SIDE_BY_SIDE, &plan) == 0);
    CHECK(!plan.requires_resolution && plan.can_launch && plan.sidecar_path[0] != '\0');
    struct stat st;
    CHECK(stat(plan.sidecar_path, &st) == 0 && (st.st_mode & 0777) == 0600);

    /* 5. open-local-at-anchor resolves cleanly without touching file */
    CHECK(synapse_activity_plan_resume(dir, &rec, NULL, SYNAPSE_CONFLICT_POLICY_OPEN_LOCAL, &plan) == 0);
    CHECK(!plan.requires_resolution && plan.can_launch);

    /* 6. local-missing detected when file does not exist */
    unlink(src);
    CHECK(synapse_activity_plan_resume(dir, &rec, NULL, SYNAPSE_CONFLICT_POLICY_ABORT, &plan) == 0);
    CHECK(plan.conflict_status == SYNAPSE_CONFLICT_LOCAL_MISSING);
    CHECK(plan.requires_resolution && plan.keep_pending);
}

int main(void) {
    char tmpl[] = "/tmp/sc-actv2-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return 1;
    test_sha256_vector(dir);
    test_roundtrip_and_hostile();
    test_conflict_and_safe_launch(dir);
    if (failures) {
        fprintf(stderr, "activity-handoff-v2: %d FAILURES\n", failures);
        return 1;
    }
    puts("activity-handoff-v2: PASS (sha256, roundtrip, hostile, conflict-policies, safe-exec)");
    return 0;
}
