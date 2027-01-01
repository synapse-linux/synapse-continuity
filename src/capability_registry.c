// SPDX-License-Identifier: MIT
// Shared C17 Dynamic Capability Registry for Synapse Continuity (Linux, Windows, macOS).
// Distinguishes implemented, compiled, locallyAvailable, remoteSupported, userAuthorized,
// sessionActive, testQualified, releaseQualified, temporarilyUnavailable, and unavailableReason.

#include "capability_registry.h"

#include <string.h>

typedef enum {
    CAP_REQ_NONE = 0,
    CAP_REQ_CLIPBOARD,
    CAP_REQ_INPUT,
    CAP_REQ_MEDIA,
    CAP_REQ_TOUCH_DISPLAY,
    CAP_REQ_MOBILE_COMPANION,
    CAP_REQ_STREAM_DESIGN,
    CAP_REQ_DEFERRED
} cap_local_req;

typedef struct {
    const char *id;
    const char *slug;
    const char *contract;
    bool implemented;
    bool compiled_win32;
    bool compiled_macos;
    bool compiled_linux;
    cap_local_req req;
    bool needs_peer_trust;
    const char *test_qualified;
} cap_static_meta;

static const cap_static_meta k_meta[CONTINUITY_REGISTRY_COUNT] = {
    {"CONT-01", "peer-file-transfer", "synapse.continuity.file-stream/v2",
     true, true, true, true, CAP_REQ_NONE, true, "automated-tests-passed"},
    {"CONT-02", "universal-clipboard", "synapse.continuity.clipboard-sync/v2",
     true, true, true, true, CAP_REQ_CLIPBOARD, true, "automated-tests-passed"},
    {"CONT-03", "application-activity-handoff", "synapse.continuity.activity-handoff/v2",
     true, true, true, true, CAP_REQ_NONE, true, "automated-tests-passed"},
    {"CONT-04", "universal-keyboard-pointer", "synapse.continuity.input-sharing/v2",
     true, true, true, true, CAP_REQ_INPUT, true, "automated-tests-passed"},
    {"CONT-05", "wireless-extended-display", "synapse.continuity.wireless-display/v1",
     false, false, false, false, CAP_REQ_STREAM_DESIGN, true, "none"},
    {"CONT-06", "media-and-screen-receiver", "synapse.continuity.media-control/v1",
     true, true, false, true, CAP_REQ_MEDIA, true, "automated-tests-passed"},
    {"CONT-07", "mobile-text-message-relay", "synapse.continuity.notifications/v1",
     false, false, false, false, CAP_REQ_MOBILE_COMPANION, true, "none"},
    {"CONT-08", "mobile-camera-webcam", "synapse.continuity.remote-camera/v1",
     false, false, false, false, CAP_REQ_MOBILE_COMPANION, true, "none"},
    {"CONT-09", "mobile-photo-and-document-scan", "synapse.continuity.capture-request/v1",
     false, false, false, false, CAP_REQ_MOBILE_COMPANION, true, "none"},
    {"CONT-10", "secondary-device-markup-sketch", "synapse.continuity.activity-handoff/v2",
     false, false, false, false, CAP_REQ_STREAM_DESIGN, true, "none"},
    {"CONT-11", "instant-mobile-hotspot", "synapse.continuity.hotspot/v1",
     false, false, false, false, CAP_REQ_MOBILE_COMPANION, true, "none"},
    {"CONT-12", "mobile-voice-call-relay", "synapse.continuity.telephony/v1",
     false, false, false, false, CAP_REQ_MOBILE_COMPANION, true, "none"},
    {"CONT-13", "mobile-screen-mirroring", "synapse.continuity.mobile-mirror/v1",
     false, false, false, false, CAP_REQ_MOBILE_COMPANION, true, "none"},
    {"CONT-14", "remote-mobile-widgets", "synapse.continuity.remote-widgets/v1",
     false, false, false, false, CAP_REQ_MOBILE_COMPANION, true, "none"},
    {"CONT-15", "cross-device-payment-approval", "none",
     false, false, false, false, CAP_REQ_DEFERRED, false, "deferred"},
    {"CONT-16", "wearable-session-unlock", "none",
     false, false, false, false, CAP_REQ_DEFERRED, false, "deferred"},
    {"CONT-17", "television-remote-camera", "none",
     false, false, false, false, CAP_REQ_DEFERRED, false, "deferred"},
    {"CONT-18", "headset-virtual-desktop", "none",
     false, false, false, false, CAP_REQ_DEFERRED, false, "deferred"},
    {"CONT-19", "headset-view-broadcast", "none",
     false, false, false, false, CAP_REQ_DEFERRED, false, "deferred"},
    {"SYN-01", "authenticated-device-telemetry", "synapse.continuity.device/v1",
     true, true, true, true, CAP_REQ_NONE, true, "automated-tests-passed"},
    {"SYN-02", "optin-device-locator-ring", "synapse.continuity.ring-status/v1",
     true, true, true, true, CAP_REQ_NONE, true, "automated-tests-passed"},
    {"SYN-03", "open-app-handoff-sdk", "synapse.continuity.activity-handoff/v2",
     true, true, true, true, CAP_REQ_NONE, true, "automated-tests-passed"},
    {"SYN-04", "non-activating-touch-deck", "synapse.continuity.touch-display/v1",
     true, true, true, true, CAP_REQ_TOUCH_DISPLAY, false, "automated-tests-passed"},
    {"SYN-05", "consent-gated-agent-api", "synapse.continuity.capabilities/v2",
     true, true, true, true, CAP_REQ_NONE, false, "automated-tests-passed"}
};

