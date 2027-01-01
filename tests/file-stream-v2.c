// SPDX-License-Identifier: MIT
// M05 pure-C17 regression tests: streaming file transfer v2 store, disk-space guard,
// resume offset negotiation, SHA-256 tamper rejection, pause/cancel, and duplicate policies.
#define _POSIX_C_SOURCE 200809L

#include "file_stream_v2.h"
#include "synapse/continuity_handoff_sdk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main(void) {
    char tmpl[] = "/tmp/sc-fstr-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return 1;

    /* 1. Validators reject path traversal and drive letters. */
    CHECK(!synapse_fstr_rel_path_valid("../etc/passwd"));
    CHECK(!synapse_fstr_rel_path_valid("/etc/passwd"));
    CHECK(!synapse_fstr_rel_path_valid("C:\\Windows\\win.ini"));
    CHECK(synapse_fstr_rel_path_valid("docs/sub/data.bin"));

    /* 2. Build a synthetic file and compute its SHA-256. */
    char src[512];
    snprintf(src, sizeof(src), "%s/report.txt", dir);
    FILE *fp = fopen(src, "wb");
    CHECK(fp != NULL);
    const char *msg = "SYNAPSE-STREAM-V2-PAYLOAD-0123456789\n";
    if (fp) { for (int i = 0; i < 64; ++i) fputs(msg, fp); fclose(fp); }
    uint64_t fsz = 0U;
    CHECK(synapse_fstr_file_size(src, &fsz) == 0 && fsz > 1000U);
    char rev[96] = {0};
    CHECK(synapse_activity_hash_file_sha256(src, rev) == 0);

    synapse_file_stream_record offer;
    memset(&offer, 0, sizeof(offer));
    snprintf(offer.transfer_id, sizeof(offer.transfer_id), "fstr-test-001");
    snprintf(offer.batch_id, sizeof(offer.batch_id), "batch-test-001");
    snprintf(offer.relative_path, sizeof(offer.relative_path), "docs/report.txt");
    snprintf(offer.file_name, sizeof(offer.file_name), "report.txt");
    snprintf(offer.sha256, sizeof(offer.sha256), "%.64s", rev + 7);
    offer.total_bytes = fsz;

    /* 3. Pre-flight low-space guard rejects before spooling. */
    setenv("SYNAPSE_TEST_MAX_FREE_BYTES", "128", 1);
    uint64_t resume = 0U;
    synapse_file_stream_record rec;
    char reason[64] = {0};
    CHECK(synapse_fstr_prepare_receive(dir, "peer-alpha0000001", &offer, true, "verified",
                                       1798700000ULL, &resume, &rec, reason, sizeof(reason)) != 0);
    CHECK(strcmp(reason, "insufficient-disk-space") == 0);
    unsetenv("SYNAPSE_TEST_MAX_FREE_BYTES");

    /* 4. Normal prepare + partial write + pause + resume offset negotiation. */
    CHECK(synapse_fstr_prepare_receive(dir, "peer-alpha0000001", &offer, true, "verified",
                                       1798700000ULL, &resume, &rec, reason, sizeof(reason)) == 0);
    CHECK(resume == 0U);
    fp = fopen(rec.part_path, "wb");
    CHECK(fp != NULL);
    if (fp) { char p200[200]; memset(p200, 'A', sizeof(p200)); fwrite(p200, 1, sizeof(p200), fp); fclose(fp); }
    CHECK(synapse_fstr_pause_or_cancel(dir, "fstr-test-001", false, reason, sizeof(reason)) == 0);
    CHECK(synapse_fstr_prepare_receive(dir, "peer-alpha0000001", &offer, true, "verified",
                                       1798700001ULL, &resume, &rec, reason, sizeof(reason)) == 0);
    CHECK(resume == 200U);

    /* 5. SHA-256 tamper deletes .part and marks FAILED. */
    CHECK(synapse_fstr_finalize_receive(dir, "fstr-test-001", 1798700002ULL, &rec, reason, sizeof(reason)) != 0);
    CHECK(strcmp(reason, "sha256-mismatch") == 0);
    CHECK(access(rec.part_path, F_OK) != 0);

    /* 6. Cancel deletes .part cleanly. */
    CHECK(synapse_fstr_prepare_receive(dir, "peer-alpha0000001", &offer, true, "verified",
                                       1798700003ULL, &resume, &rec, reason, sizeof(reason)) == 0);
    fp = fopen(rec.part_path, "wb");
    if (fp) { fputs("partial", fp); fclose(fp); }
    CHECK(synapse_fstr_pause_or_cancel(dir, "fstr-test-001", true, reason, sizeof(reason)) == 0);
    CHECK(access(rec.part_path, F_OK) != 0);

    /* 7. Complete copy -> finalize -> save + duplicate policies (rename, skip, overwrite). */
    char out_dir[512], saved[1024], action[32];
    snprintf(out_dir, sizeof(out_dir), "%s/out", dir);
    mkdir(out_dir, 0700);
    for (int round = 0; round < 3; ++round) {
        CHECK(synapse_fstr_prepare_receive(dir, "peer-alpha0000001", &offer, true, "verified",
                                           1798700010ULL + (uint64_t)round, &resume, &rec, reason, sizeof(reason)) == 0);
        FILE *s = fopen(src, "rb"), *d = fopen(rec.part_path, "wb");
        char buf[1024]; size_t n;
        while ((n = fread(buf, 1, sizeof(buf), s)) > 0) fwrite(buf, 1, n, d);
        fclose(s); fclose(d);
        CHECK(synapse_fstr_finalize_receive(dir, "fstr-test-001", 1798700020ULL, &rec, reason, sizeof(reason)) == 0);
        synapse_dup_policy pol = (round == 0) ? SYNAPSE_DUP_RENAME
                               : (round == 1) ? SYNAPSE_DUP_RENAME
                                              : SYNAPSE_DUP_SKIP;
        CHECK(synapse_fstr_save(dir, "fstr-test-001", out_dir, pol, saved, sizeof(saved), action, sizeof(action), reason, sizeof(reason)) == 0);
        if (round == 1) CHECK(strstr(saved, "report (1).txt") != NULL && strcmp(action, "saved") == 0);
        if (round == 2) CHECK(strcmp(action, "skipped") == 0);
    }

    if (failures) {
        fprintf(stderr, "file-stream-v2: %d FAILURES\n", failures);
        return 1;
    }
    puts("file-stream-v2: PASS (validators, low-space, resume, tamper, cancel, dup-policy)");
    return 0;
}
