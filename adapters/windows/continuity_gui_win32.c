// SPDX-License-Identifier: MIT
// Zero-dependency Native Windows 10/11 Tokyo Night Desktop GUI Host for Synapse Continuity
// (synapse-continuity-gui.exe). Wraps synapse-continuity.exe + synapse-continuityd.exe via
// bounded JSON commands with Per-Monitor-V2 HiDPI, bilingual en_US/it_IT UI, smart TCP 52419
// daemon reuse, and deterministic BMP window capture for release verification.

#ifdef _WIN32

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/cross_platform/sc_json.h"
#include "../../src/pairing_grants.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

#define IDI_APP_ICON 101

/* Synapse Tokyo Night Palette (BGR COLORREF) */
#define COL_BG      RGB(0x1a, 0x1b, 0x26)
#define COL_SURFACE RGB(0x13, 0x14, 0x1c)
#define COL_HOVER   RGB(0x24, 0x28, 0x3b)
#define COL_BORDER  RGB(0x41, 0x48, 0x68)
#define COL_ACCENT  RGB(0x7a, 0xa2, 0xf7)
#define COL_TEXT    RGB(0xa9, 0xb1, 0xd6)
#define COL_MUTED   RGB(0x56, 0x5f, 0x89)

enum {
    ID_NAV_SHARE = 101,
    ID_NAV_INPUT,
    ID_NAV_HANDOFF,
    ID_NAV_MEDIA,
    ID_NAV_RING,
    ID_NAV_DEVICES,

    ID_BTN_REFRESH = 201,
    ID_BTN_COPY_MY_KEY,
    ID_BTN_TOGGLE_LANG,
    ID_BTN_SEND_CLIP,
    ID_BTN_SEND_FILE,
    ID_BTN_ACCEPT_CLIP,
    ID_BTN_SAVE_FILE,
    ID_BTN_OPEN_DESKFLOW,
    ID_BTN_SEND_URL,
    ID_BTN_OPEN_HANDOFF,
    ID_BTN_ARM_RING,
    ID_BTN_SEND_RING,
    ID_BTN_PAIR_ADD,
    ID_BTN_SHOW_QR,

    ID_EDIT_PEER_HOST = 301,
    ID_EDIT_PEER_PORT,
    ID_EDIT_URL,
    ID_EDIT_PAIR_ID,
    ID_EDIT_PAIR_PUB,
    ID_EDIT_PAIR_LABEL,
    ID_LIST_ITEMS
};

static wchar_t g_exe_dir[MAX_PATH];
static wchar_t g_cli_path[MAX_PATH];
static wchar_t g_daemon_path[MAX_PATH];
static HANDLE g_daemon_proc = NULL;
static bool g_daemon_owned = false;
static bool g_lang_it = false;

static HBRUSH g_br_bg = NULL;
static HBRUSH g_br_surface = NULL;
static HBRUSH g_br_hover = NULL;
static HFONT g_font_title = NULL;
static HFONT g_font_ui = NULL;
static HFONT g_font_mono = NULL;

static int g_section = 0;
static char g_my_peer_id[64] = "";
static char g_my_pub_hex[128] = "";
static char g_my_fp[96] = "";
static char g_status_msg[256] = "";
static char g_first_trx_id[64] = "";
static char g_first_trx_name[256] = "";
static char g_first_handoff_id[64] = "";

static HWND g_lbl_header = NULL;
static HWND g_lbl_status = NULL;
static HWND g_lbl_identity = NULL;
static HWND g_lbl_host = NULL;
static HWND g_lbl_pair = NULL;
static HWND g_edit_host = NULL;
static HWND g_edit_port = NULL;
static HWND g_edit_url = NULL;
static HWND g_edit_pair_id = NULL;
static HWND g_edit_pair_pub = NULL;
static HWND g_edit_pair_lbl = NULL;
static HWND g_list_items = NULL;
static HWND g_btn_map[32];
static int g_btn_ids[32];
static int g_btn_count = 0;

/* M04: in-process QR rendering of the local pairing link (no extra process, no DLL). */
static char g_invite_uri[CONTINUITY_PAIR_URI_MAX] = "";
static uint8_t g_qr_modules[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE];
static int g_qr_dim = 0;
static HWND g_qr_wnd = NULL;

static const wchar_t *trw(const wchar_t *en, const wchar_t *it) {
    return g_lang_it ? it : en;
}

static const char *trc(const char *en, const char *it) {
    return g_lang_it ? it : en;
}

static void utf8_to_wide(const char *s, wchar_t *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = L'\0';
    if (!s) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
}