static void json_write_escaped(FILE *out, const char *s) {
    fputc('"', out);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
            if (*p == '"' || *p == '\\') {
                fputc('\\', out);
                fputc((int)*p, out);
            } else if (*p < 0x20U) {
                fprintf(out, "\\u%04x", (unsigned)*p);
            } else {
                fputc((int)*p, out);
            }
        }
    }
    fputc('"', out);
}

static bool is_compiled_for_host(const cap_static_meta *m) {
#if defined(_WIN32)
    return m->compiled_win32;
#elif defined(__APPLE__)
    return m->compiled_macos;
#else
    return m->compiled_linux;
#endif
}

static const char *eval_remote_support(const cap_static_meta *m,
                                       const continuity_capability_probe *p) {
    if (m->req == CAP_REQ_DEFERRED) return "unsupported";
    if (!p || !p->selected_peer_id || !p->selected_peer_id[0]) return "unknown";
    if (!m->implemented) return "unsupported";
    if (!p->selected_peer_os || !p->selected_peer_os[0]) {
        return p->selected_peer_trusted ? "supported" : "unknown";
    }
    if (strcmp(m->id, "CONT-06") == 0 && strstr(p->selected_peer_os, "Darwin") != NULL) {
        return "unsupported";
    }
    return "supported";
}

size_t continuity_capability_registry_evaluate(
    const continuity_capability_probe *probe,
    continuity_capability_entry out_entries[CONTINUITY_REGISTRY_COUNT]) {
    continuity_capability_probe empty;
    memset(&empty, 0, sizeof(empty));
    const continuity_capability_probe *p = probe ? probe : &empty;

    for (size_t i = 0U; i < CONTINUITY_REGISTRY_COUNT; ++i) {
        const cap_static_meta *m = &k_meta[i];
        continuity_capability_entry *e = &out_entries[i];
        memset(e, 0, sizeof(*e));

        e->id = m->id;
        e->slug = m->slug;
        e->contract = m->contract;
        e->implemented = m->implemented;
        e->compiled = is_compiled_for_host(m);
        e->test_qualified = m->test_qualified;
        e->release_qualified = false; /* Requires physical two-host sign-off */
        e->remote_supported = eval_remote_support(m, p);

        if (m->req == CAP_REQ_DEFERRED) {
            e->locally_available = false;
            e->user_authorized = false;
            e->session_active = false;
            e->temporarily_unavailable = false;
            e->unavailable_reason = "deferred-out-of-scope";
            continue;
        }
        if (m->req == CAP_REQ_MOBILE_COMPANION) {
            e->locally_available = false;
            e->user_authorized = false;
            e->session_active = false;
            e->temporarily_unavailable = false;
            e->unavailable_reason = "mobile-companion-required";
            continue;
        }
        if (m->req == CAP_REQ_STREAM_DESIGN || !m->implemented || !e->compiled) {
            e->locally_available = false;
            e->user_authorized = false;
            e->session_active = false;
            e->temporarily_unavailable = false;
            e->unavailable_reason = !m->implemented ? "in-design-roadmap" : "not-compiled-on-platform";
            continue;
        }

        bool local_ok = p->has_crypto_identity;
        const char *reason = local_ok ? "none" : "identity-uninitialized";

        if (local_ok) {
            if (m->req == CAP_REQ_CLIPBOARD && !p->clipboard_ready) {
                local_ok = false;
                reason = "clipboard-backend-unavailable";
            } else if (m->req == CAP_REQ_INPUT && !p->input_ready) {
                local_ok = false;
                reason = "portal-or-deskflow-unavailable";
            } else if (m->req == CAP_REQ_MEDIA && !p->media_ready) {
                local_ok = false;
                reason = "media-session-unavailable";
            } else if (m->req == CAP_REQ_TOUCH_DISPLAY && !p->touch_display_configured) {
                /* Touch surface host works immediately when launched; unconfigured means no bound physical panel yet */
                local_ok = true;
            }
        }
        e->locally_available = local_ok;

        bool auth_ok = true;
        if (m->needs_peer_trust) {
            if (p->selected_peer_id && p->selected_peer_id[0]) {
                auth_ok = p->selected_peer_trusted;
                if (!auth_ok && strcmp(reason, "none") == 0) reason = "selected-peer-not-trusted";
            } else {
                auth_ok = (p->trusted_peer_count > 0U);
                if (!auth_ok && strcmp(reason, "none") == 0) reason = "no-trusted-peers";
            }
        }
        if (strcmp(m->id, "SYN-02") == 0 && !p->ring_armed) {
            /* Outbound ring works if peer trusted; local inbound ring requires arming */
            if (!auth_ok && strcmp(reason, "none") == 0) reason = "ring-not-armed";
        }
        e->user_authorized = auth_ok;

        bool active = false;
        if (strcmp(m->id, "CONT-04") == 0) active = p->input_session_active;
        else if (strcmp(m->id, "CONT-02") == 0) active = p->clipboard_sync_active;
        else if (strcmp(m->id, "SYN-02") == 0) active = p->ring_armed;
        else if (strcmp(m->id, "SYN-04") == 0) active = p->touch_display_configured || p->touch_lease_active;
        else active = local_ok && auth_ok;
        e->session_active = active;

        e->temporarily_unavailable = (!local_ok || !auth_ok);
        e->unavailable_reason = reason;
    }
    return CONTINUITY_REGISTRY_COUNT;
}

