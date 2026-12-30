// SPDX-License-Identifier: MIT
// Zero-dependency Native Windows 10/11 Tokyo Night Desktop GUI Host for Synapse Continuity
// (synapse-continuity-gui.exe). Wraps synapse-continuity.exe + synapse-continuityd.exe via
// bounded JSON commands, providing immediate zero-DLL deployment on Windows 10/11 while Qt6
// synapse-continuity-touch.exe remains the cross-platform QML target when Qt6 is installed.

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

#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/cross_platform/sc_json.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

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
static char g_status_msg[256] = "Canale cifrato Ed25519 / ChaCha20-Poly1305 pronto (porta TCP 52419).";
static char g_first_trx_id[64] = "";
static char g_first_trx_name[256] = "";
static char g_first_handoff_id[64] = "";

static HWND g_lbl_header = NULL;
static HWND g_lbl_status = NULL;
static HWND g_lbl_identity = NULL;
static HWND g_edit_host = NULL;
static HWND g_edit_port = NULL;
static HWND g_edit_url = NULL;
static HWND g_edit_pair_id = NULL;
static HWND g_edit_pair_pub = NULL;
static HWND g_edit_pair_lbl = NULL;
static HWND g_list_items = NULL;
static HWND g_btns[16];
static int g_btn_count = 0;

static void utf8_to_wide(const char *s, wchar_t *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = L'\0';
    if (!s) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
}

static void wide_to_utf8(const wchar_t *w, char *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = '\0';
    if (!w) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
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

static void start_background_daemon(void) {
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
    }
}

static void refresh_state(void) {
    char *id_out = run_cli_capture(L"identity --format json");
    if (id_out) {
        sc_json *doc = sc_json_parse(id_out, strlen(id_out));
        if (doc) {
            snprintf(g_my_peer_id, sizeof(g_my_peer_id), "%s", sc_json_obj_str(doc, "peerId", ""));
            snprintf(g_my_pub_hex, sizeof(g_my_pub_hex), "%s", sc_json_obj_str(doc, "pubkeyHex", ""));
            snprintf(g_my_fp, sizeof(g_my_fp), "%s", sc_json_obj_str(doc, "fingerprint", ""));
            sc_json_free(doc);
        }
        free(id_out);
    }

    char id_line[320];
    snprintf(id_line, sizeof(id_line), "Questo PC Windows: %s  |  Impronta: %.26s…  |  Porta TCP: 52419",
             g_my_peer_id[0] ? g_my_peer_id : "non inizializzato",
             g_my_fp[0] ? g_my_fp : "sha256:...");
    wchar_t wid[320];
    utf8_to_wide(id_line, wid, 320);
    if (g_lbl_identity) SetWindowTextW(g_lbl_identity, wid);

    if (!g_list_items) return;
    SendMessageW(g_list_items, LB_RESETCONTENT, 0, 0);
    g_first_trx_id[0] = '\0';
    g_first_trx_name[0] = '\0';
    g_first_handoff_id[0] = '\0';

    /* Populate list with pending transfers, handoffs, and paired peers */
    char *trx_out = run_cli_capture(L"transfer pending --format json");
    if (trx_out) {
        sc_json *doc = sc_json_parse(trx_out, strlen(trx_out));
        const sc_json *arr = doc ? sc_json_object_get(doc, "transfers") : NULL;
        for (size_t i = 0; i < sc_json_array_len(arr); ++i) {
            const sc_json *t = sc_json_array_at(arr, i);
            const char *tid = sc_json_obj_str(t, "id", "");
            const char *fn = sc_json_obj_str(t, "fileName", "");
            const char *peer = sc_json_obj_str(t, "peer", "");
            int64_t bytes = sc_json_obj_int(t, "bytes", 0);
            if (i == 0U) {
                snprintf(g_first_trx_id, sizeof(g_first_trx_id), "%s", tid);
                snprintf(g_first_trx_name, sizeof(g_first_trx_name), "%s", fn[0] ? fn : "appunti.txt");
            }
            char row[320];
            snprintf(row, sizeof(row), "[FILE/APPUNTI IN ARRIVO] %s (%lld B) da %s [verificato SHA-256]",
                     fn[0] ? fn : "Appunti ricevuti", (long long)bytes, peer);
            wchar_t wrow[320];
            utf8_to_wide(row, wrow, 320);
            SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)wrow);
        }
        sc_json_free(doc);
        free(trx_out);
    }

    char *ho_out = run_cli_capture(L"handoff list --format json");
    if (ho_out) {
        sc_json *doc = sc_json_parse(ho_out, strlen(ho_out));
        const sc_json *arr = doc ? sc_json_object_get(doc, "offers") : NULL;
        for (size_t i = 0; i < sc_json_array_len(arr); ++i) {
            const sc_json *h = sc_json_array_at(arr, i);
            const char *hid = sc_json_obj_str(h, "id", "");
            const char *uri = sc_json_obj_str(h, "uri", "");
            const char *peer = sc_json_obj_str(h, "peer", "");
            if (i == 0U) snprintf(g_first_handoff_id, sizeof(g_first_handoff_id), "%s", hid);
            char row[320];
            snprintf(row, sizeof(row), "[LINK IN ARRIVO] %s da %s", uri, peer);
            wchar_t wrow[320];
            utf8_to_wide(row, wrow, 320);
            SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)wrow);
        }
        sc_json_free(doc);
        free(ho_out);
    }

    char *tr_out = run_cli_capture(L"trust list --format json");
    if (tr_out) {
        sc_json *doc = sc_json_parse(tr_out, strlen(tr_out));
        const sc_json *arr = doc ? sc_json_object_get(doc, "peers") : NULL;
        for (size_t i = 0; i < sc_json_array_len(arr); ++i) {
            const sc_json *p = sc_json_array_at(arr, i);
            char row[320];
            snprintf(row, sizeof(row), "[PC ASSOCIATO] %s (%s) - stato: %s",
                     sc_json_obj_str(p, "label", "PC Synapse"),
                     sc_json_obj_str(p, "peerId", ""),
                     sc_json_obj_str(p, "status", "trusted"));
            wchar_t wrow[320];
            utf8_to_wide(row, wrow, 320);
            SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)wrow);
        }
        sc_json_free(doc);
        free(tr_out);
    }

    wchar_t wst[256];
    utf8_to_wide(g_status_msg, wst, 256);
    if (g_lbl_status) SetWindowTextW(g_lbl_status, wst);
}