static char *run_cli_capture(const wchar_t *args_tail) {
    wchar_t cmdline[2048];
    _snwprintf(cmdline, 2047, L"\"%ls\" %ls", g_cli_path, args_tail);
    cmdline[2047] = L'\0';

    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE rpipe = NULL, wpipe = NULL;
    if (!CreatePipe(&rpipe, &wpipe, &sa, 0)) return NULL;
    SetHandleInformation(rpipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wpipe;
    si.hStdError = wpipe;

    if (!CreateProcessW(g_cli_path, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                        NULL, g_exe_dir, &si, &pi)) {
        CloseHandle(rpipe);
        CloseHandle(wpipe);
        return NULL;
    }
    CloseHandle(wpipe);

    size_t cap = 4096U, len = 0U;
    char *buf = (char *)malloc(cap);
    if (buf) {
        DWORD got = 0;
        char tmp[1024];
        while (ReadFile(rpipe, tmp, sizeof(tmp), &got, NULL) && got > 0) {
            if (len + got + 1U > cap) {
                cap = cap * 2U + got;
                char *nb = (char *)realloc(buf, cap);
                if (!nb) break;
                buf = nb;
            }
            memcpy(buf + len, tmp, got);
            len += got;
        }
        buf[len] = '\0';
    }
    CloseHandle(rpipe);
    WaitForSingleObject(pi.hProcess, 4000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return buf;
}

static bool is_local_daemon_listening(uint16_t port) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        WSACleanup();
        return false;
    }
    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);
    struct sockaddr_in addr;
    ZeroMemory(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = connect(s, (struct sockaddr *)&addr, sizeof(addr));
    bool up = false;
    if (rc == 0) {
        up = true;
    } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(s, &wfds);
        struct timeval tv = {0, 120000};
        if (select(0, NULL, &wfds, NULL, &tv) > 0) {
            int so_err = 0;
            int slen = sizeof(so_err);
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&so_err, &slen) == 0 && so_err == 0) {
                up = true;
            }
        }
    }
    closesocket(s);
    WSACleanup();
    return up;
}

static void start_background_daemon_if_needed(void) {
    if (is_local_daemon_listening(52419U)) {
        g_daemon_owned = false;
        return;
    }
    wchar_t cmdline[1024];
    _snwprintf(cmdline, 1023, L"\"%ls\" --bind 0.0.0.0 --tcp-port 52419 --crypto required",
               g_daemon_path);
    cmdline[1023] = L'\0';
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    if (CreateProcessW(g_daemon_path, cmdline, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                       NULL, g_exe_dir, &si, &pi)) {
        CloseHandle(pi.hThread);
        g_daemon_proc = pi.hProcess;
        g_daemon_owned = true;
    }
}

static HWND find_btn(int id) {
    for (int i = 0; i < g_btn_count; ++i) {
        if (g_btn_ids[i] == id) return g_btn_map[i];
    }
    return NULL;
}

static void update_localized_labels(HWND hwnd) {
    SetWindowTextW(hwnd, trw(
        L"Synapse Continuity — Windows 10/11 Client (SYC4 Encrypted)",
        L"Synapse Continuity — Client Windows 10/11 (SYC4 Cifrato)"));

    static const struct { int id; const wchar_t *en; const wchar_t *it; } btns[] = {
        {ID_NAV_SHARE,       L"1. Clipboard && Files",   L"1. Appunti e File"},
        {ID_NAV_INPUT,       L"2. Keyboard && Pointer",  L"2. Tastiera e Mouse"},
        {ID_NAV_HANDOFF,     L"3. Activity Handoff",     L"3. Passa Link / App"},
        {ID_NAV_MEDIA,       L"4. Media Control",        L"4. Multimedia"},
        {ID_NAV_RING,        L"5. Device Locator",       L"5. Trova Dispositivo"},
        {ID_NAV_DEVICES,     L"6. Devices && Keys",      L"6. Dispositivi e Chiavi"},
        {ID_BTN_REFRESH,     L"Refresh Status",          L"Aggiorna Stato"},
        {ID_BTN_COPY_MY_KEY, L"Copy Pairing Link",       L"Copia link associazione"},
        {ID_BTN_SHOW_QR,     L"Show Pairing QR",         L"Mostra QR associazione"},
        {ID_BTN_TOGGLE_LANG, L"Language: EN -> IT",      L"Lingua: IT -> EN"},
        {ID_BTN_SEND_CLIP,   L"Send Clipboard",          L"Invia Appunti"},
        {ID_BTN_SEND_FILE,   L"Choose && Send File…",    L"Scegli e Invia File…"},
        {ID_BTN_ACCEPT_CLIP, L"Copy Incoming",          L"Copia Ricevuto"},
        {ID_BTN_SAVE_FILE,   L"Save File…",             L"Salva File…"},
        {ID_BTN_SEND_URL,    L"Send Link",              L"Passa Link"},
        {ID_BTN_OPEN_HANDOFF,L"Open Link",              L"Apri Link"},
        {ID_BTN_OPEN_DESKFLOW,L"Launch Deskflow",       L"Apri Deskflow"},
        {ID_BTN_ARM_RING,    L"Arm Locator (1h)",       L"Attiva Squillo (1h)"},
        {ID_BTN_SEND_RING,   L"Ring Peer Device",       L"Fai Suonare PC"},
        {ID_BTN_PAIR_ADD,    L"Trust Peer",             L"Associa"}
    };
    for (size_t i = 0; i < sizeof(btns) / sizeof(btns[0]); ++i) {
        HWND b = find_btn(btns[i].id);
        if (b) SetWindowTextW(b, trw(btns[i].en, btns[i].it));
    }
    if (g_lbl_host) {
        SetWindowTextW(g_lbl_host, trw(
            L"Target Peer IP (e.g. Linux / macOS):",
            L"IP PC Destinazione (es. Linux / macOS):"));
    }
    if (g_lbl_pair) {
        SetWindowTextW(g_lbl_pair, trw(
            L"Pair: paste a synapse://pair link, or ID / Ed25519 key / label:",
            L"Associa: incolla un link synapse://pair, oppure ID / chiave / nome:"));
    }

    static const wchar_t *const titles_en[6] = {
        L"Clipboard & Files — Ed25519 / ChaCha20-Poly1305 / SHA-256 Share",
        L"Keyboard & Pointer — Cross-Platform Input & Deskflow Bridge",
        L"Activity Handoff — Pass Links & Sessions Across Linux, Windows, macOS",
        L"Media Control — Cross-Node Playback Snapshots & Transport",
        L"Device Locator — Opt-In Verified Attention Ring",
        L"Devices & Keys — Ed25519 Identity, SAS Fingerprints & Trust Store"
    };
    static const wchar_t *const titles_it[6] = {
        L"Appunti e File — Condivisione cifrata Ed25519 / SHA-256",
        L"Tastiera e Mouse — Integrazione Input & Deskflow multipiattaforma",
        L"Passa Link / App — Continuità attività tra Linux, Windows e macOS",
        L"Multimedia — Stato riproduzione e controlli tra postazioni",
        L"Trova Dispositivo — Avviso sonoro su richiesta verificata",
        L"Dispositivi e Chiavi — Identità Ed25519, impronte SAS e fiducia"
    };
    if (g_lbl_header) {
        SetWindowTextW(g_lbl_header, g_lang_it ? titles_it[g_section] : titles_en[g_section]);
    }
}

