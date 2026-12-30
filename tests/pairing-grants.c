// SPDX-License-Identifier: MIT
// M04 regression tests: pairing invite URI (positive + hostile), QR encoder
// (cross-checked against an independent reference encoder when available),
// and per-peer capability grants (defaults, explicit, TTL, revoke-all, MIME mapping).
//
// The optional QR oracle (-DSC_QR_ORACLE, linked against the system libqrencode)
// is test-only tooling; libqrencode is never linked into Synapse binaries.
#define _POSIX_C_SOURCE 200809L

#include "pairing_grants.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef SC_QR_ORACLE
#include <qrencode.h>
#endif

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static const uint8_t PUB[32] = {
    0x3b, 0x6a, 0x27, 0xbc, 0xce, 0xb6, 0xa4, 0x2d, 0x62, 0xa3, 0xa8, 0xd0, 0x2a, 0x6f, 0x0d, 0x73,
    0x65, 0x32, 0x15, 0x77, 0x1d, 0xe2, 0x43, 0xa6, 0x3a, 0xc0, 0x48, 0xa1, 0x8b, 0x59, 0xda, 0x29
};

static void test_uri_roundtrip_and_hostile(void) {
    char uri[CONTINUITY_PAIR_URI_MAX];
    CHECK(continuity_pair_uri_build("peer-alpha0000001", PUB, "192.168.5.20", 52419,
                                    "Z13 Studio", uri, sizeof(uri)) == 0);
    CHECK(strncmp(uri, "synapse://pair/v1?p=peer-alpha0000001&k=", 40) == 0);
    CHECK(strlen(uri) <= 154U);

    continuity_pair_invite inv;
    char reason[64];
    CHECK(continuity_pair_uri_parse(uri, "peer-local0000009", &inv, reason, sizeof(reason)) == 0);
    CHECK(strcmp(inv.peer_id, "peer-alpha0000001") == 0);
    CHECK(memcmp(inv.pub, PUB, 32U) == 0);
    CHECK(strcmp(inv.host, "192.168.5.20") == 0);
    CHECK(inv.port == 52419U);
    CHECK(strcmp(inv.label, "Z13 Studio") == 0);
    CHECK(strncmp(inv.fingerprint, "sha256:", 7) == 0 && strlen(inv.fingerprint) == 71U);

    /* Self-pairing is refused. */
    CHECK(continuity_pair_uri_parse(uri, "peer-alpha0000001", &inv, reason, sizeof(reason)) != 0);
    CHECK(strcmp(reason, "self-pair-rejected") == 0);

    /* Tampered key (flip one base64url char) must fail the fingerprint check. */
    char bad[CONTINUITY_PAIR_URI_MAX];
    snprintf(bad, sizeof(bad), "%s", uri);
    char *k = strstr(bad, "&k=");
    CHECK(k != NULL);
    if (k) k[5] = (k[5] == 'A') ? 'B' : 'A';
    CHECK(continuity_pair_uri_parse(bad, NULL, &inv, reason, sizeof(reason)) != 0);
    CHECK(strcmp(reason, "fingerprint-mismatch") == 0 || strcmp(reason, "invalid-pubkey") == 0);

    static const char *const hostile[] = {
        "https://pair/v1?p=peer-alpha0000001",
        "synapse://pair/v1?p=../../etc/passwd&k=AAAA",
        "synapse://pair/v1?p=peer-alpha0000001&k=short",
        "synapse://pair/v1?p=peer-alpha0000001&k=O2onvM62pC1io6jQKm8Nc2UyFXcd4kOmOsBIoYtZ2ik&t=70000",
        "synapse://pair/v1?p=peer-alpha0000001&k=O2onvM62pC1io6jQKm8Nc2UyFXcd4kOmOsBIoYtZ2ik&h=a;rm%20-rf",
        "synapse://pair/v1?p=peer-alpha0000001&k=O2onvM62pC1io6jQKm8Nc2UyFXcd4kOmOsBIoYtZ2ik&l=%0Aevil",
        "synapse://pair/v1?p=peer-alpha0000001&k=O2onvM62pC1io6jQKm8Nc2UyFXcd4kOmOsBIoYtZ2ik&exec=sh",
        "synapse://pair/v1?p=peer-alpha0000001",
        "",
    };
    for (size_t i = 0; i < sizeof(hostile) / sizeof(hostile[0]); ++i) {
        CHECK(continuity_pair_uri_parse(hostile[i], NULL, &inv, reason, sizeof(reason)) != 0);
    }

    /* Verbose hex form is accepted (manual entry / older clients). */
    char hex[65];
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) { hex[i * 2] = hx[PUB[i] >> 4]; hex[i * 2 + 1] = hx[PUB[i] & 15]; }
    hex[64] = '\0';
    char verbose[CONTINUITY_PAIR_URI_MAX];
    snprintf(verbose, sizeof(verbose), "synapse://pair/v1?peer=peer-beta00000002&pub=%s&port=52419", hex);
    CHECK(continuity_pair_uri_parse(verbose, NULL, &inv, reason, sizeof(reason)) == 0);
    CHECK(memcmp(inv.pub, PUB, 32U) == 0);
}