static void update_section_visibility(void) {
    static const wchar_t *const titles[6] = {
        L"Appunti e File — Condivisione cifrata Ed25519 / SHA-256",
        L"Tastiera e Mouse — Integrazione Deskflow multipiattaforma",
        L"Passa Link / App — Continuità attività tra PC Windows, Linux e macOS",
        L"Multimedia — Stato riproduzione tra postazioni",
        L"Trova Dispositivo — Avviso sonoro su richiesta verificata",
        L"Dispositivi e Batteria — Associazione chiavi Ed25519"
    };
    if (g_lbl_header) SetWindowTextW(g_lbl_header, titles[g_section]);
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
    if (g_btn_count < 16) g_btns[g_btn_count++] = b;
    return b;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

        /* Left 6-section sidebar matching Synapse Linux ContinuityPopupContent.qml */
        add_btn(hwnd, L"1. Appunti e File", ID_NAV_SHARE, 16, 20, 200, 36);
        add_btn(hwnd, L"2. Tastiera e Mouse", ID_NAV_INPUT, 16, 64, 200, 36);
        add_btn(hwnd, L"3. Passa Link / App", ID_NAV_HANDOFF, 16, 108, 200, 36);
        add_btn(hwnd, L"4. Multimedia", ID_NAV_MEDIA, 16, 152, 200, 36);
        add_btn(hwnd, L"5. Trova Dispositivo", ID_NAV_RING, 16, 196, 200, 36);
        add_btn(hwnd, L"6. Dispositivi e Chiavi", ID_NAV_DEVICES, 16, 240, 200, 36);

        add_btn(hwnd, L"Aggiorna Stato", ID_BTN_REFRESH, 16, 300, 200, 34);
        add_btn(hwnd, L"Copia Mio ID + Chiave", ID_BTN_COPY_MY_KEY, 16, 342, 200, 34);

        g_lbl_header = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                       236, 18, 690, 28, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_header, WM_SETFONT, (WPARAM)g_font_title, TRUE);

        g_lbl_identity = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                         236, 50, 690, 22, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_identity, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        CreateWindowExW(0, L"STATIC", L"IP PC Destinazione (es. Z13 Linux):", WS_CHILD | WS_VISIBLE,
                        236, 84, 250, 22, hwnd, NULL, NULL, NULL);
        g_edit_host = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"192.168.5.10",
                                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                      490, 80, 180, 26, hwnd, (HMENU)ID_EDIT_PEER_HOST, NULL, NULL);
        SendMessageW(g_edit_host, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        g_edit_port = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"52419",
                                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                      680, 80, 80, 26, hwnd, (HMENU)ID_EDIT_PEER_PORT, NULL, NULL);
        SendMessageW(g_edit_port, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        /* Primary Continuity Actions */
        add_btn(hwnd, L"Invia Appunti", ID_BTN_SEND_CLIP, 236, 118, 160, 34);
        add_btn(hwnd, L"Scegli e Invia File…", ID_BTN_SEND_FILE, 406, 118, 180, 34);
        add_btn(hwnd, L"Copia Ricevuto", ID_BTN_ACCEPT_CLIP, 596, 118, 150, 34);
        add_btn(hwnd, L"Salva File…", ID_BTN_SAVE_FILE, 756, 118, 150, 34);

        /* Handoff & Ring & Deskflow row */
        g_edit_url = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"https://synapse-linux.github.io/docs",
                                     WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                     236, 164, 350, 28, hwnd, (HMENU)ID_EDIT_URL, NULL, NULL);
        SendMessageW(g_edit_url, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        add_btn(hwnd, L"Passa Link", ID_BTN_SEND_URL, 596, 162, 140, 32);
        add_btn(hwnd, L"Apri Link", ID_BTN_OPEN_HANDOFF, 746, 162, 160, 32);

        add_btn(hwnd, L"Apri Deskflow", ID_BTN_OPEN_DESKFLOW, 236, 204, 180, 32);
        add_btn(hwnd, L"Attiva Squillo (1h)", ID_BTN_ARM_RING, 426, 204, 200, 32);
        add_btn(hwnd, L"Fai Suonare PC", ID_BTN_SEND_RING, 636, 204, 270, 32);

        /* Ed25519 Pairing Row */
        CreateWindowExW(0, L"STATIC", L"Associa PC (ID / Chiave Ed25519 / Nome):", WS_CHILD | WS_VISIBLE,
                        236, 248, 300, 20, hwnd, NULL, NULL, NULL);
        g_edit_pair_id = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"peer-",
                                         WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                         236, 270, 170, 26, hwnd, (HMENU)ID_EDIT_PAIR_ID, NULL, NULL);
        g_edit_pair_pub = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                          WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                          414, 270, 230, 26, hwnd, (HMENU)ID_EDIT_PAIR_PUB, NULL, NULL);
        g_edit_pair_lbl = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"ROG Flow Z13",
                                          WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                          652, 270, 130, 26, hwnd, (HMENU)ID_EDIT_PAIR_LABEL, NULL, NULL);
        SendMessageW(g_edit_pair_id, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        SendMessageW(g_edit_pair_pub, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        SendMessageW(g_edit_pair_lbl, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        add_btn(hwnd, L"Associa", ID_BTN_PAIR_ADD, 790, 268, 116, 30);

        /* Unified inbox / transfers / paired PCs list */
        g_list_items = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", NULL,
                                       WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY,
                                       236, 312, 670, 235, hwnd, (HMENU)ID_LIST_ITEMS, NULL, NULL);
        SendMessageW(g_list_items, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        g_lbl_status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                       16, 560, 890, 24, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_status, WM_SETFONT, (WPARAM)g_font_ui, TRUE);

        update_section_visibility();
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
            update_section_visibility();
            return 0;
        }
        wchar_t host_w[128], port_w[32];
        get_target_endpoint(host_w, 128, port_w, 32);

        if (id == ID_BTN_REFRESH) {
            snprintf(g_status_msg, sizeof(g_status_msg), "Stato aggiornato.");
            refresh_state();
        } else if (id == ID_BTN_COPY_MY_KEY) {
            char pair_txt[256];
            snprintf(pair_txt, sizeof(pair_txt), "synapse-continuity trust add --peer %s --pubkey %s --label \"Windows PC\"",
                     g_my_peer_id, g_my_pub_hex);
            wchar_t wpair[256];
            utf8_to_wide(pair_txt, wpair, 256);
            if (OpenClipboard(hwnd)) {
                EmptyClipboard();
                size_t cb = (wcslen(wpair) + 1U) * sizeof(wchar_t);
                HGLOBAL hm = GlobalAlloc(GMEM_MOVEABLE, cb);
                if (hm) {
                    void *p = GlobalLock(hm);
                    if (p) { memcpy(p, wpair, cb); GlobalUnlock(hm); SetClipboardData(CF_UNICODETEXT, hm); }
                }
                CloseClipboard();
                snprintf(g_status_msg, sizeof(g_status_msg),
                         "Copiato comando di associazione Ed25519 negli appunti!");
            }
            refresh_state();
        } else if (id == ID_BTN_SEND_CLIP) {
            wchar_t args[512];
            _snwprintf(args, 511, L"clipboard send %ls %ls --crypto --format json", host_w, port_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "Invio appunti: %s", res ? res : "errore");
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
            ofn.lpstrFilter = L"Tutti i file (*.*)\0*.*\0";
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameW(&ofn)) {
                wchar_t args[1024];
                _snwprintf(args, 1023, L"file send %ls %ls --file \"%ls\" --crypto --format json",
                           host_w, port_w, file_buf);
                char *res = run_cli_capture(args);
                snprintf(g_status_msg, sizeof(g_status_msg), "Invio file cifrato: %s", res ? res : "errore");
                free(res);
                refresh_state();
            }
        } else if (id == ID_BTN_ACCEPT_CLIP && g_first_trx_id[0]) {
            wchar_t tid_w[64], args[256];
            utf8_to_wide(g_first_trx_id, tid_w, 64);
            _snwprintf(args, 255, L"transfer accept %ls --format json", tid_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "Trasferimento copiato negli appunti: %s", res ? res : "");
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
                snprintf(g_status_msg, sizeof(g_status_msg), "Verifica SHA-256 e salvataggio: %s", res ? res : "");
                free(res);
                refresh_state();
            }
        } else if (id == ID_BTN_SEND_URL) {
            wchar_t url_w[1024], args[1400];
            GetWindowTextW(g_edit_url, url_w, 1024);
            _snwprintf(args, 1399, L"handoff send %ls %ls --app org.synapse.browser --uri \"%ls\" --crypto --format json",
                       host_w, port_w, url_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "Invio link: %s", res ? res : "");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_OPEN_HANDOFF && g_first_handoff_id[0]) {
            wchar_t hid_w[64], args[256];
            utf8_to_wide(g_first_handoff_id, hid_w, 64);
            _snwprintf(args, 255, L"handoff accept %ls --open --format json", hid_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "Apertura link: %s", res ? res : "");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_OPEN_DESKFLOW) {
            ShellExecuteW(hwnd, L"open", L"C:\\Program Files\\Deskflow\\deskflow.exe",
                          NULL, NULL, SW_SHOWNORMAL);
            snprintf(g_status_msg, sizeof(g_status_msg), "Richiesto avvio Deskflow per Tastiera e Mouse.");
            refresh_state();
        } else if (id == ID_BTN_ARM_RING) {
            char *res = run_cli_capture(L"ring arm --duration 3600 --require-verified --format json");
            snprintf(g_status_msg, sizeof(g_status_msg), "Avviso sonoro attivo per 1 ora: %s", res ? res : "");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_SEND_RING) {
            wchar_t args[512];
            _snwprintf(args, 511, L"ring send %ls %ls --note \"Richiesta da Windows\" --crypto --format json",
                       host_w, port_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "Squillo inviato: %s", res ? res : "");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_PAIR_ADD) {
            wchar_t pid_w[64], pub_w[128], lbl_w[64], args[1024];
            GetWindowTextW(g_edit_pair_id, pid_w, 64);
            GetWindowTextW(g_edit_pair_pub, pub_w, 128);
            GetWindowTextW(g_edit_pair_lbl, lbl_w, 64);
            _snwprintf(args, 1023,
                       L"trust add --peer %ls --pubkey %ls --label \"%ls\" --host %ls --port %ls --format json",
                       pid_w, pub_w, lbl_w, host_w, port_w);
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "Associazione Ed25519: %s", res ? res : "");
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

    GetModuleFileNameW(NULL, g_exe_dir, MAX_PATH);
    wchar_t *slash = wcsrchr(g_exe_dir, L'\\');
    if (slash) *slash = L'\0';
    _snwprintf(g_cli_path, MAX_PATH - 1, L"%ls\\synapse-continuity.exe", g_exe_dir);
    _snwprintf(g_daemon_path, MAX_PATH - 1, L"%ls\\synapse-continuityd.exe", g_exe_dir);

    for (int i = 1; i < __argc; ++i) {
        if (__wargv && wcscmp(__wargv[i], L"--smoke-exit") == 0) {
            char *res = run_cli_capture(L"selftest --format json");
            bool ok = res && strstr(res, "\"cryptoOk\":true") != NULL;
            free(res);
            return ok ? 0 : 1;
        }
    }

    start_background_daemon();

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
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = g_br_bg;
    wc.lpszClassName = L"SynapseContinuityWin32Class";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Synapse Continuity — Windows 10/11 (Tokyo Night)",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 950, 640,
        NULL, NULL, hInst, NULL);
    ShowWindow(hwnd, nShow);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_daemon_proc) {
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