static void refresh_state(void) {
    /* M03: Single aggregated snapshot call instead of 4 sequential CreateProcessW invocations */
    char *snap_raw = run_cli_capture(L"snapshot --format json");
    sc_json *snap = snap_raw ? sc_json_parse(snap_raw, strlen(snap_raw)) : NULL;
    free(snap_raw);

    const sc_json *id_doc = snap ? sc_json_object_get(snap, "identity") : NULL;
    if (id_doc) {
        snprintf(g_my_peer_id, sizeof(g_my_peer_id), "%s", sc_json_obj_str(id_doc, "peerId", ""));
        snprintf(g_my_pub_hex, sizeof(g_my_pub_hex), "%s", sc_json_obj_str(id_doc, "pubkeyHex", ""));
        snprintf(g_my_fp, sizeof(g_my_fp), "%s", sc_json_obj_str(id_doc, "fingerprint", ""));
    }

    char id_line[320];
    snprintf(id_line, sizeof(id_line),
             trc("Node: %s  |  FP: %.20s…  |  SYC4 TCP: 52419",
                 "Nodo: %s  |  Impronta: %.20s…  |  SYC4 TCP: 52419"),
             g_my_peer_id[0] ? g_my_peer_id : trc("initializing", "inizializzazione"),
             g_my_fp[0] ? g_my_fp : "sha256:...");
    wchar_t wid[320];
    utf8_to_wide(id_line, wid, 320);
    if (g_lbl_identity) SetWindowTextW(g_lbl_identity, wid);

    if (!g_list_items) {
        sc_json_free(snap);
        return;
    }
    SendMessageW(g_list_items, LB_RESETCONTENT, 0, 0);
    g_first_trx_id[0] = '\0';
    g_first_trx_name[0] = '\0';
    g_first_handoff_id[0] = '\0';

    int added_rows = 0;
    const sc_json *trx_doc = snap ? sc_json_object_get(snap, "transfers") : NULL;
    const sc_json *trx_arr = trx_doc ? sc_json_object_get(trx_doc, "transfers") : NULL;
    for (size_t i = 0; i < sc_json_array_len(trx_arr); ++i) {
        const sc_json *t = sc_json_array_at(trx_arr, i);
        const char *tid = sc_json_obj_str(t, "id", "");
        const char *fn = sc_json_obj_str(t, "fileName", "");
        const char *peer = sc_json_obj_str(t, "peer", "");
        int64_t bytes = sc_json_obj_int(t, "bytes", 0);
        if (i == 0U) {
            snprintf(g_first_trx_id, sizeof(g_first_trx_id), "%s", tid);
            snprintf(g_first_trx_name, sizeof(g_first_trx_name), "%s",
                     fn[0] ? fn : trc("clipboard.txt", "appunti.txt"));
        }
        char row[320];
        snprintf(row, sizeof(row),
                 trc("[INCOMING] %s (%lld B) from %s [SHA-256 verified]",
                     "[IN ARRIVO] %s (%lld B) da %s [verificato SHA-256]"),
                 fn[0] ? fn : trc("Clipboard payload", "Appunti ricevuti"),
                 (long long)bytes, peer);
        wchar_t wrow[320];
        utf8_to_wide(row, wrow, 320);
        SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)wrow);
        ++added_rows;
    }

    const sc_json *ho_doc = snap ? sc_json_object_get(snap, "handoffs") : NULL;
    const sc_json *ho_arr = ho_doc ? sc_json_object_get(ho_doc, "handoffs") : NULL;
    for (size_t i = 0; i < sc_json_array_len(ho_arr); ++i) {
        const sc_json *h = sc_json_array_at(ho_arr, i);
        const char *hid = sc_json_obj_str(h, "id", "");
        const char *uri = sc_json_obj_str(h, "uri", "");
        const char *peer = sc_json_obj_str(h, "peer", "");
        if (i == 0U) snprintf(g_first_handoff_id, sizeof(g_first_handoff_id), "%s", hid);
        char row[320];
        snprintf(row, sizeof(row),
                 trc("[HANDOFF LINK] %s from %s", "[LINK IN ARRIVO] %s da %s"),
                 uri, peer);
        wchar_t wrow[320];
        utf8_to_wide(row, wrow, 320);
        SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)wrow);
        ++added_rows;
    }

    const sc_json *tr_doc = snap ? sc_json_object_get(snap, "trust") : NULL;
    const sc_json *tr_arr = tr_doc ? sc_json_object_get(tr_doc, "peers") : NULL;
    for (size_t i = 0; i < sc_json_array_len(tr_arr); ++i) {
        const sc_json *p = sc_json_array_at(tr_arr, i);
        char row[320];
        snprintf(row, sizeof(row),
                 trc("[TRUSTED PEER] %s (%s) — status: %s",
                     "[PC ASSOCIATO] %s (%s) — stato: %s"),
                 sc_json_obj_str(p, "label", "Synapse Peer"),
                 sc_json_obj_str(p, "peerId", ""),
                 sc_json_obj_str(p, "status", "trusted"));
        wchar_t wrow[320];
        utf8_to_wide(row, wrow, 320);
        SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)wrow);
        ++added_rows;
    }
    sc_json_free(snap);

    if (added_rows == 0) {
        const wchar_t *empty_msg = trw(
            L"[READY] No pending transfers. Pair a Linux, Windows, or macOS node using its Ed25519 key.",
            L"[PRONTO] Nessun trasferimento in coda. Associa un nodo Linux, Windows o macOS con chiave Ed25519.");
        SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)empty_msg);
    }

    if (!g_status_msg[0]) {
        snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                 trc("SYC4 encrypted Ed25519 / ChaCha20-Poly1305 channel active (TCP port 52419).",
                     "Canale cifrato SYC4 Ed25519 / ChaCha20-Poly1305 attivo (porta TCP 52419)."));
    }
    wchar_t wst[256];
    utf8_to_wide(g_status_msg, wst, 256);
    if (g_lbl_status) SetWindowTextW(g_lbl_status, wst);
}