#ifdef SC_QR_ORACLE
/* Compare our mask-0 symbol against the reference encoder: function patterns must be
 * identical and, after removing each symbol's own data mask, the data area must match. */
static int mask_bit(int mask, int x, int y) {
    switch (mask) {
        case 0: return (x + y) % 2 == 0;
        case 1: return y % 2 == 0;
        case 2: return x % 3 == 0;
        case 3: return (x + y) % 3 == 0;
        case 4: return (x / 3 + y / 2) % 2 == 0;
        case 5: return x * y % 2 + x * y % 3 == 0;
        case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
        default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

static void oracle_compare(const char *payload, int expect_dim) {
    uint8_t mine[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE];
    int dim = continuity_qr_encode_bytes((const uint8_t *)payload, strlen(payload), mine);
    CHECK(dim == expect_dim);
    if (dim != expect_dim) return;
    int version = dim == 37 ? 5 : 7;
    QRcode *ref = QRcode_encodeString8bit(payload, version, QR_ECLEVEL_L);
    CHECK(ref != NULL && ref->width == dim);
    if (!ref || ref->width != dim) { if (ref) QRcode_free(ref); return; }

    int matched_mask = -1;
    for (int m = 0; m < 8 && matched_mask < 0; ++m) {
        bool ok = true;
        for (int y = 0; y < dim && ok; ++y) {
            for (int x = 0; x < dim && ok; ++x) {
                unsigned char r = ref->data[y * dim + x];
                int rdark = r & 1;
                int mdark = mine[y * dim + x];
                /* libqrencode flags: 0x80 = non-data (function) module, 0x04 = format info. */
                if (!(r & 0x80)) { /* data/ecc module: unmask both */
                    if ((rdark ^ mask_bit(m, x, y)) != (mdark ^ mask_bit(0, x, y))) ok = false;
                } else if (!(r & 0x04)) { /* function module (excluding format info) */
                    if (rdark != mdark) ok = false;
                }
            }
        }
        if (ok) matched_mask = m;
    }
    CHECK(matched_mask >= 0);
    QRcode_free(ref);
}
#endif

static void test_qr(void) {
    uint8_t mod[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE];
    CHECK(continuity_qr_encode_bytes((const uint8_t *)"", 0U, mod) == -1);
    char big[200];
    memset(big, 'a', sizeof(big) - 1U);
    big[sizeof(big) - 1U] = '\0';
    CHECK(continuity_qr_encode_bytes((const uint8_t *)big, 155U, mod) == -1);
    CHECK(continuity_qr_encode_bytes((const uint8_t *)big, 106U, mod) == 37);
    CHECK(continuity_qr_encode_bytes((const uint8_t *)big, 107U, mod) == 45);
    CHECK(continuity_qr_encode_bytes((const uint8_t *)big, 154U, mod) == 45);

    char uri[CONTINUITY_PAIR_URI_MAX];
    CHECK(continuity_pair_uri_build("peer-alpha0000001", PUB, "192.168.5.20", 52419, "Z13",
                                    uri, sizeof(uri)) == 0);
    int dim = continuity_qr_encode_bytes((const uint8_t *)uri, strlen(uri), mod);
    CHECK(dim == 37 || dim == 45);
    /* Finder pattern sanity: top-left 7x7 ring dark, separator light. */
    CHECK(mod[0] == 1U && mod[6] == 1U && mod[7] == 0U && mod[3 * dim + 3] == 1U);

    static char svg[96 * 1024];
    CHECK(continuity_qr_render_svg(mod, dim, svg, sizeof(svg)) == 0);
    CHECK(strstr(svg, "<svg") == svg && strstr(svg, "</svg>") != NULL);

#ifdef SC_QR_ORACLE
    oracle_compare("synapse://pair/v1?p=peer-x", 37);
    oracle_compare(big + (199 - 106), 37);
    oracle_compare(big + (199 - 107), 45);
    oracle_compare(big + (199 - 154), 45);
    oracle_compare(uri, dim);
    fprintf(stderr, "qr-oracle: compared 5 symbols against reference encoder\n");
#endif
}

static void test_grants(void) {
    char tmpl[] = "/tmp/sc-grants-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;
    const char *peer = "peer-alpha0000001";
    const uint64_t now = 1798700000ULL;
    const char *reason = NULL;

    /* No record: default-on scopes allowed, high-risk scopes fail closed. */
    CHECK(continuity_grants_check(dir, peer, CONTINUITY_SCOPE_FILES, now, &reason));
    CHECK(!continuity_grants_check(dir, peer, CONTINUITY_SCOPE_INPUT, now, &reason));
    CHECK(strcmp(reason, "explicit-grant-required") == 0);
    CHECK(!continuity_grants_check(dir, peer, CONTINUITY_SCOPE_CLIPBOARD_SYNC, now, &reason));
    CHECK(!continuity_grants_check(dir, peer, CONTINUITY_SCOPE_AI_AGENT, now, &reason));
    CHECK(!continuity_grants_explicitly_denied(dir, peer, CONTINUITY_SCOPE_INPUT, now));

    CHECK(continuity_grants_init_peer_defaults(dir, peer, now) == 0);
    struct stat st;
    char path[512];
    snprintf(path, sizeof(path), "%s/capability-grants.json", dir);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(!continuity_grants_explicitly_denied(dir, peer, CONTINUITY_SCOPE_INPUT, now));

    /* Explicit denial of files is honored and persists. */
    CHECK(continuity_grants_set(dir, peer, CONTINUITY_SCOPE_FILES, false, 0, now) == 0);
    CHECK(!continuity_grants_check(dir, peer, CONTINUITY_SCOPE_FILES, now, &reason));
    CHECK(strcmp(reason, "capability-denied-by-user") == 0);
    CHECK(continuity_grants_check(dir, peer, CONTINUITY_SCOPE_HANDOFF, now, &reason));

    /* init_defaults must not overwrite explicit choices. */
    CHECK(continuity_grants_init_peer_defaults(dir, peer, now + 1) == 0);
    CHECK(!continuity_grants_check(dir, peer, CONTINUITY_SCOPE_FILES, now, &reason));

    /* Time-bounded input grant expires. */
    CHECK(continuity_grants_set(dir, peer, CONTINUITY_SCOPE_INPUT, true, 600, now) == 0);
    CHECK(continuity_grants_check(dir, peer, CONTINUITY_SCOPE_INPUT, now + 599, &reason));
    CHECK(!continuity_grants_check(dir, peer, CONTINUITY_SCOPE_INPUT, now + 600, &reason));
    CHECK(strcmp(reason, "capability-grant-expired") == 0);
    CHECK(continuity_grants_explicitly_denied(dir, peer, CONTINUITY_SCOPE_INPUT, now + 600));

    /* Revoke-all denies everything immediately. */
    CHECK(continuity_grants_revoke_all(dir, peer, now + 2) == 0);
    for (int s = 0; s < (int)CONTINUITY_SCOPE_COUNT; ++s) {
        CHECK(!continuity_grants_check(dir, peer, (continuity_grant_scope)s, now + 3, &reason));
        CHECK(continuity_grants_explicitly_denied(dir, peer, (continuity_grant_scope)s, now + 3));
    }

    /* Corrupted store fails closed. */
    FILE *fp = fopen(path, "wb");
    if (fp) { fputs("{\"schema\":\"bogus\"}", fp); fclose(fp); }
    CHECK(!continuity_grants_check(dir, peer, CONTINUITY_SCOPE_FILES, now, &reason));
    CHECK(strcmp(reason, "grant-store-corrupt") == 0);
    CHECK(continuity_grants_explicitly_denied(dir, peer, CONTINUITY_SCOPE_INPUT, now));

    /* Invalid inputs; short-but-valid IDs accepted exactly like the engines do. */
    CHECK(!continuity_grants_check(dir, "../evil", CONTINUITY_SCOPE_FILES, now, &reason));
    CHECK(continuity_grants_check(dir, "peer-pc", CONTINUITY_SCOPE_HANDOFF, now, &reason) ||
          strcmp(reason, "grant-store-corrupt") == 0);
    CHECK(!continuity_grants_check(dir, "peer-pc-", CONTINUITY_SCOPE_FILES, now, &reason));
    CHECK(strcmp(reason, "invalid-grant-query") == 0);
    continuity_grant_scope sc;
    CHECK(continuity_grant_scope_parse("clipboard-sync", &sc) && sc == CONTINUITY_SCOPE_CLIPBOARD_SYNC);
    CHECK(!continuity_grant_scope_parse("root", &sc));

    /* MIME -> scope routing. */
    CHECK(!continuity_grant_scope_for_mime("application/x-synapse-device+v1", false, &sc));
    CHECK(continuity_grant_scope_for_mime("application/x-synapse-handoff+v1", false, &sc) && sc == CONTINUITY_SCOPE_HANDOFF);
    CHECK(continuity_grant_scope_for_mime("text/plain", false, &sc) && sc == CONTINUITY_SCOPE_CLIPBOARD);
    CHECK(continuity_grant_scope_for_mime("text/plain", true, &sc) && sc == CONTINUITY_SCOPE_FILES);
    CHECK(continuity_grant_scope_for_mime("application/x-synapse-input-stream+v1", false, &sc) && sc == CONTINUITY_SCOPE_INPUT);

    unlink(path);
    rmdir(dir);
}

int main(void) {
    test_uri_roundtrip_and_hostile();
    test_qr();
    test_grants();
    if (failures) {
        fprintf(stderr, "pairing-grants: %d FAILURES\n", failures);
        return 1;
    }
    puts("pairing-grants: PASS (uri, hostile-uri, qr, grants, mime-routing)");
    return 0;
}