int continuity_capability_registry_write_json(
    FILE *out,
    const continuity_capability_probe *probe,
    const continuity_capability_entry entries[CONTINUITY_REGISTRY_COUNT],
    size_t count) {
    if (!out || !entries) return -1;
    const char *plat = (probe && probe->platform_id && probe->platform_id[0])
                           ? probe->platform_id
                           : "unknown";
    const char *sel = (probe && probe->selected_peer_id && probe->selected_peer_id[0])
                          ? probe->selected_peer_id
                          : "";

    size_t n_impl = 0U, n_local = 0U, n_auth = 0U, n_active = 0U;
    for (size_t i = 0U; i < count; ++i) {
        if (entries[i].implemented) ++n_impl;
        if (entries[i].locally_available) ++n_local;
        if (entries[i].locally_available && entries[i].user_authorized) ++n_auth;
        if (entries[i].session_active) ++n_active;
    }

    fputs("{\"schema\":", out);
    json_write_escaped(out, CONTINUITY_REGISTRY_SCHEMA);
    fputs(",\"platform\":", out);
    json_write_escaped(out, plat);
    fputs(",\"selectedPeer\":", out);
    if (sel[0]) json_write_escaped(out, sel);
    else fputs("null", out);
    fprintf(out,
            ",\"summary\":{\"total\":%zu,\"implemented\":%zu,\"locallyAvailable\":%zu,"
            "\"readyAndAuthorized\":%zu,\"sessionActive\":%zu},\"capabilities\":[",
            count, n_impl, n_local, n_auth, n_active);

    for (size_t i = 0U; i < count; ++i) {
        const continuity_capability_entry *e = &entries[i];
        if (i > 0U) fputc(',', out);
        fputs("{\"id\":", out);
        json_write_escaped(out, e->id);
        fputs(",\"slug\":", out);
        json_write_escaped(out, e->slug);
        fputs(",\"contract\":", out);
        json_write_escaped(out, e->contract);
        fprintf(out, ",\"implemented\":%s,\"compiled\":%s,\"locallyAvailable\":%s,",
                e->implemented ? "true" : "false",
                e->compiled ? "true" : "false",
                e->locally_available ? "true" : "false");
        fputs("\"remoteSupported\":", out);
        json_write_escaped(out, e->remote_supported);
        fprintf(out, ",\"userAuthorized\":%s,\"sessionActive\":%s,",
                e->user_authorized ? "true" : "false",
                e->session_active ? "true" : "false");
        fputs("\"testQualified\":", out);
        json_write_escaped(out, e->test_qualified);
        fprintf(out, ",\"releaseQualified\":%s,\"temporarilyUnavailable\":%s,",
                e->release_qualified ? "true" : "false",
                e->temporarily_unavailable ? "true" : "false");
        fputs("\"unavailableReason\":", out);
        json_write_escaped(out, e->unavailable_reason);
        fputc('}', out);
    }
    fputs("]}\n", out);
    return ferror(out) ? -1 : 0;
}

int continuity_capability_registry_write_text(
    FILE *out,
    const continuity_capability_probe *probe,
    const continuity_capability_entry entries[CONTINUITY_REGISTRY_COUNT],
    size_t count) {
    if (!out || !entries) return -1;
    const char *plat = (probe && probe->platform_id && probe->platform_id[0])
                           ? probe->platform_id
                           : "unknown";
    fprintf(out, "Synapse Continuity Dynamic Capability Registry (%s)\n", plat);
    for (size_t i = 0U; i < count; ++i) {
        const continuity_capability_entry *e = &entries[i];
        fprintf(out, "  %-7s %-32s impl=%s local=%s auth=%s active=%s reason=%s\n",
                e->id, e->slug,
                e->implemented ? "yes" : "no",
                e->locally_available ? "yes" : "no",
                e->user_authorized ? "yes" : "no",
                e->session_active ? "yes" : "no",
                e->unavailable_reason);
    }
    return ferror(out) ? -1 : 0;
}