static void get_target_endpoint(wchar_t *host_w, int hcap, wchar_t *port_w, int pcap) {
    GetWindowTextW(g_edit_host, host_w, hcap);
    GetWindowTextW(g_edit_port, port_w, pcap);
    if (!port_w[0]) wcscpy(port_w, L"52419");
}

static HWND add_btn(HWND parent, const wchar_t *text, int id, int x, int y, int w, int h) {
    HWND b = CreateWindowExW(0, L"BUTTON", text,
                             WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                             x, y, w, h, parent, (HMENU)(intptr_t)id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(b, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    if (g_btn_count < 32) {
        g_btn_map[g_btn_count] = b;
        g_btn_ids[g_btn_count] = id;
        ++g_btn_count;
    }
    return b;
}

static bool save_window_bmp(HWND hwnd, const wchar_t *out_path) {
    RECT rc;
    if (!GetWindowRect(hwnd, &rc)) return false;
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;

    HDC hdc_scr = GetDC(NULL);
    HDC hdc_mem = CreateCompatibleDC(hdc_scr);
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 24;
    bmi.bmiHeader.biCompression = BI_RGB;

    uint32_t stride = ((uint32_t)(w * 3 + 3)) & ~3U;
    uint32_t img_size = stride * (uint32_t)h;
    void *bits = NULL;
    HBITMAP hbm = CreateDIBSection(hdc_scr, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbm || !bits) {
        if (hbm) DeleteObject(hbm);
        DeleteDC(hdc_mem);
        ReleaseDC(NULL, hdc_scr);
        return false;
    }
    HGDIOBJ old = SelectObject(hdc_mem, hbm);
    if (!PrintWindow(hwnd, hdc_mem, PW_RENDERFULLCONTENT)) {
        HDC hdc_wnd = GetWindowDC(hwnd);
        BitBlt(hdc_mem, 0, 0, w, h, hdc_wnd, 0, 0, SRCCOPY);
        ReleaseDC(hwnd, hdc_wnd);
    }
    GdiFlush();

    BITMAPFILEHEADER bfh;
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + img_size;
    bfh.bfReserved1 = 0;
    bfh.bfReserved2 = 0;

    HANDLE hf = CreateFileW(out_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    bool ok = false;
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        ok = WriteFile(hf, &bfh, sizeof(bfh), &wr, NULL) &&
             WriteFile(hf, &bmi.bmiHeader, sizeof(bmi.bmiHeader), &wr, NULL) &&
             WriteFile(hf, bits, img_size, &wr, NULL);
        CloseHandle(hf);
    }

    SelectObject(hdc_mem, old);
    DeleteObject(hbm);
    DeleteDC(hdc_mem);
    ReleaseDC(NULL, hdc_scr);
    return ok;
}

static bool pair_link_safe(const wchar_t *w) {
    size_t n = wcslen(w);
    if (n < 20U || n >= CONTINUITY_PAIR_URI_MAX || wcsncmp(w, L"synapse://pair/v1?", 18) != 0) return false;
    for (size_t i = 0; i < n; ++i) {
        if (w[i] < 0x21 || w[i] > 0x7E || w[i] == L'"') return false;
    }
    return true;
}

static bool load_invite_uri(void) {
    char *res = run_cli_capture(L"trust invite --format json");
    sc_json *doc = res ? sc_json_parse(res, strlen(res)) : NULL;
    const char *uri = doc ? sc_json_obj_str(doc, "uri", "") : "";
    bool ok = strncmp(uri, "synapse://pair/v1?", 18) == 0 && strlen(uri) < sizeof(g_invite_uri);
    if (ok) {
        snprintf(g_invite_uri, sizeof(g_invite_uri), "%s", uri);
        g_qr_dim = continuity_qr_encode_bytes((const uint8_t *)g_invite_uri, strlen(g_invite_uri),
                                              g_qr_modules);
        ok = g_qr_dim > 0;
    }
    sc_json_free(doc);
    free(res);
    return ok;
}

static LRESULT CALLBACK qr_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH white = CreateSolidBrush(RGB(0xff, 0xff, 0xff));
        HBRUSH black = CreateSolidBrush(RGB(0x00, 0x00, 0x00));
        FillRect(hdc, &rc, white);
        if (g_qr_dim > 0) {
            int avail = (rc.right < rc.bottom - 40 ? rc.right : rc.bottom - 40);
            int scale = avail / (g_qr_dim + 8);
            if (scale < 2) scale = 2;
            int origin_x = (rc.right - scale * g_qr_dim) / 2;
            int origin_y = scale * 4;
            for (int y = 0; y < g_qr_dim; ++y) {
                for (int x = 0; x < g_qr_dim; ++x) {
                    if (!g_qr_modules[y * g_qr_dim + x]) continue;
                    RECT m = {origin_x + x * scale, origin_y + y * scale,
                              origin_x + (x + 1) * scale, origin_y + (y + 1) * scale};
                    FillRect(hdc, &m, black);
                }
            }
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(0x1a, 0x1b, 0x26));
            SelectObject(hdc, g_font_ui);
            RECT t = {8, rc.bottom - 36, rc.right - 8, rc.bottom - 6};
            DrawTextW(hdc, trw(L"Scan or paste this link on the other device, then compare the code.",
                               L"Scansiona o incolla il link sull'altro dispositivo e confronta il codice."),
                      -1, &t, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
        }
        DeleteObject(white);
        DeleteObject(black);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_DESTROY) {
        g_qr_wnd = NULL;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void show_qr_window(HWND owner) {
    if (!load_invite_uri()) {
        snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                 trc("Pairing QR unavailable.", "QR di associazione non disponibile."));
        return;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW qc;
        ZeroMemory(&qc, sizeof(qc));
        qc.cbSize = sizeof(qc);
        qc.lpfnWndProc = qr_wnd_proc;
        qc.hInstance = GetModuleHandleW(NULL);
        qc.hCursor = LoadCursor(NULL, IDC_ARROW);
        qc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
        qc.lpszClassName = L"SynapseContinuityQrClass";
        RegisterClassExW(&qc);
        registered = true;
    }
    if (g_qr_wnd) DestroyWindow(g_qr_wnd);
    g_qr_wnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"SynapseContinuityQrClass",
                               trw(L"Synapse Continuity — Pairing QR", L"Synapse Continuity — QR associazione"),
                               WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                               CW_USEDEFAULT, CW_USEDEFAULT, 420, 470, owner, NULL,
                               GetModuleHandleW(NULL), NULL);
    if (g_qr_wnd) {
        ShowWindow(g_qr_wnd, SW_SHOW);
        UpdateWindow(g_qr_wnd);
    }
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

        add_btn(hwnd, L"", ID_NAV_SHARE,   16,  20, 200, 36);
        add_btn(hwnd, L"", ID_NAV_INPUT,   16,  64, 200, 36);
        add_btn(hwnd, L"", ID_NAV_HANDOFF, 16, 108, 200, 36);
        add_btn(hwnd, L"", ID_NAV_MEDIA,   16, 152, 200, 36);
        add_btn(hwnd, L"", ID_NAV_RING,    16, 196, 200, 36);
        add_btn(hwnd, L"", ID_NAV_DEVICES, 16, 240, 200, 36);

        add_btn(hwnd, L"", ID_BTN_REFRESH,     16, 298, 200, 34);
        add_btn(hwnd, L"", ID_BTN_COPY_MY_KEY, 16, 338, 200, 34);
        add_btn(hwnd, L"", ID_BTN_TOGGLE_LANG, 16, 378, 200, 34);
        add_btn(hwnd, L"", ID_BTN_SHOW_QR,     16, 418, 200, 34);

        g_lbl_header = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                       236, 18, 690, 28, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_header, WM_SETFONT, (WPARAM)g_font_title, TRUE);

        g_lbl_identity = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                         236, 50, 690, 22, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_identity, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        g_lbl_host = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                     236, 84, 272, 22, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_host, WM_SETFONT, (WPARAM)g_font_ui, TRUE);

        g_edit_host = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"192.168.5.10",
                                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                      512, 80, 170, 26, hwnd, (HMENU)ID_EDIT_PEER_HOST, NULL, NULL);
        SendMessageW(g_edit_host, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        g_edit_port = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"52419",
                                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                      690, 80, 80, 26, hwnd, (HMENU)ID_EDIT_PEER_PORT, NULL, NULL);
        SendMessageW(g_edit_port, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        add_btn(hwnd, L"", ID_BTN_SEND_CLIP,   236, 118, 160, 34);
        add_btn(hwnd, L"", ID_BTN_SEND_FILE,   406, 118, 180, 34);
        add_btn(hwnd, L"", ID_BTN_ACCEPT_CLIP, 596, 118, 150, 34);
        add_btn(hwnd, L"", ID_BTN_SAVE_FILE,   756, 118, 150, 34);

        g_edit_url = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"https://synapse-linux.github.io/continuity/",
                                     WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                     236, 164, 350, 28, hwnd, (HMENU)ID_EDIT_URL, NULL, NULL);
        SendMessageW(g_edit_url, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        add_btn(hwnd, L"", ID_BTN_SEND_URL,     596, 162, 140, 32);
        add_btn(hwnd, L"", ID_BTN_OPEN_HANDOFF, 746, 162, 160, 32);

        add_btn(hwnd, L"", ID_BTN_OPEN_DESKFLOW, 236, 204, 180, 32);
        add_btn(hwnd, L"", ID_BTN_ARM_RING,      426, 204, 200, 32);
        add_btn(hwnd, L"", ID_BTN_SEND_RING,     636, 204, 270, 32);

        g_lbl_pair = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                     236, 248, 420, 20, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_pair, WM_SETFONT, (WPARAM)g_font_ui, TRUE);

        g_edit_pair_id = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"peer-",
                                         WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                         236, 270, 170, 26, hwnd, (HMENU)ID_EDIT_PAIR_ID, NULL, NULL);
        g_edit_pair_pub = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                          WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                          414, 270, 230, 26, hwnd, (HMENU)ID_EDIT_PAIR_PUB, NULL, NULL);
        g_edit_pair_lbl = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"Synapse Workstation",
                                          WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                          652, 270, 130, 26, hwnd, (HMENU)ID_EDIT_PAIR_LABEL, NULL, NULL);
        SendMessageW(g_edit_pair_id, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        SendMessageW(g_edit_pair_pub, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        SendMessageW(g_edit_pair_lbl, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        add_btn(hwnd, L"", ID_BTN_PAIR_ADD, 790, 268, 116, 30);

        g_list_items = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", NULL,
                                       WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY,
                                       236, 312, 670, 235, hwnd, (HMENU)ID_LIST_ITEMS, NULL, NULL);
        SendMessageW(g_list_items, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        g_lbl_status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                       16, 560, 890, 24, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_status, WM_SETFONT, (WPARAM)g_font_ui, TRUE);

        update_localized_labels(hwnd);
        refresh_state();
        SetTimer(hwnd, 1, 3000, NULL);
        return 0;
    }

    case WM_TIMER:
        refresh_state();
        return 0;

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, COL_TEXT);
        SetBkColor(hdc, msg == WM_CTLCOLORSTATIC ? COL_BG : COL_SURFACE);
        return (LRESULT)(msg == WM_CTLCOLORSTATIC ? g_br_bg : g_br_surface);
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id >= ID_NAV_SHARE && id <= ID_NAV_DEVICES) {
            g_section = id - ID_NAV_SHARE;
            update_localized_labels(hwnd);
            return 0;
        }
        if (id == ID_BTN_TOGGLE_LANG) {
            g_lang_it = !g_lang_it;
            g_status_msg[0] = '\0';
            update_localized_labels(hwnd);
            refresh_state();
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }

        wchar_t host_w[128], port_w[32];
        get_target_endpoint(host_w, 128, port_w, 32);

        if (id == ID_BTN_REFRESH) {
            snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                     trc("State refreshed.", "Stato aggiornato."));
            refresh_state();
        } else if (id == ID_BTN_COPY_MY_KEY) {
            if (!load_invite_uri()) {
                snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                         trc("Pairing link unavailable.", "Link di associazione non disponibile."));
                refresh_state();
                return 0;
            }
            wchar_t wpair[CONTINUITY_PAIR_URI_MAX];
            utf8_to_wide(g_invite_uri, wpair, CONTINUITY_PAIR_URI_MAX);
            if (OpenClipboard(hwnd)) {
                EmptyClipboard();
                size_t cb = (wcslen(wpair) + 1U) * sizeof(wchar_t);
                HGLOBAL hm = GlobalAlloc(GMEM_MOVEABLE, cb);
                if (hm) {
                    void *p = GlobalLock(hm);
                    if (p) {
                        memcpy(p, wpair, cb);
                        GlobalUnlock(hm);
                        SetClipboardData(CF_UNICODETEXT, hm);
                    }
                }
                CloseClipboard();
                snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                         trc("Pairing link copied. Paste it on the other device and compare the code.",
                             "Link copiato. Incollalo sull'altro dispositivo e confronta il codice."));
            }
            refresh_state();
        } else if (id == ID_BTN_SHOW_QR) {
            show_qr_window(hwnd);
        } else if (id == ID_BTN_SEND_CLIP) {
            wchar_t args[512];
            _snwprintf(args, 511, L"clipboard send %ls %ls --crypto --format json", host_w, port_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Clipboard send", "Invio appunti"), res ? res : "error");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_SEND_FILE) {
            wchar_t file_buf[MAX_PATH] = L"";
            OPENFILENAMEW ofn;
            ZeroMemory(&ofn, sizeof(ofn));
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hwnd;
            ofn.lpstrFile = file_buf;
            ofn.nMaxFile = MAX_PATH;
            ofn.lpstrFilter = g_lang_it ? L"Tutti i file (*.*)\0*.*\0" : L"All files (*.*)\0*.*\0";
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameW(&ofn)) {
                wchar_t args[1024];
                _snwprintf(args, 1023, L"file send %ls %ls --file \"%ls\" --crypto --format json",
                           host_w, port_w, file_buf);
                char *res = run_cli_capture(args);
                snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                         trc("Encrypted file transfer", "Invio file cifrato"), res ? res : "error");
                free(res);
                refresh_state();
            }
        } else if (id == ID_BTN_ACCEPT_CLIP && g_first_trx_id[0]) {
            wchar_t tid_w[64], args[256];
            utf8_to_wide(g_first_trx_id, tid_w, 64);
            _snwprintf(args, 255, L"transfer accept %ls --format json", tid_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Accepted to clipboard", "Copiato negli appunti"), res ? res : "");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_SAVE_FILE && g_first_trx_id[0]) {
            wchar_t save_buf[MAX_PATH] = L"";
            utf8_to_wide(g_first_trx_name, save_buf, MAX_PATH);
            OPENFILENAMEW ofn;
            ZeroMemory(&ofn, sizeof(ofn));
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hwnd;
            ofn.lpstrFile = save_buf;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
            if (GetSaveFileNameW(&ofn)) {
                wchar_t tid_w[64], args[1024];
                utf8_to_wide(g_first_trx_id, tid_w, 64);
                _snwprintf(args, 1023, L"transfer save %ls --out \"%ls\" --format json", tid_w, save_buf);
                char *res = run_cli_capture(args);
                snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                         trc("SHA-256 verified & saved", "Verifica SHA-256 e salvataggio"), res ? res : "");
                free(res);
                refresh_state();
            }
        } else if (id == ID_BTN_SEND_URL) {
            wchar_t url_w[1024], args[1400];
            GetWindowTextW(g_edit_url, url_w, 1024);
            _snwprintf(args, 1399, L"handoff send %ls %ls --app org.synapse.browser --uri \"%ls\" --crypto --format json",
                       host_w, port_w, url_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Handoff sent", "Link inviato"), res ? res : "");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_OPEN_HANDOFF && g_first_handoff_id[0]) {
            wchar_t hid_w[64], args[256];
            utf8_to_wide(g_first_handoff_id, hid_w, 64);
            _snwprintf(args, 255, L"handoff accept %ls --open --format json", hid_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Opened handoff link", "Link aperto"), res ? res : "");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_OPEN_DESKFLOW) {
            ShellExecuteW(hwnd, L"open", L"C:\\Program Files\\Deskflow\\deskflow.exe",
                          NULL, NULL, SW_SHOWNORMAL);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                     trc("Requested Deskflow launch for Keyboard & Pointer sharing.",
                         "Richiesto avvio Deskflow per Tastiera e Mouse."));
            refresh_state();
        } else if (id == ID_BTN_ARM_RING) {
            char *res = run_cli_capture(L"ring arm --duration 3600 --require-verified --format json");
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Locator armed for 1h", "Avviso sonoro attivo per 1 ora"), res ? res : "");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_SEND_RING) {
            wchar_t args[512];
            _snwprintf(args, 511, L"ring send %ls %ls --note \"%ls\" --crypto --format json",
                       host_w, port_w, trw(L"Locator ping from Windows", L"Richiesta da Windows"));
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Locator ring sent", "Squillo inviato"), res ? res : "");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_PAIR_ADD) {
            wchar_t pid_w[64], pub_w[128], lbl_w[64], args[1024];
            GetWindowTextW(g_edit_pair_id, pid_w, 64);
            GetWindowTextW(g_edit_pair_pub, pub_w, 128);
            GetWindowTextW(g_edit_pair_lbl, lbl_w, 64);
            const wchar_t *link = NULL;
            static wchar_t link_buf[CONTINUITY_PAIR_URI_MAX];
            if (wcsncmp(pub_w, L"synapse://pair/v1?", 18) == 0) link = pub_w;
            if (wcsncmp(pid_w, L"synapse://pair/v1?", 18) == 0) link = pid_w;
            if (link) {
                /* Edit controls truncate at their buffer size; re-read the full link. */
                GetWindowTextW(link == pub_w ? g_edit_pair_pub : g_edit_pair_id, link_buf,
                               CONTINUITY_PAIR_URI_MAX);
                if (!pair_link_safe(link_buf)) {
                    snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                             trc("Invalid pairing link.", "Link di associazione non valido."));
                    refresh_state();
                    return 0;
                }
                wchar_t largs[CONTINUITY_PAIR_URI_MAX + 64];
                _snwprintf(largs, CONTINUITY_PAIR_URI_MAX + 63, L"trust accept-uri --uri \"%ls\" --format json",
                           link_buf);
                largs[CONTINUITY_PAIR_URI_MAX + 63] = L'\0';
                char *res = run_cli_capture(largs);
                sc_json *doc = res ? sc_json_parse(res, strlen(res)) : NULL;
                const char *sas = doc ? sc_json_obj_str(doc, "sas", "") : "";
                const char *err = doc ? sc_json_obj_str(doc, "error", "") : "no-response";
                if (sas[0]) {
                    snprintf(g_status_msg, sizeof(g_status_msg),
                             trc("Paired %s. Verification code %s must match on both devices.",
                                 "Associato %s. Il codice %s deve coincidere su entrambi i dispositivi."),
                             sc_json_obj_str(doc, "peerId", ""), sas);
                    SetWindowTextW(g_edit_pair_pub, L"");
                } else {
                    snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                             trc("Pairing link rejected", "Link rifiutato"), err[0] ? err : "error");
                }
                sc_json_free(doc);
                free(res);
                refresh_state();
                return 0;
            }
            _snwprintf(args, 1023,
                       L"trust add --peer %ls --pubkey %ls --label \"%ls\" --host %ls --port %ls --format json",
                       pid_w, pub_w, lbl_w, host_w, port_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Ed25519 trust updated", "Associazione Ed25519 aggiornata"), res ? res : "");
            free(res);
            refresh_state();
        }
        return 0;
    }

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, PWSTR lpCmd, int nShow) {
    (void)hPrev;
    (void)lpCmd;

    g_lang_it = ((GetUserDefaultUILanguage() & 0x3ffU) == LANG_ITALIAN);
    const wchar_t *screenshot_path = NULL;

    GetModuleFileNameW(NULL, g_exe_dir, MAX_PATH);
    wchar_t *slash = wcsrchr(g_exe_dir, L'\\');
    if (slash) *slash = L'\0';
    _snwprintf(g_cli_path, MAX_PATH - 1, L"%ls\\synapse-continuity.exe", g_exe_dir);
    _snwprintf(g_daemon_path, MAX_PATH - 1, L"%ls\\synapse-continuityd.exe", g_exe_dir);

    for (int i = 1; i < __argc; ++i) {
        if (!__wargv) break;
        if (wcscmp(__wargv[i], L"--smoke-exit") == 0) {
            char *res = run_cli_capture(L"selftest --format json");
            bool ok = res && strstr(res, "\"cryptoOk\":true") != NULL;
            free(res);
            return ok ? 0 : 1;
        } else if (wcscmp(__wargv[i], L"--lang") == 0 && i + 1 < __argc) {
            ++i;
            g_lang_it = (wcscmp(__wargv[i], L"it") == 0 || wcscmp(__wargv[i], L"it_IT") == 0);
        } else if (wcscmp(__wargv[i], L"--section") == 0 && i + 1 < __argc) {
            int sec = _wtoi(__wargv[++i]);
            if (sec >= 0 && sec <= 5) g_section = sec;
        } else if (wcscmp(__wargv[i], L"--screenshot-bmp") == 0 && i + 1 < __argc) {
            screenshot_path = __wargv[++i];
        }
    }

    start_background_daemon_if_needed();

    g_br_bg = CreateSolidBrush(COL_BG);
    g_br_surface = CreateSolidBrush(COL_SURFACE);
    g_br_hover = CreateSolidBrush(COL_HOVER);
    g_font_title = CreateFontW(-19, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_font_ui = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_font_mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              FIXED_PITCH | FF_MODERN, L"Cascadia Mono");

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = g_br_bg;
    wc.lpszClassName = L"SynapseContinuityWin32Class";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Synapse Continuity",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        80, 60, 950, 640,
        NULL, NULL, hInst, NULL);
    ShowWindow(hwnd, screenshot_path ? SW_SHOW : nShow);
    UpdateWindow(hwnd);

    if (screenshot_path) {
        MSG msg;
        DWORD t0 = GetTickCount();
        while (GetTickCount() - t0 < 450U) {
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(25);
        }
        RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
        bool snap_ok = save_window_bmp(hwnd, screenshot_path);
        DestroyWindow(hwnd);
        if (g_daemon_owned && g_daemon_proc) {
            TerminateProcess(g_daemon_proc, 0);
            CloseHandle(g_daemon_proc);
        }
        return snap_ok ? 0 : 2;
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_daemon_owned && g_daemon_proc) {
        TerminateProcess(g_daemon_proc, 0);
        CloseHandle(g_daemon_proc);
    }
    DeleteObject(g_font_title);
    DeleteObject(g_font_ui);
    DeleteObject(g_font_mono);
    DeleteObject(g_br_bg);
    DeleteObject(g_br_surface);
    DeleteObject(g_br_hover);
    return 0;
}

#endif /* _WIN32 */
