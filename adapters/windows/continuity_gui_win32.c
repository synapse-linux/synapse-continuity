// SPDX-License-Identifier: MIT
// Zero-dependency Native Windows 10/11 Fluent Design Host for Synapse Continuity
// (synapse-continuity-gui.exe). Reads Windows Light/Dark theme and DWM accent color,
// applies DWM rounded corners / caption color / Mica backdrop when available, uses
// dynamic uxtheme & Per-Monitor-V2 DPI scaling, NavigationView section switching,
// owner-drawn Fluent buttons and badge list rows, bilingual en_US/it_IT UI, and
// deterministic BMP capture for release verification.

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
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef DWMSBT_MAINWINDOW
#define DWMSBT_MAINWINDOW 2
#endif
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

#define IDI_APP_ICON 101
#define WM_TRAYICON (WM_APP + 42)
#ifndef NIN_BALLOONUSERCLICK
#define NIN_BALLOONUSERCLICK (WM_USER + 5)
#endif

typedef UINT (WINAPI *GetDpiForWindowFn)(HWND);
typedef HRESULT (WINAPI *SetWindowThemeFn)(HWND, LPCWSTR, LPCWSTR);

typedef struct {
    COLORREF bg;            /* Main canvas behind cards */
    COLORREF nav_bg;        /* Left NavigationView rail */
    COLORREF nav_sel;       /* Selected nav pill */
    COLORREF nav_hover;     /* Hovered nav pill */
    COLORREF card_bg;       /* Rounded card surface */
    COLORREF card_border;   /* Card hairline border */
    COLORREF input_bg;      /* Edit / listbox surface */
    COLORREF input_border;  /* Input hairline border */
    COLORREF btn_bg;        /* Secondary button */
    COLORREF btn_hover;     /* Secondary hover */
    COLORREF btn_border;    /* Secondary border */
    COLORREF accent;        /* Windows accent color */
    COLORREF accent_hover;  /* Accent hover */
    COLORREF accent_text;   /* Text on accent fill */
    COLORREF text;          /* Primary text */
    COLORREF text_muted;    /* Secondary text */
    COLORREF ok_bg;
    COLORREF ok_fg;
    COLORREF info_bg;
    COLORREF info_fg;
    COLORREF warn_bg;
    COLORREF warn_fg;
} FluentTheme;

enum {
    BTN_NAV = 0,
    BTN_PRIMARY = 1,
    BTN_SECONDARY = 2
};

enum {
    THEME_SYSTEM = 0,
    THEME_LIGHT = 1,
    THEME_DARK = 2
};

enum {
    ID_NAV_SHARE = 101,
    ID_NAV_CLIPHIST,
    ID_NAV_INPUT,
    ID_NAV_HANDOFF,
    ID_NAV_MEDIA,
    ID_NAV_RING,
    ID_NAV_DEVICES,

    ID_BTN_REFRESH = 201,
    ID_BTN_COPY_MY_KEY,
    ID_BTN_TOGGLE_LANG,
    ID_BTN_TOGGLE_THEME,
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
    ID_BTN_CH_RESTORE,
    ID_BTN_CH_PIN,
    ID_BTN_CH_DELETE,
    ID_BTN_CH_CLEAR,
    ID_BTN_MEDIA_PREV,
    ID_BTN_MEDIA_PLAY,
    ID_BTN_MEDIA_NEXT,
    ID_BTN_MEDIA_SEND,
    ID_BTN_REG_SHELL,
    ID_BTN_WIN_NET,
    ID_BTN_WIN_CLIP,
    ID_BTN_WIN_NOTIF,

    ID_EDIT_PEER_HOST = 301,
    ID_EDIT_PEER_PORT,
    ID_EDIT_URL,
    ID_EDIT_PAIR_ID,
    ID_EDIT_PAIR_PUB,
    ID_EDIT_PAIR_LABEL,
    ID_LIST_ITEMS,

    ID_TRAY_OPEN = 901,
    ID_TRAY_CLIPHIST,
    ID_TRAY_SHARE,
    ID_TRAY_QR,
    ID_TRAY_EXIT
};

#define MAX_BTNS 48
#define MAX_CARDS 10
#define MAX_FRAMES 8

typedef struct {
    HWND hwnd;
    int id;
    int style;
    bool hovered;
} BtnEntry;

typedef struct {
    RECT rc;
    wchar_t title[96];
    wchar_t subtitle[220];
} CardBox;

static wchar_t g_exe_dir[MAX_PATH];
static wchar_t g_cli_path[MAX_PATH];
static wchar_t g_daemon_path[MAX_PATH];
static HANDLE g_daemon_proc = NULL;
static bool g_daemon_owned = false;
static bool g_lang_it = false;
static int g_theme_pref = THEME_SYSTEM;
static bool g_is_dark = false;
static FluentTheme g_t;
static UINT g_dpi = 96;
static int g_section = 0;

static GetDpiForWindowFn g_get_dpi_fn = NULL;
static SetWindowThemeFn g_set_theme_fn = NULL;

static HBRUSH g_br_bg = NULL;
static HBRUSH g_br_card = NULL;
static HBRUSH g_br_input = NULL;
static HFONT g_font_brand = NULL;
static HFONT g_font_title = NULL;
static HFONT g_font_card = NULL;
static HFONT g_font_ui = NULL;
static HFONT g_font_ui_bold = NULL;
static HFONT g_font_cap = NULL;
static HFONT g_font_mono = NULL;

static char g_my_peer_id[64] = "";
static char g_my_pub_hex[128] = "";
static char g_my_fp[96] = "";
static char g_status_msg[256] = "";
static char g_first_trx_id[64] = "";
static char g_first_trx_name[256] = "";
static char g_first_handoff_id[64] = "";

static HWND g_lbl_brand = NULL;
static HWND g_lbl_brand_sub = NULL;
static HWND g_lbl_header = NULL;
static HWND g_lbl_subtitle = NULL;
static HWND g_lbl_identity = NULL;
static HWND g_lbl_host = NULL;
static HWND g_lbl_pair = NULL;
static HWND g_lbl_status = NULL;
static HWND g_edit_host = NULL;
static HWND g_edit_port = NULL;
static HWND g_edit_url = NULL;
static HWND g_edit_pair_id = NULL;
static HWND g_edit_pair_pub = NULL;
static HWND g_edit_pair_lbl = NULL;
static HWND g_list_items = NULL;

static BtnEntry g_btns[MAX_BTNS];
static int g_btn_count = 0;
static WNDPROC g_orig_btn_proc = NULL;

static CardBox g_cards[MAX_CARDS];
static int g_card_count = 0;
static RECT g_edit_frames[MAX_FRAMES];
static int g_frame_count = 0;

/* M04: in-process QR rendering */
static char g_invite_uri[CONTINUITY_PAIR_URI_MAX] = "";
static uint8_t g_qr_modules[CONTINUITY_QR_MAX_SIZE * CONTINUITY_QR_MAX_SIZE];
static int g_qr_dim = 0;
static HWND g_qr_wnd = NULL;

/* M09-WIN-01..03: System Tray, notifications, Explorer share & synapse:// deep links */
static NOTIFYICONDATAW g_nid;
static bool g_tray_active = false;
static bool g_headless_mode = false;
static bool g_force_quit = false;
static bool g_tray_close_notified = false;
static int g_last_notify_section = 0;
static char g_last_notified_trx[64] = "";
static char g_last_notified_hoff[64] = "";
static wchar_t g_pending_share_file[MAX_PATH] = L"";
static wchar_t g_pending_pair_uri[CONTINUITY_PAIR_URI_MAX] = L"";

static int S(int px) {
    return MulDiv(px, (int)g_dpi, 96);
}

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

static COLORREF adjust_color(COLORREF c, int delta) {
    int r = (int)GetRValue(c) + delta;
    int g = (int)GetGValue(c) + delta;
    int b = (int)GetBValue(c) + delta;
    if (r < 0) r = 0; if (r > 255) r = 255;
    if (g < 0) g = 0; if (g > 255) g = 255;
    if (b < 0) b = 0; if (b > 255) b = 255;
    return RGB(r, g, b);
}

static bool read_windows_prefers_dark(void) {
    DWORD val = 1, sz = sizeof(val);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &val, &sz) == ERROR_SUCCESS) {
        return val == 0;
    }
    return false; /* Clean Windows 11 Light default when key absent (e.g. Wine) */
}

static COLORREF read_windows_accent(bool dark) {
    DWORD abgr = 0, sz = sizeof(abgr);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\DWM",
                     L"AccentColor", RRF_RT_REG_DWORD, NULL, &abgr, &sz) == ERROR_SUCCESS) {
        BYTE r = (BYTE)(abgr & 0xFF);
        BYTE g = (BYTE)((abgr >> 8) & 0xFF);
        BYTE b = (BYTE)((abgr >> 16) & 0xFF);
        if ((int)r + (int)g + (int)b > 60) {
            return RGB(r, g, b);
        }
    }
    return dark ? RGB(0x60, 0xCD, 0xFF) : RGB(0x00, 0x67, 0xC0);
}

static void init_theme(HWND hwnd) {
    if (g_theme_pref == THEME_LIGHT) g_is_dark = false;
    else if (g_theme_pref == THEME_DARK) g_is_dark = true;
    else g_is_dark = read_windows_prefers_dark();

    COLORREF acc = read_windows_accent(g_is_dark);
    int lum = ((int)GetRValue(acc) * 299 + (int)GetGValue(acc) * 587 + (int)GetBValue(acc) * 114) / 1000;

    if (g_is_dark) {
        g_t.bg           = RGB(0x20, 0x20, 0x20);
        g_t.nav_bg       = RGB(0x1C, 0x1C, 0x1C);
        g_t.nav_sel      = RGB(0x2D, 0x2D, 0x2D);
        g_t.nav_hover    = RGB(0x29, 0x29, 0x29);
        g_t.card_bg      = RGB(0x2B, 0x2B, 0x2B);
        g_t.card_border  = RGB(0x3A, 0x3A, 0x3A);
        g_t.input_bg     = RGB(0x24, 0x24, 0x24);
        g_t.input_border = RGB(0x45, 0x45, 0x45);
        g_t.btn_bg       = RGB(0x37, 0x37, 0x37);
        g_t.btn_hover    = RGB(0x40, 0x40, 0x40);
        g_t.btn_border   = RGB(0x4B, 0x4B, 0x4B);
        g_t.accent       = acc;
        g_t.accent_hover = adjust_color(acc, 14);
        g_t.accent_text  = lum > 150 ? RGB(0x10, 0x10, 0x10) : RGB(0xFF, 0xFF, 0xFF);
        g_t.text         = RGB(0xF3, 0xF3, 0xF3);
        g_t.text_muted   = RGB(0xB4, 0xB4, 0xB4);
        g_t.ok_bg        = RGB(0x1B, 0x3A, 0x26);
        g_t.ok_fg        = RGB(0x6C, 0xCB, 0x5F);
        g_t.info_bg      = RGB(0x1A, 0x33, 0x47);
        g_t.info_fg      = RGB(0x60, 0xCD, 0xFF);
        g_t.warn_bg      = RGB(0x43, 0x32, 0x18);
        g_t.warn_fg      = RGB(0xFC, 0xE1, 0x00);
    } else {
        g_t.bg           = RGB(0xF3, 0xF3, 0xF3);
        g_t.nav_bg       = RGB(0xEC, 0xEC, 0xEC);
        g_t.nav_sel      = RGB(0xE2, 0xE2, 0xE2);
        g_t.nav_hover    = RGB(0xE6, 0xE6, 0xE6);
        g_t.card_bg      = RGB(0xFF, 0xFF, 0xFF);
        g_t.card_border  = RGB(0xE2, 0xE2, 0xE2);
        g_t.input_bg     = RGB(0xFB, 0xFB, 0xFB);
        g_t.input_border = RGB(0xCC, 0xCC, 0xCC);
        g_t.btn_bg       = RGB(0xFB, 0xFB, 0xFB);
        g_t.btn_hover    = RGB(0xF0, 0xF0, 0xF0);
        g_t.btn_border   = RGB(0xD2, 0xD2, 0xD2);
        g_t.accent       = acc;
        g_t.accent_hover = adjust_color(acc, -14);
        g_t.accent_text  = lum > 165 ? RGB(0x10, 0x10, 0x10) : RGB(0xFF, 0xFF, 0xFF);
        g_t.text         = RGB(0x1B, 0x1B, 0x1B);
        g_t.text_muted   = RGB(0x5E, 0x5E, 0x5E);
        g_t.ok_bg        = RGB(0xDF, 0xF6, 0xDD);
        g_t.ok_fg        = RGB(0x0F, 0x7B, 0x0F);
        g_t.info_bg      = RGB(0xE0, 0xF0, 0xFF);
        g_t.info_fg      = RGB(0x00, 0x5F, 0xB8);
        g_t.warn_bg      = RGB(0xFF, 0xF4, 0xCE);
        g_t.warn_fg      = RGB(0x9D, 0x5D, 0x00);
    }

    if (g_br_bg) DeleteObject(g_br_bg);
    if (g_br_card) DeleteObject(g_br_card);
    if (g_br_input) DeleteObject(g_br_input);
    g_br_bg = CreateSolidBrush(g_t.bg);
    g_br_card = CreateSolidBrush(g_t.card_bg);
    g_br_input = CreateSolidBrush(g_t.input_bg);

    if (hwnd) {
        BOOL dark_attr = g_is_dark ? TRUE : FALSE;
        DWORD corner = DWMWCP_ROUND;
        DWORD backdrop = DWMSBT_MAINWINDOW;
        COLORREF cap_col = g_t.nav_bg;
        COLORREF txt_col = g_t.text;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_attr, sizeof(dark_attr));
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
        DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &cap_col, sizeof(cap_col));
        DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &txt_col, sizeof(txt_col));
        DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
        if (g_set_theme_fn && g_list_items) {
            g_set_theme_fn(g_list_items, g_is_dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
        }
    }
}

static void create_fonts(void) {
    if (g_font_brand) DeleteObject(g_font_brand);
    if (g_font_title) DeleteObject(g_font_title);
    if (g_font_card) DeleteObject(g_font_card);
    if (g_font_ui) DeleteObject(g_font_ui);
    if (g_font_ui_bold) DeleteObject(g_font_ui_bold);
    if (g_font_cap) DeleteObject(g_font_cap);
    if (g_font_mono) DeleteObject(g_font_mono);

    const wchar_t *ui_face = L"Segoe UI";
    g_font_brand   = CreateFontW(-S(15), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, ui_face);
    g_font_title   = CreateFontW(-S(22), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, ui_face);
    g_font_card    = CreateFontW(-S(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, ui_face);
    g_font_ui      = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, ui_face);
    g_font_ui_bold = CreateFontW(-S(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, ui_face);
    g_font_cap     = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, ui_face);
    g_font_mono    = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 FIXED_PITCH | FF_MODERN, L"Consolas");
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
            int so_err = 0, slen = sizeof(so_err);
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

static BtnEntry *find_btn_entry(HWND hw) {
    for (int i = 0; i < g_btn_count; ++i) {
        if (g_btns[i].hwnd == hw) return &g_btns[i];
    }
    return NULL;
}

static HWND find_btn(int id) {
    for (int i = 0; i < g_btn_count; ++i) {
        if (g_btns[i].id == id) return g_btns[i].hwnd;
    }
    return NULL;
}

static LRESULT CALLBACK btn_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    BtnEntry *e = find_btn_entry(hwnd);
    if (e) {
        if (msg == WM_MOUSEMOVE && !e->hovered) {
            e->hovered = true;
            TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (msg == WM_MOUSELEAVE && e->hovered) {
            e->hovered = false;
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    return CallWindowProcW(g_orig_btn_proc, hwnd, msg, wp, lp);
}

static HWND add_btn(HWND parent, const wchar_t *text, int id, int style) {
    HWND b = CreateWindowExW(0, L"BUTTON", text,
                             WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                             0, 0, 100, 32, parent, (HMENU)(intptr_t)id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(b, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    if (!g_orig_btn_proc) {
        g_orig_btn_proc = (WNDPROC)GetWindowLongPtrW(b, GWLP_WNDPROC);
    }
    SetWindowLongPtrW(b, GWLP_WNDPROC, (LONG_PTR)btn_subclass_proc);
    if (g_btn_count < MAX_BTNS) {
        g_btns[g_btn_count].hwnd = b;
        g_btns[g_btn_count].id = id;
        g_btns[g_btn_count].style = style;
        g_btns[g_btn_count].hovered = false;
        ++g_btn_count;
    }
    return b;
}

static void show_ctrl(HWND h, bool vis) {
    if (h) ShowWindow(h, vis ? SW_SHOW : SW_HIDE);
}

static void place_ctrl(HWND h, int x, int y, int w, int ht, bool vis) {
    if (!h) return;
    MoveWindow(h, x, y, w, ht, TRUE);
    show_ctrl(h, vis);
}

static void push_card(int x, int y, int w, int ht, const wchar_t *title, const wchar_t *sub) {
    if (g_card_count >= MAX_CARDS) return;
    CardBox *c = &g_cards[g_card_count++];
    c->rc.left = x; c->rc.top = y; c->rc.right = x + w; c->rc.bottom = y + ht;
    wcsncpy(c->title, title ? title : L"", 95);
    c->title[95] = L'\0';
    wcsncpy(c->subtitle, sub ? sub : L"", 219);
    c->subtitle[219] = L'\0';
}

static void push_edit_frame(HWND edit, int x, int y, int w, int ht, bool vis) {
    if (!vis) {
        show_ctrl(edit, false);
        return;
    }
    if (g_frame_count < MAX_FRAMES) {
        RECT *r = &g_edit_frames[g_frame_count++];
        r->left = x; r->top = y; r->right = x + w; r->bottom = y + ht;
    }
    int pad_x = S(8), pad_y = S(6);
    place_ctrl(edit, x + pad_x, y + pad_y, w - 2 * pad_x, ht - 2 * pad_y, true);
}

static void layout_controls(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;

    int nav_w = S(230);
    int pad = S(24);
    int cx = nav_w + pad;
    int content_w = cw - cx - pad;
    if (content_w < S(400)) content_w = S(400);

    /* Left NavigationView Rail */
    place_ctrl(g_lbl_brand, S(34), S(20), nav_w - S(46), S(22), true);
    place_ctrl(g_lbl_brand_sub, S(34), S(42), nav_w - S(46), S(16), true);

    int ny = S(72);
    for (int i = 0; i < 7; ++i) {
        place_ctrl(find_btn(ID_NAV_SHARE + i), S(12), ny + i * S(38), nav_w - S(24), S(34), true);
    }

    int bot_y = ch - S(132);
    place_ctrl(find_btn(ID_BTN_REFRESH),      S(12), bot_y,          nav_w - S(24), S(32), true);
    place_ctrl(find_btn(ID_BTN_TOGGLE_THEME), S(12), bot_y + S(38),  nav_w - S(24), S(32), true);
    place_ctrl(find_btn(ID_BTN_TOGGLE_LANG),  S(12), bot_y + S(76),  nav_w - S(24), S(32), true);

    /* Header */
    place_ctrl(g_lbl_header, cx, S(20), content_w, S(30), true);
    place_ctrl(g_lbl_subtitle, cx, S(52), content_w, S(20), true);

    /* Reset cards & edit frames, hide section-specific controls by default */
    g_card_count = 0;
    g_frame_count = 0;
    show_ctrl(g_lbl_identity, false);
    show_ctrl(g_lbl_host, false);
    show_ctrl(g_lbl_pair, false);
    push_edit_frame(g_edit_host, 0, 0, 0, 0, false);
    push_edit_frame(g_edit_port, 0, 0, 0, 0, false);
    push_edit_frame(g_edit_url, 0, 0, 0, 0, false);
    push_edit_frame(g_edit_pair_id, 0, 0, 0, 0, false);
    push_edit_frame(g_edit_pair_pub, 0, 0, 0, 0, false);
    push_edit_frame(g_edit_pair_lbl, 0, 0, 0, 0, false);
    show_ctrl(find_btn(ID_BTN_SEND_CLIP), false);
    show_ctrl(find_btn(ID_BTN_SEND_FILE), false);
    show_ctrl(find_btn(ID_BTN_ACCEPT_CLIP), false);
    show_ctrl(find_btn(ID_BTN_SAVE_FILE), false);
    show_ctrl(find_btn(ID_BTN_OPEN_DESKFLOW), false);
    show_ctrl(find_btn(ID_BTN_SEND_URL), false);
    show_ctrl(find_btn(ID_BTN_OPEN_HANDOFF), false);
    show_ctrl(find_btn(ID_BTN_ARM_RING), false);
    show_ctrl(find_btn(ID_BTN_SEND_RING), false);
    show_ctrl(find_btn(ID_BTN_PAIR_ADD), false);
    show_ctrl(find_btn(ID_BTN_SHOW_QR), false);
    show_ctrl(find_btn(ID_BTN_COPY_MY_KEY), false);
    show_ctrl(find_btn(ID_BTN_CH_RESTORE), false);
    show_ctrl(find_btn(ID_BTN_CH_PIN), false);
    show_ctrl(find_btn(ID_BTN_CH_DELETE), false);
    show_ctrl(find_btn(ID_BTN_CH_CLEAR), false);
    show_ctrl(find_btn(ID_BTN_MEDIA_PREV), false);
    show_ctrl(find_btn(ID_BTN_MEDIA_PLAY), false);
    show_ctrl(find_btn(ID_BTN_MEDIA_NEXT), false);
    show_ctrl(find_btn(ID_BTN_MEDIA_SEND), false);
    show_ctrl(find_btn(ID_BTN_REG_SHELL), false);
    show_ctrl(find_btn(ID_BTN_WIN_NET), false);
    show_ctrl(find_btn(ID_BTN_WIN_CLIP), false);
    show_ctrl(find_btn(ID_BTN_WIN_NOTIF), false);

    int y = S(84);
    int gap = S(12);
    int footer_h = S(34);
    int avail_bottom = ch - footer_h - S(12);

    if (g_section == 0) {
        /* 0: Clipboard & Files */
        int c1_h = S(74);
        push_card(cx, y, content_w, c1_h,
                  trw(L"Target Workstation", L"Postazione Destinazione"),
                  trw(L"SYC4 encrypted LAN endpoint (TCP 52419)", L"Endpoint LAN cifrato SYC4 (TCP 52419)"));
        int port_w = S(84), host_w = S(190);
        push_edit_frame(g_edit_port, cx + content_w - S(16) - port_w, y + S(21), port_w, S(32), true);
        push_edit_frame(g_edit_host, cx + content_w - S(16) - port_w - S(8) - host_w, y + S(21), host_w, S(32), true);
        y += c1_h + gap;

        int c2_h = S(96);
        push_card(cx, y, content_w, c2_h,
                  trw(L"Clipboard & File Transfer", L"Appunti e Trasferimento File"),
                  trw(L"ChaCha20-Poly1305 transport with explicit recipient consent and SHA-256 verification",
                      L"Canale ChaCha20-Poly1305 con consenso esplicito e verifica integrale SHA-256"));
        int bw = (content_w - S(32) - S(24)) / 4;
        int by = y + S(52);
        place_ctrl(find_btn(ID_BTN_SEND_CLIP),   cx + S(16),                    by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_SEND_FILE),   cx + S(16) + (bw + S(8)),      by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_ACCEPT_CLIP), cx + S(16) + (bw + S(8)) * 2,  by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_SAVE_FILE),   cx + S(16) + (bw + S(8)) * 3,  by, bw, S(32), true);
        y += c2_h + gap;
    } else if (g_section == 1) {
        /* 1: Multimedia Clipboard History */
        int c1_h = S(96);
        push_card(cx, y, content_w, c1_h,
                  trw(L"Multimedia Clipboard History", L"Cronologia Appunti Multimediale"),
                  trw(L"Images, #HEX colors, links, code snippets, and pinned cross-device items",
                      L"Immagini, colori #HEX, link, codice e voci fissate tra dispositivi"));
        int bw = (content_w - S(32) - S(24)) / 4;
        int by = y + S(52);
        place_ctrl(find_btn(ID_BTN_CH_RESTORE), cx + S(16),                   by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_CH_PIN),     cx + S(16) + (bw + S(8)),     by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_CH_DELETE),  cx + S(16) + (bw + S(8)) * 2, by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_CH_CLEAR),   cx + S(16) + (bw + S(8)) * 3, by, bw, S(32), true);
        y += c1_h + gap;
    } else if (g_section == 2) {
        /* 2: Keyboard & Pointer */
        int c1_h = S(96);
        push_card(cx, y, content_w, c1_h,
                  trw(L"Cross-Screen Keyboard & Pointer", L"Tastiera e Mouse tra Schermi"),
                  trw(L"Protected SYC4 input channel with 2-second key release and Deskflow 1.27+ interop",
                      L"Canale input SYC4 protetto con rilascio tasti in 2 s e interoperabilita Deskflow 1.27+"));
        place_ctrl(find_btn(ID_BTN_OPEN_DESKFLOW), cx + S(16), y + S(52), S(200), S(32), true);
        y += c1_h + gap;
    } else if (g_section == 3) {
        /* 3: Activity Handoff */
        int c1_h = S(104);
        push_card(cx, y, content_w, c1_h,
                  trw(L"Activity & Link Handoff", L"Continuit\u00e0 Attivit\u00e0 e Link"),
                  trw(L"Pass URLs or versioned activity anchors across paired Linux, Windows, and macOS nodes",
                      L"Invia link o ancoraggi attivit\u00e0 tra nodi associati Linux, Windows e macOS"));
        int b1w = S(116), b2w = S(116);
        int url_w = content_w - S(32) - b1w - b2w - S(16);
        push_edit_frame(g_edit_url, cx + S(16), y + S(54), url_w, S(32), true);
        place_ctrl(find_btn(ID_BTN_SEND_URL),     cx + S(16) + url_w + S(8),          y + S(54), b1w, S(32), true);
        place_ctrl(find_btn(ID_BTN_OPEN_HANDOFF), cx + S(16) + url_w + S(16) + b1w,   y + S(54), b2w, S(32), true);
        y += c1_h + gap;
    } else if (g_section == 4) {
        /* 4: Media Control (M09-WIN-05: Windows System Media + MPRIS2 peer snapshots) */
        int c0_h = S(74);
        push_card(cx, y, content_w, c0_h,
                  trw(L"Target Workstation", L"Postazione Destinazione"),
                  trw(L"Sync local Windows media status to a paired peer over SYC4",
                      L"Sincronizza lo stato multimediale Windows verso un nodo associato SYC4"));
        int port_w = S(84), host_w = S(190);
        push_edit_frame(g_edit_port, cx + content_w - S(16) - port_w, y + S(21), port_w, S(32), true);
        push_edit_frame(g_edit_host, cx + content_w - S(16) - port_w - S(8) - host_w, y + S(21), host_w, S(32), true);
        y += c0_h + gap;

        int c1_h = S(96);
        push_card(cx, y, content_w, c1_h,
                  trw(L"Windows & Remote Media Transport", L"Controllo Riproduzione Windows e Remoto"),
                  trw(L"Controls active Windows media session (SMTC/media keys) and shares status with paired nodes",
                      L"Controlla la sessione multimediale Windows (tasti media/SMTC) e condivide lo stato coi peer"));
        int bw = (content_w - S(32) - S(24)) / 4;
        int by = y + S(52);
        place_ctrl(find_btn(ID_BTN_MEDIA_PREV), cx + S(16),                   by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_MEDIA_PLAY), cx + S(16) + (bw + S(8)),     by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_MEDIA_NEXT), cx + S(16) + (bw + S(8)) * 2, by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_MEDIA_SEND), cx + S(16) + (bw + S(8)) * 3, by, bw, S(32), true);
        y += c1_h + gap;
    } else if (g_section == 5) {
        /* 5: Device Locator */
        int c1_h = S(74);
        push_card(cx, y, content_w, c1_h,
                  trw(L"Target Workstation", L"Postazione Destinazione"),
                  trw(L"Send a rate-limited locator alert to a paired peer", L"Invia uno squillo verificato a un dispositivo associato"));
        int port_w = S(84), host_w = S(190);
        push_edit_frame(g_edit_port, cx + content_w - S(16) - port_w, y + S(21), port_w, S(32), true);
        push_edit_frame(g_edit_host, cx + content_w - S(16) - port_w - S(8) - host_w, y + S(21), host_w, S(32), true);
        y += c1_h + gap;

        int c2_h = S(96);
        push_card(cx, y, content_w, c2_h,
                  trw(L"Opt-In Device Locator Ring", L"Squillo di Localizzazione su Consenso"),
                  trw(L"Arms local listener for 1 hour (verified peers only, 10s rate limit)",
                      L"Attiva ascolto locale per 1 ora (solo peer verificati, limite 10s)"));
        place_ctrl(find_btn(ID_BTN_ARM_RING),  cx + S(16),          y + S(52), S(190), S(32), true);
        place_ctrl(find_btn(ID_BTN_SEND_RING), cx + S(16) + S(200), y + S(52), S(190), S(32), true);
        y += c2_h + gap;
    } else {
        /* 6: Devices & Keys + Windows 10/11 Integration (M09-WIN-02..04) */
        int c1_h = S(90);
        push_card(cx, y, content_w, c1_h,
                  trw(L"This Windows Device Identity", L"Identit\u00e0 di Questo PC Windows"),
                  trw(L"Ed25519 key stored locally; share the QR code or link to pair another device",
                      L"Chiave Ed25519 locale; condividi il QR o il link per associare un dispositivo"));
        place_ctrl(g_lbl_identity, cx + S(16), y + S(50), content_w - S(32) - S(340), S(24), true);
        place_ctrl(find_btn(ID_BTN_SHOW_QR),     cx + content_w - S(16) - S(326), y + S(46), S(156), S(32), true);
        place_ctrl(find_btn(ID_BTN_COPY_MY_KEY), cx + content_w - S(16) - S(162), y + S(46), S(162), S(32), true);
        y += c1_h + gap;

        int c2_h = S(92);
        push_card(cx, y, content_w, c2_h,
                  trw(L"Pair New Device", L"Associa Nuovo Dispositivo"),
                  trw(L"Paste a synapse://pair/v1 link, or enter Peer ID, Ed25519 key, and label",
                      L"Incolla un link synapse://pair/v1 oppure ID, chiave Ed25519 e nome"));
        int add_w = S(104), lbl_w = S(136), id_w = S(138);
        int pub_w = content_w - S(32) - add_w - lbl_w - id_w - S(24);
        int ey = y + S(48);
        push_edit_frame(g_edit_pair_id,  cx + S(16),                                    ey, id_w,  S(32), true);
        push_edit_frame(g_edit_pair_pub, cx + S(16) + id_w + S(8),                      ey, pub_w, S(32), true);
        push_edit_frame(g_edit_pair_lbl, cx + S(16) + id_w + S(16) + pub_w,             ey, lbl_w, S(32), true);
        place_ctrl(find_btn(ID_BTN_PAIR_ADD), cx + S(16) + id_w + S(24) + pub_w + lbl_w, ey, add_w, S(32), true);
        y += c2_h + gap;

        int c3_h = S(88);
        push_card(cx, y, content_w, c3_h,
                  trw(L"Windows 10/11 Shell & System Settings", L"Integrazione Shell e Impostazioni Windows"),
                  trw(L"User-scope Explorer context menu, synapse:// handler, and direct Windows Settings pages",
                      L"Menu contestuale Explorer utente, protocollo synapse:// e collegamenti alle Impostazioni Windows"));
        int bw = (content_w - S(32) - S(24)) / 4;
        int by = y + S(46);
        place_ctrl(find_btn(ID_BTN_REG_SHELL), cx + S(16),                   by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_WIN_NET),   cx + S(16) + (bw + S(8)),     by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_WIN_CLIP),  cx + S(16) + (bw + S(8)) * 2, by, bw, S(32), true);
        place_ctrl(find_btn(ID_BTN_WIN_NOTIF), cx + S(16) + (bw + S(8)) * 3, by, bw, S(32), true);
        y += c3_h + gap;
    }

    /* Bottom Activity / Devices Card */
    int list_card_h = avail_bottom - y;
    if (list_card_h < S(140)) list_card_h = S(140);
    const wchar_t *lt = g_section == 0 ? trw(L"Transfers & Activity", L"Trasferimenti e Attivit\u00e0")
                      : g_section == 1 ? trw(L"History Items (Pinned First)", L"Voci in Cronologia (Fissate in alto)")
                      : g_section == 3 ? trw(L"Incoming Handoffs & Peers", L"Handoff in Arrivo e Dispositivi")
                      : trw(L"Paired Devices & Queue", L"Dispositivi Associati e Coda");
    push_card(cx, y, content_w, list_card_h, lt, L"");
    place_ctrl(g_list_items, cx + S(12), y + S(40), content_w - S(24), list_card_h - S(52), true);

    /* Status bar */
    place_ctrl(g_lbl_status, cx, ch - S(28), content_w, S(20), true);

    InvalidateRect(hwnd, NULL, TRUE);
}

static void update_localized_labels(HWND hwnd) {
    SetWindowTextW(hwnd, trw(
        L"Synapse Continuity",
        L"Synapse Continuity"));
    if (g_lbl_brand) SetWindowTextW(g_lbl_brand, L"Synapse Continuity");
    if (g_lbl_brand_sub) {
        SetWindowTextW(g_lbl_brand_sub, trw(L"SYC4 Encrypted · Active", L"SYC4 Cifrato · Attivo"));
    }

    static const struct { int id; const wchar_t *en; const wchar_t *it; } btns[] = {
        {ID_NAV_SHARE,        L"Clipboard && Files",      L"Appunti e File"},
        {ID_NAV_CLIPHIST,     L"Clipboard History",       L"Cronologia Appunti"},
        {ID_NAV_INPUT,        L"Keyboard && Pointer",     L"Tastiera e Mouse"},
        {ID_NAV_HANDOFF,      L"Activity Handoff",        L"Passa Link / App"},
        {ID_NAV_MEDIA,        L"Media Control",           L"Multimedia"},
        {ID_NAV_RING,         L"Device Locator",          L"Trova Dispositivo"},
        {ID_NAV_DEVICES,      L"Devices && Keys",         L"Dispositivi e Chiavi"},
        {ID_BTN_CH_RESTORE,   L"Restore",                 L"Ripristina"},
        {ID_BTN_CH_PIN,       L"Pin / Unpin",             L"Fissa / Sblocca"},
        {ID_BTN_CH_DELETE,    L"Delete",                  L"Elimina"},
        {ID_BTN_CH_CLEAR,     L"Clear Unpinned",          L"Svuota"},
        {ID_BTN_REFRESH,      L"Refresh Status",          L"Aggiorna Stato"},
        {ID_BTN_COPY_MY_KEY,  L"Copy Pairing Link",       L"Copia Link Pairing"},
        {ID_BTN_SHOW_QR,      L"Show Pairing QR",         L"Mostra QR Pairing"},
        {ID_BTN_TOGGLE_LANG,  L"Language: English",       L"Lingua: Italiano"},
        {ID_BTN_SEND_CLIP,    L"Send Clipboard",          L"Invia Appunti"},
        {ID_BTN_SEND_FILE,    L"Send File…",              L"Invia File…"},
        {ID_BTN_ACCEPT_CLIP,  L"Copy Incoming",           L"Copia Ricevuto"},
        {ID_BTN_SAVE_FILE,    L"Save File…",              L"Salva File…"},
        {ID_BTN_SEND_URL,     L"Send Link",               L"Invia Link"},
        {ID_BTN_OPEN_HANDOFF, L"Open Link",               L"Apri Link"},
        {ID_BTN_OPEN_DESKFLOW,L"Launch Deskflow",         L"Apri Deskflow"},
        {ID_BTN_ARM_RING,     L"Arm Locator (1h)",        L"Attiva Squillo (1h)"},
        {ID_BTN_SEND_RING,    L"Ring Peer Device",        L"Fai Suonare PC"},
        {ID_BTN_PAIR_ADD,     L"Trust Peer",              L"Associa"},
        {ID_BTN_MEDIA_PREV,   L"Previous",                L"Precedente"},
        {ID_BTN_MEDIA_PLAY,   L"Play / Pause",            L"Riproduci / Pausa"},
        {ID_BTN_MEDIA_NEXT,   L"Next Track",              L"Successivo"},
        {ID_BTN_MEDIA_SEND,   L"Sync Snapshot",           L"Invia Stato"},
        {ID_BTN_REG_SHELL,    L"Register Explorer && URI",L"Registra Explorer e URI"},
        {ID_BTN_WIN_NET,      L"Network Settings",        L"Impostazioni Rete"},
        {ID_BTN_WIN_CLIP,     L"Clipboard Settings",      L"Impostazioni Appunti"},
        {ID_BTN_WIN_NOTIF,    L"Notifications",           L"Notifiche Windows"}
    };
    for (size_t i = 0; i < sizeof(btns) / sizeof(btns[0]); ++i) {
        HWND b = find_btn(btns[i].id);
        if (b) SetWindowTextW(b, trw(btns[i].en, btns[i].it));
    }
    HWND tb = find_btn(ID_BTN_TOGGLE_THEME);
    if (tb) {
        SetWindowTextW(tb, g_is_dark
            ? trw(L"Theme: Dark", L"Tema: Scuro")
            : trw(L"Theme: Light", L"Tema: Chiaro"));
    }

    static const wchar_t *const titles_en[7] = {
        L"Clipboard & Files", L"Clipboard History", L"Keyboard & Pointer",
        L"Activity Handoff", L"Media Control", L"Device Locator", L"Devices & Keys"
    };
    static const wchar_t *const titles_it[7] = {
        L"Appunti e File", L"Cronologia Appunti", L"Tastiera e Mouse",
        L"Passa Link / App", L"Multimedia", L"Trova Dispositivo", L"Dispositivi e Chiavi"
    };
    static const wchar_t *const subs_en[7] = {
        L"Direct LAN encrypted clipboard and SHA-256 consented file transfers.",
        L"Searchable local & cross-device history for images, colors, links, code, and files.",
        L"Cross-screen keyboard and pointer control via SYC4 or Deskflow.",
        L"Resume links and work sessions across Linux, Windows, and macOS.",
        L"Remote MPRIS2 playback status and transport control across paired nodes.",
        L"Opt-in verified attention ring for misplaced paired devices.",
        L"Ed25519 identity, QR pairing, and explicit peer trust store."
    };
    static const wchar_t *const subs_it[7] = {
        L"Appunti cifrati in LAN e trasferimento file con consenso e verifica SHA-256.",
        L"Cronologia locale e tra dispositivi per immagini, colori, link, codice e file.",
        L"Controllo tastiera e mouse tra schermi tramite SYC4 o Deskflow.",
        L"Riprendi link e sessioni di lavoro tra Linux, Windows e macOS.",
        L"Stato riproduzione MPRIS2 e comandi dai nodi associati.",
        L"Avviso sonoro su richiesta per ritrovare dispositivi associati.",
        L"Identit\u00e0 Ed25519, associazione QR e registro fiducia."
    };
    if (g_lbl_header) SetWindowTextW(g_lbl_header, g_lang_it ? titles_it[g_section] : titles_en[g_section]);
    if (g_lbl_subtitle) SetWindowTextW(g_lbl_subtitle, g_lang_it ? subs_it[g_section] : subs_en[g_section]);
}

static void refresh_state(void) {
    char *snap_raw = run_cli_capture(L"snapshot --format json");
    sc_json *snap = snap_raw ? sc_json_parse(snap_raw, strlen(snap_raw)) : NULL;
    free(snap_raw);

    const sc_json *id_doc = snap ? sc_json_object_get(snap, "identity") : NULL;
    if (id_doc) {
        snprintf(g_my_peer_id, sizeof(g_my_peer_id), "%s", sc_json_obj_str(id_doc, "peerId", ""));
        snprintf(g_my_pub_hex, sizeof(g_my_pub_hex), "%s", sc_json_obj_str(id_doc, "pubkeyHex", ""));
        snprintf(g_my_fp, sizeof(g_my_fp), "%s", sc_json_obj_str(id_doc, "fingerprint", ""));
    }

    char id_line[220];
    snprintf(id_line, sizeof(id_line),
             trc("%s  |  %.18s…", "%s  |  %.18s…"),
             g_my_peer_id[0] ? g_my_peer_id : trc("initializing", "inizializzazione"),
             g_my_fp[0] ? g_my_fp : "sha256:...");
    wchar_t wid[220];
    utf8_to_wide(id_line, wid, 220);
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
    if (g_section == 1) {
        char *ch_raw = run_cli_capture(L"clipboard history list --include-preview --format json");
        sc_json *ch_doc = ch_raw ? sc_json_parse(ch_raw, strlen(ch_raw)) : NULL;
        free(ch_raw);
        const sc_json *ch_arr = ch_doc ? sc_json_object_get(ch_doc, "items") : NULL;
        for (size_t i = 0; i < sc_json_array_len(ch_arr); ++i) {
            const sc_json *e = sc_json_array_at(ch_arr, i);
            const char *kind = sc_json_obj_str(e, "kind", "text");
            const char *origin = sc_json_obj_str(e, "originLabel", "local");
            const char *preview = sc_json_obj_str(e, "preview", "");
            const char *hex = sc_json_obj_str(e, "colorHex", "");
            int64_t bytes = sc_json_obj_int(e, "bytes", 0);
            int64_t w = sc_json_obj_int(e, "width", 0);
            int64_t h = sc_json_obj_int(e, "height", 0);
            bool pinned = sc_json_obj_bool(e, "pinned", false);
            const char *badge = pinned ? (g_lang_it ? "PIN" : "PIN")
                              : strcmp(kind, "image") == 0 ? (g_lang_it ? "IMMAGINE" : "IMAGE")
                              : strcmp(kind, "color") == 0 ? (g_lang_it ? "COLORE" : "COLOR")
                              : strcmp(kind, "url") == 0 ? "LINK"
                              : strcmp(kind, "code") == 0 ? (g_lang_it ? "CODICE" : "CODE")
                              : strcmp(kind, "files") == 0 ? "FILE"
                              : (g_lang_it ? "TESTO" : "TEXT");
            char row[384];
            if (strcmp(kind, "image") == 0) {
                snprintf(row, sizeof(row), "%s|%lld\u00d7%lld PNG — %s (%lld B)",
                         badge, (long long)w, (long long)h, origin, (long long)bytes);
            } else if (strcmp(kind, "color") == 0) {
                snprintf(row, sizeof(row), "%s|%s — %s (%lld B)",
                         badge, hex[0] ? hex : "#000000", origin, (long long)bytes);
            } else {
                snprintf(row, sizeof(row), "%s|%s — %s (%lld B)",
                         badge, preview[0] ? preview : kind, origin, (long long)bytes);
            }
            wchar_t wrow[384];
            utf8_to_wide(row, wrow, 384);
            SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)wrow);
            ++added_rows;
        }
        sc_json_free(ch_doc);
        sc_json_free(snap);
        if (added_rows == 0) {
            const wchar_t *empty_ch = trw(
                L"READY|Clipboard history is empty. Copy text, colors, links, or images.",
                L"PRONTO|Cronologia vuota. Copia testo, colori, link o immagini.");
            SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)empty_ch);
        }
        return;
    }

    int added_rows_unused = 0; (void)added_rows_unused;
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
                 trc("INCOMING|%s (%lld B) from %s — SHA-256 verified",
                     "IN ARRIVO|%s (%lld B) da %s — verificato SHA-256"),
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
        snprintf(row, sizeof(row), "HANDOFF|%s — %s", uri, peer);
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
                 trc("TRUSTED|%s (%s) — %s",
                     "ASSOCIATO|%s (%s) — %s"),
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
            L"READY|No pending transfers. Pair a Linux, Windows, or macOS node in Devices & Keys.",
            L"PRONTO|Nessun trasferimento in coda. Associa un nodo in Dispositivi e Chiavi.");
        SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)empty_msg);
    }

    if (g_section == 4) {
        char *mp_raw = run_cli_capture(L"media players --format json");
        sc_json *mp_doc = mp_raw ? sc_json_parse(mp_raw, strlen(mp_raw)) : NULL;
        free(mp_raw);
        const sc_json *mp_arr = mp_doc ? sc_json_object_get(mp_doc, "players") : NULL;
        for (size_t i = 0; i < sc_json_array_len(mp_arr); ++i) {
            const sc_json *p = sc_json_array_at(mp_arr, i);
            char row[320];
            snprintf(row, sizeof(row), "MEDIA|%s — %s (%s)",
                     sc_json_obj_str(p, "identity", "Windows Media"),
                     sc_json_obj_str(p, "title", "Ready"),
                     sc_json_obj_str(p, "playbackStatus", "Ready"));
            wchar_t wrow[320];
            utf8_to_wide(row, wrow, 320);
            SendMessageW(g_list_items, LB_ADDSTRING, 0, (LPARAM)wrow);
        }
        sc_json_free(mp_doc);
    }

    /* M09-WIN-01: Native tray notification on new incoming transfer or activity handoff */
    if (g_tray_active && !g_headless_mode) {
        if (g_first_trx_id[0] && strcmp(g_first_trx_id, g_last_notified_trx) != 0) {
            snprintf(g_last_notified_trx, sizeof(g_last_notified_trx), "%s", g_first_trx_id);
            wchar_t wname[160], wbody[256];
            utf8_to_wide(g_first_trx_name[0] ? g_first_trx_name : "payload", wname, 160);
            _snwprintf(wbody, 255, trw(L"Incoming verified transfer: %ls. Click to review and accept.",
                                       L"Trasferimento verificato in arrivo: %ls. Clicca per aprire."), wname);
            wbody[255] = L'\0';
            g_last_notify_section = 0;
            NOTIFYICONDATAW nd = g_nid;
            nd.uFlags = NIF_INFO;
            nd.dwInfoFlags = NIIF_INFO;
            wcsncpy(nd.szInfoTitle, trw(L"Synapse Continuity — Incoming Transfer",
                                        L"Synapse Continuity — Nuovo Trasferimento"), 63);
            nd.szInfoTitle[63] = L'\0';
            wcsncpy(nd.szInfo, wbody, 255);
            nd.szInfo[255] = L'\0';
            Shell_NotifyIconW(NIM_MODIFY, &nd);
        } else if (g_first_handoff_id[0] && strcmp(g_first_handoff_id, g_last_notified_hoff) != 0) {
            snprintf(g_last_notified_hoff, sizeof(g_last_notified_hoff), "%s", g_first_handoff_id);
            g_last_notify_section = 3;
            NOTIFYICONDATAW nd = g_nid;
            nd.uFlags = NIF_INFO;
            nd.dwInfoFlags = NIIF_INFO;
            wcsncpy(nd.szInfoTitle, trw(L"Synapse Continuity — Activity Handoff",
                                        L"Synapse Continuity — Continuit\u00e0 Attivit\u00e0"), 63);
            nd.szInfoTitle[63] = L'\0';
            wcsncpy(nd.szInfo, trw(L"A paired device sent an activity or link to resume. Click to review.",
                                   L"Un dispositivo associato ha inviato un'attivit\u00e0 o un link. Clicca per aprire."), 255);
            nd.szInfo[255] = L'\0';
            Shell_NotifyIconW(NIM_MODIFY, &nd);
        }
    }

    if (!g_status_msg[0]) {
        snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                 trc("SYC4 encrypted channel active on TCP port 52419.",
                     "Canale cifrato SYC4 attivo sulla porta TCP 52419."));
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

static void draw_round_box(HDC hdc, RECT rc, int rad, COLORREF fill, COLORREF border) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_b = SelectObject(hdc, br);
    HGDIOBJ old_p = SelectObject(hdc, pen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, rad, rad);
    SelectObject(hdc, old_b);
    SelectObject(hdc, old_p);
    DeleteObject(br);
    DeleteObject(pen);
}

static void draw_button_item(DRAWITEMSTRUCT *dis) {
    BtnEntry *e = find_btn_entry(dis->hwndItem);
    int style = e ? e->style : BTN_SECONDARY;
    bool hovered = e ? e->hovered : false;
    bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    bool selected_nav = (style == BTN_NAV && (int)dis->CtlID == (ID_NAV_SHARE + g_section));

    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    wchar_t text[128] = L"";
    GetWindowTextW(dis->hwndItem, text, 127);

    /* Clear with parent background */
    HBRUSH bg_br = CreateSolidBrush(style == BTN_NAV ? g_t.nav_bg : g_t.card_bg);
    FillRect(hdc, &rc, bg_br);
    DeleteObject(bg_br);

    COLORREF fg = g_t.text;
    HFONT fnt = g_font_ui;
    UINT align = DT_CENTER;

    if (style == BTN_NAV) {
        if (selected_nav || hovered || pressed) {
            COLORREF fill = selected_nav ? g_t.nav_sel : g_t.nav_hover;
            draw_round_box(hdc, rc, S(8), fill, fill);
        }
        if (selected_nav) {
            RECT bar = {rc.left + S(2), rc.top + S(9), rc.left + S(5), rc.bottom - S(9)};
            HBRUSH acc = CreateSolidBrush(g_t.accent);
            FillRect(hdc, &bar, acc);
            DeleteObject(acc);
            fnt = g_font_ui_bold;
        }
        align = DT_LEFT;
    } else if (style == BTN_PRIMARY) {
        COLORREF fill = pressed ? adjust_color(g_t.accent, -16) : (hovered ? g_t.accent_hover : g_t.accent);
        draw_round_box(hdc, rc, S(6), fill, fill);
        fg = g_t.accent_text;
        fnt = g_font_ui_bold;
    } else {
        COLORREF fill = pressed ? g_t.nav_sel : (hovered ? g_t.btn_hover : g_t.btn_bg);
        draw_round_box(hdc, rc, S(6), fill, g_t.btn_border);
    }

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, fg);
    SelectObject(hdc, fnt);
    RECT trc_r = rc;
    if (style == BTN_NAV) {
        trc_r.left += S(16);
        trc_r.right -= S(8);
    } else {
        trc_r.left += S(6);
        trc_r.right -= S(6);
    }
    DrawTextW(hdc, text, -1, &trc_r, align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static void draw_list_item(DRAWITEMSTRUCT *dis) {
    if (dis->itemID == (UINT)-1) return;
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    bool sel = (dis->itemState & ODS_SELECTED) != 0;

    HBRUSH bg = CreateSolidBrush(sel ? g_t.nav_sel : g_t.input_bg);
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);

    /* Subtle hairline divider */
    HPEN sep = CreatePen(PS_SOLID, 1, g_t.card_border);
    HGDIOBJ op = SelectObject(hdc, sep);
    MoveToEx(hdc, rc.left + S(8), rc.bottom - 1, NULL);
    LineTo(hdc, rc.right - S(8), rc.bottom - 1);
    SelectObject(hdc, op);
    DeleteObject(sep);

    wchar_t buf[384] = L"";
    SendMessageW(dis->hwndItem, LB_GETTEXT, dis->itemID, (LPARAM)buf);
    wchar_t *bar = wcschr(buf, L'|');
    const wchar_t *badge = L"INFO";
    const wchar_t *body = buf;
    if (bar) {
        *bar = L'\0';
        badge = buf;
        body = bar + 1;
    }

    COLORREF pbg = g_t.info_bg, pfg = g_t.info_fg;
    if (wcscmp(badge, L"TRUSTED") == 0 || wcscmp(badge, L"ASSOCIATO") == 0 ||
        wcscmp(badge, L"READY") == 0 || wcscmp(badge, L"PRONTO") == 0) {
        pbg = g_t.ok_bg; pfg = g_t.ok_fg;
    } else if (wcscmp(badge, L"INCOMING") == 0 || wcscmp(badge, L"IN ARRIVO") == 0) {
        pbg = g_t.warn_bg; pfg = g_t.warn_fg;
    }

    RECT prc = {rc.left + S(10), rc.top + S(7), rc.left + S(96), rc.bottom - S(7)};
    draw_round_box(hdc, prc, S(6), pbg, pbg);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, pfg);
    SelectObject(hdc, g_font_cap);
    DrawTextW(hdc, badge, -1, &prc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT trc_r = {prc.right + S(12), rc.top, rc.right - S(10), rc.bottom};
    SetTextColor(hdc, g_t.text);
    SelectObject(hdc, g_font_ui);
    DrawTextW(hdc, body, -1, &trc_r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

static void paint_main(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc_win = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;

    HDC hdc = CreateCompatibleDC(hdc_win);
    HBITMAP hbm = CreateCompatibleBitmap(hdc_win, cw, ch);
    HGDIOBJ old_bm = SelectObject(hdc, hbm);

    /* Canvas */
    FillRect(hdc, &rc, g_br_bg);

    /* Left NavigationView Rail */
    int nav_w = S(230);
    RECT rail = {0, 0, nav_w, ch};
    HBRUSH nav_br = CreateSolidBrush(g_t.nav_bg);
    FillRect(hdc, &rail, nav_br);
    DeleteObject(nav_br);

    HPEN div_pen = CreatePen(PS_SOLID, 1, g_t.card_border);
    HGDIOBJ old_pen = SelectObject(hdc, div_pen);
    MoveToEx(hdc, nav_w, 0, NULL);
    LineTo(hdc, nav_w, ch);
    SelectObject(hdc, old_pen);
    DeleteObject(div_pen);

    /* Accent status dot in rail header */
    HBRUSH dot_br = CreateSolidBrush(g_t.ok_fg);
    HPEN dot_pen = CreatePen(PS_SOLID, 1, g_t.ok_fg);
    HGDIOBJ ob = SelectObject(hdc, dot_br);
    HGDIOBJ op = SelectObject(hdc, dot_pen);
    Ellipse(hdc, S(16), S(26), S(26), S(36));
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(dot_br);
    DeleteObject(dot_pen);

    /* Rounded Fluent Cards */
    SetBkMode(hdc, TRANSPARENT);
    for (int i = 0; i < g_card_count; ++i) {
        CardBox *c = &g_cards[i];
        draw_round_box(hdc, c->rc, S(10), g_t.card_bg, g_t.card_border);
        if (c->title[0]) {
            SelectObject(hdc, g_font_card);
            SetTextColor(hdc, g_t.text);
            RECT tr = {c->rc.left + S(16), c->rc.top + S(12), c->rc.right - S(16), c->rc.top + S(32)};
            DrawTextW(hdc, c->title, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        if (c->subtitle[0]) {
            SelectObject(hdc, g_font_cap);
            SetTextColor(hdc, g_t.text_muted);
            RECT sr = {c->rc.left + S(16), c->rc.top + S(31), c->rc.right - S(16), c->rc.top + S(48)};
            DrawTextW(hdc, c->subtitle, -1, &sr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }

    /* Fluent Input Frames */
    for (int i = 0; i < g_frame_count; ++i) {
        draw_round_box(hdc, g_edit_frames[i], S(6), g_t.input_bg, g_t.input_border);
        HPEN bp = CreatePen(PS_SOLID, 1, g_t.accent);
        HGDIOBJ op2 = SelectObject(hdc, bp);
        MoveToEx(hdc, g_edit_frames[i].left + S(4), g_edit_frames[i].bottom - 1, NULL);
        LineTo(hdc, g_edit_frames[i].right - S(4), g_edit_frames[i].bottom - 1);
        SelectObject(hdc, op2);
        DeleteObject(bp);
    }

    BitBlt(hdc_win, 0, 0, cw, ch, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, old_bm);
    DeleteObject(hbm);
    DeleteDC(hdc);
    EndPaint(hwnd, &ps);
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

static bool register_windows_shell_integration(bool enable) {
    if (!enable) {
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\*\\shell\\SynapseContinuity");
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\SynapseContinuity");
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\synapse");
        return true;
    }
    wchar_t exe_path[MAX_PATH] = L"";
    if (GetModuleFileNameW(NULL, exe_path, MAX_PATH) == 0 || !exe_path[0]) return false;

    const wchar_t *verb_lbl = trw(L"Send with Synapse Continuity...", L"Invia con Synapse Continuity...");
    wchar_t share_cmd[MAX_PATH + 64];
    wchar_t pair_cmd[MAX_PATH + 64];
    wchar_t icon_val[MAX_PATH + 16];
    _snwprintf(share_cmd, MAX_PATH + 63, L"\"%ls\" --share-file \"%%1\"", exe_path);
    _snwprintf(pair_cmd, MAX_PATH + 63, L"\"%ls\" --pair-uri \"%%1\"", exe_path);
    _snwprintf(icon_val, MAX_PATH + 15, L"\"%ls\",0", exe_path);
    share_cmd[MAX_PATH + 63] = pair_cmd[MAX_PATH + 63] = icon_val[MAX_PATH + 15] = L'\0';

    bool ok = true;
    static const wchar_t *const shell_keys[2] = {
        L"Software\\Classes\\*\\shell\\SynapseContinuity",
        L"Software\\Classes\\Directory\\shell\\SynapseContinuity"
    };
    for (int i = 0; i < 2; ++i) {
        HKEY sk = NULL;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, shell_keys[i], 0, NULL, 0, KEY_SET_VALUE, NULL, &sk, NULL) == ERROR_SUCCESS) {
            RegSetValueExW(sk, NULL, 0, REG_SZ, (const BYTE *)verb_lbl, (DWORD)((wcslen(verb_lbl) + 1) * sizeof(wchar_t)));
            RegSetValueExW(sk, L"Icon", 0, REG_SZ, (const BYTE *)exe_path, (DWORD)((wcslen(exe_path) + 1) * sizeof(wchar_t)));
            HKEY ck = NULL;
            if (RegCreateKeyExW(sk, L"command", 0, NULL, 0, KEY_SET_VALUE, NULL, &ck, NULL) == ERROR_SUCCESS) {
                RegSetValueExW(ck, NULL, 0, REG_SZ, (const BYTE *)share_cmd, (DWORD)((wcslen(share_cmd) + 1) * sizeof(wchar_t)));
                RegCloseKey(ck);
            } else {
                ok = false;
            }
            RegCloseKey(sk);
        } else {
            ok = false;
        }
    }

    HKEY pk = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\synapse", 0, NULL, 0, KEY_SET_VALUE, NULL, &pk, NULL) == ERROR_SUCCESS) {
        const wchar_t *proto_desc = L"URL:Synapse Continuity Protocol";
        const wchar_t *empty_w = L"";
        RegSetValueExW(pk, NULL, 0, REG_SZ, (const BYTE *)proto_desc, (DWORD)((wcslen(proto_desc) + 1) * sizeof(wchar_t)));
        RegSetValueExW(pk, L"URL Protocol", 0, REG_SZ, (const BYTE *)empty_w, sizeof(wchar_t));
        HKEY ik = NULL;
        if (RegCreateKeyExW(pk, L"DefaultIcon", 0, NULL, 0, KEY_SET_VALUE, NULL, &ik, NULL) == ERROR_SUCCESS) {
            RegSetValueExW(ik, NULL, 0, REG_SZ, (const BYTE *)icon_val, (DWORD)((wcslen(icon_val) + 1) * sizeof(wchar_t)));
            RegCloseKey(ik);
        }
        HKEY ck = NULL;
        if (RegCreateKeyExW(pk, L"shell\\open\\command", 0, NULL, 0, KEY_SET_VALUE, NULL, &ck, NULL) == ERROR_SUCCESS) {
            RegSetValueExW(ck, NULL, 0, REG_SZ, (const BYTE *)pair_cmd, (DWORD)((wcslen(pair_cmd) + 1) * sizeof(wchar_t)));
            RegCloseKey(ck);
        } else {
            ok = false;
        }
        RegCloseKey(pk);
    } else {
        ok = false;
    }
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
            int avail = (rc.right < rc.bottom - 44 ? rc.right : rc.bottom - 44);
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
            SetTextColor(hdc, RGB(0x1b, 0x1b, 0x1b));
            SelectObject(hdc, g_font_ui);
            RECT t = {12, rc.bottom - 40, rc.right - 12, rc.bottom - 8};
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
        if (g_get_dpi_fn) {
            UINT d = g_get_dpi_fn(hwnd);
            if (d >= 72 && d <= 384) g_dpi = d;
        }
        create_fonts();
        init_theme(hwnd);

        g_lbl_brand = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                      0, 0, 100, 22, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_brand, WM_SETFONT, (WPARAM)g_font_brand, TRUE);
        g_lbl_brand_sub = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                          0, 0, 100, 16, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_brand_sub, WM_SETFONT, (WPARAM)g_font_cap, TRUE);

        for (int i = 0; i < 7; ++i) add_btn(hwnd, L"", ID_NAV_SHARE + i, BTN_NAV);
        add_btn(hwnd, L"", ID_BTN_CH_RESTORE,   BTN_PRIMARY);
        add_btn(hwnd, L"", ID_BTN_CH_PIN,       BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_CH_DELETE,    BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_CH_CLEAR,     BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_REFRESH,      BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_TOGGLE_THEME, BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_TOGGLE_LANG,  BTN_SECONDARY);

        g_lbl_header = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                       0, 0, 400, 30, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_header, WM_SETFONT, (WPARAM)g_font_title, TRUE);
        g_lbl_subtitle = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                         0, 0, 400, 20, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_subtitle, WM_SETFONT, (WPARAM)g_font_ui, TRUE);

        g_lbl_identity = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_NOPREFIX,
                                         0, 0, 300, 22, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_identity, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        g_edit_host = CreateWindowExW(0, L"EDIT", L"192.168.5.10", WS_CHILD | ES_AUTOHSCROLL,
                                      0, 0, 120, 22, hwnd, (HMENU)ID_EDIT_PEER_HOST, NULL, NULL);
        SendMessageW(g_edit_host, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        g_edit_port = CreateWindowExW(0, L"EDIT", L"52419", WS_CHILD | ES_AUTOHSCROLL,
                                      0, 0, 70, 22, hwnd, (HMENU)ID_EDIT_PEER_PORT, NULL, NULL);
        SendMessageW(g_edit_port, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        add_btn(hwnd, L"", ID_BTN_SEND_CLIP,    BTN_PRIMARY);
        add_btn(hwnd, L"", ID_BTN_SEND_FILE,    BTN_PRIMARY);
        add_btn(hwnd, L"", ID_BTN_ACCEPT_CLIP,  BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_SAVE_FILE,    BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_OPEN_DESKFLOW,BTN_PRIMARY);

        g_edit_url = CreateWindowExW(0, L"EDIT", L"https://synapse-linux.github.io/continuity/",
                                     WS_CHILD | ES_AUTOHSCROLL,
                                     0, 0, 260, 22, hwnd, (HMENU)ID_EDIT_URL, NULL, NULL);
        SendMessageW(g_edit_url, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        add_btn(hwnd, L"", ID_BTN_SEND_URL,     BTN_PRIMARY);
        add_btn(hwnd, L"", ID_BTN_OPEN_HANDOFF, BTN_SECONDARY);

        add_btn(hwnd, L"", ID_BTN_ARM_RING,     BTN_PRIMARY);
        add_btn(hwnd, L"", ID_BTN_SEND_RING,    BTN_SECONDARY);

        g_edit_pair_id = CreateWindowExW(0, L"EDIT", L"peer-", WS_CHILD | ES_AUTOHSCROLL,
                                         0, 0, 120, 22, hwnd, (HMENU)ID_EDIT_PAIR_ID, NULL, NULL);
        g_edit_pair_pub = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
                                          0, 0, 200, 22, hwnd, (HMENU)ID_EDIT_PAIR_PUB, NULL, NULL);
        g_edit_pair_lbl = CreateWindowExW(0, L"EDIT", L"Synapse Workstation", WS_CHILD | ES_AUTOHSCROLL,
                                          0, 0, 120, 22, hwnd, (HMENU)ID_EDIT_PAIR_LABEL, NULL, NULL);
        SendMessageW(g_edit_pair_id, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        SendMessageW(g_edit_pair_pub, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        SendMessageW(g_edit_pair_lbl, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        add_btn(hwnd, L"", ID_BTN_PAIR_ADD,    BTN_PRIMARY);
        add_btn(hwnd, L"", ID_BTN_SHOW_QR,     BTN_PRIMARY);
        add_btn(hwnd, L"", ID_BTN_COPY_MY_KEY, BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_MEDIA_PREV,  BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_MEDIA_PLAY,  BTN_PRIMARY);
        add_btn(hwnd, L"", ID_BTN_MEDIA_NEXT,  BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_MEDIA_SEND,  BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_REG_SHELL,   BTN_PRIMARY);
        add_btn(hwnd, L"", ID_BTN_WIN_NET,     BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_WIN_CLIP,    BTN_SECONDARY);
        add_btn(hwnd, L"", ID_BTN_WIN_NOTIF,   BTN_SECONDARY);

        if (g_pending_pair_uri[0]) {
            SetWindowTextW(g_edit_pair_pub, g_pending_pair_uri);
        }

        g_list_items = CreateWindowExW(0, L"LISTBOX", NULL,
                                       WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS,
                                       0, 0, 500, 200, hwnd, (HMENU)ID_LIST_ITEMS, NULL, NULL);
        SendMessageW(g_list_items, LB_SETITEMHEIGHT, 0, (LPARAM)S(36));
        if (g_set_theme_fn) {
            g_set_theme_fn(g_list_items, g_is_dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
        }

        g_lbl_status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                       0, 0, 500, 20, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_status, WM_SETFONT, (WPARAM)g_font_cap, TRUE);

        update_localized_labels(hwnd);
        layout_controls(hwnd);
        DragAcceptFiles(hwnd, TRUE);
        refresh_state();
        if (!g_headless_mode) {
            ZeroMemory(&g_nid, sizeof(g_nid));
            g_nid.cbSize = sizeof(g_nid);
            g_nid.hWnd = hwnd;
            g_nid.uID = 1;
            g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
            g_nid.uCallbackMessage = WM_TRAYICON;
            g_nid.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP_ICON));
            wcsncpy(g_nid.szTip, L"Synapse Continuity (SYC4 Encrypted)", 127);
            g_nid.szTip[127] = L'\0';
            g_tray_active = (Shell_NotifyIconW(NIM_ADD, &g_nid) == TRUE);
        }
        SetTimer(hwnd, 1, 3000, NULL);
        return 0;
    }

    case WM_DROPFILES: {
        HDROP hdrop = (HDROP)wp;
        UINT total = DragQueryFileW(hdrop, 0xFFFFFFFFU, NULL, 0);
        if (total > 32U) total = 32U;
        wchar_t host_w[128], port_w[32];
        get_target_endpoint(host_w, 128, port_w, 32);
        UINT sent_ok = 0;
        for (UINT i = 0; i < total; ++i) {
            wchar_t file_buf[MAX_PATH] = L"";
            if (DragQueryFileW(hdrop, i, file_buf, MAX_PATH) == 0) continue;
            WIN32_FILE_ATTRIBUTE_DATA fad;
            if (!GetFileAttributesExW(file_buf, GetFileExInfoStandard, &fad)) continue;
            if ((fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;
            bool is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            unsigned long long fsize = ((unsigned long long)fad.nFileSizeHigh << 32) |
                                       (unsigned long long)fad.nFileSizeLow;
            wchar_t args[1024];
            if (is_dir) {
                _snwprintf(args, 1023, L"file stream-send-dir %ls %ls --dir \"%ls\" --crypto --format json",
                           host_w, port_w, file_buf);
            } else if (fsize > (4ULL * 1024ULL * 1024ULL)) {
                _snwprintf(args, 1023, L"file stream-send %ls %ls --path \"%ls\" --crypto --format json",
                           host_w, port_w, file_buf);
            } else {
                _snwprintf(args, 1023, L"file send %ls %ls --file \"%ls\" --crypto --format json",
                           host_w, port_w, file_buf);
            }
            args[1023] = L'\0';
            char *res = run_cli_capture(args);
            if (res && strstr(res, "\"error\"") == NULL) {
                ++sent_ok;
            }
            free(res);
        }
        DragFinish(hdrop);
        g_section = 0;
        snprintf(g_status_msg, sizeof(g_status_msg),
                 trc("Drag & Drop: sent %u/%u item(s).",
                     "Trascinamento: inviati %u/%u elementi."),
                 sent_ok, total);
        update_localized_labels(hwnd);
        layout_controls(hwnd);
        refresh_state();
        return 0;
    }

    case WM_CLOSE:
        if (g_tray_active && !g_force_quit && !g_headless_mode) {
            ShowWindow(hwnd, SW_HIDE);
            if (!g_tray_close_notified) {
                g_tray_close_notified = true;
                NOTIFYICONDATAW nd = g_nid;
                nd.uFlags = NIF_INFO;
                nd.dwInfoFlags = NIIF_INFO;
                wcsncpy(nd.szInfoTitle, L"Synapse Continuity", 63);
                nd.szInfoTitle[63] = L'\0';
                wcsncpy(nd.szInfo, trw(L"Still running in the system tray. Right-click the icon to exit.",
                                       L"Attivo nell'area di notifica. Clic destro sull'icona per uscire."), 255);
                nd.szInfo[255] = L'\0';
                Shell_NotifyIconW(NIM_MODIFY, &nd);
            }
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_TRAYICON: {
        UINT ev = LOWORD(lp);
        if (ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK || ev == NIN_BALLOONUSERCLICK) {
            if (ev == NIN_BALLOONUSERCLICK && g_last_notify_section >= 0 && g_last_notify_section <= 6) {
                g_section = g_last_notify_section;
                update_localized_labels(hwnd);
                layout_controls(hwnd);
            }
            ShowWindow(hwnd, SW_SHOWNORMAL);
            SetForegroundWindow(hwnd);
            refresh_state();
        } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            POINT pt;
            GetCursorPos(&pt);
            HMENU menu = CreatePopupMenu();
            if (menu) {
                AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, trw(L"Open Synapse Continuity", L"Apri Synapse Continuity"));
                AppendMenuW(menu, MF_STRING, ID_TRAY_CLIPHIST, trw(L"Clipboard History", L"Cronologia Appunti"));
                AppendMenuW(menu, MF_STRING, ID_TRAY_SHARE, trw(L"Send File...", L"Invia File..."));
                AppendMenuW(menu, MF_STRING, ID_TRAY_QR, trw(L"Show Pairing QR", L"Mostra QR Associazione"));
                AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
                AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, trw(L"Exit", L"Esci"));
                SetForegroundWindow(hwnd);
                TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, NULL);
                DestroyMenu(menu);
            }
        }
        return 0;
    }

    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        mmi->ptMinTrackSize.x = S(920);
        mmi->ptMinTrackSize.y = S(620);
        return 0;
    }

    case WM_SIZE:
        layout_controls(hwnd);
        return 0;

    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *mis = (MEASUREITEMSTRUCT *)lp;
        if (mis->CtlID == ID_LIST_ITEMS) {
            mis->itemHeight = (UINT)S(36);
            return TRUE;
        }
        break;
    }

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT *)lp;
        if (dis->CtlType == ODT_BUTTON) {
            draw_button_item(dis);
            return TRUE;
        }
        if (dis->CtlType == ODT_LISTBOX && dis->CtlID == ID_LIST_ITEMS) {
            draw_list_item(dis);
            return TRUE;
        }
        break;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        paint_main(hwnd);
        return 0;

    case WM_SETTINGCHANGE:
        if (g_theme_pref == THEME_SYSTEM) {
            init_theme(hwnd);
            update_localized_labels(hwnd);
            InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;

    case WM_TIMER:
        refresh_state();
        return 0;

    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wp;
        HWND ctrl = (HWND)lp;
        SetBkMode(hdc, OPAQUE);
        if (ctrl == g_lbl_brand || ctrl == g_lbl_brand_sub) {
            SetTextColor(hdc, ctrl == g_lbl_brand ? g_t.text : g_t.text_muted);
            SetBkColor(hdc, g_t.nav_bg);
            static HBRUSH s_nav = NULL;
            if (s_nav) DeleteObject(s_nav);
            s_nav = CreateSolidBrush(g_t.nav_bg);
            return (LRESULT)s_nav;
        }
        if (ctrl == g_lbl_identity) {
            SetTextColor(hdc, g_t.text_muted);
            SetBkColor(hdc, g_t.card_bg);
            return (LRESULT)g_br_card;
        }
        SetTextColor(hdc, (ctrl == g_lbl_header) ? g_t.text : g_t.text_muted);
        SetBkColor(hdc, g_t.bg);
        return (LRESULT)g_br_bg;
    }

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, g_t.text);
        SetBkColor(hdc, g_t.input_bg);
        return (LRESULT)g_br_input;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == ID_TRAY_OPEN) {
            ShowWindow(hwnd, SW_SHOWNORMAL);
            SetForegroundWindow(hwnd);
            refresh_state();
            return 0;
        }
        if (id == ID_TRAY_CLIPHIST) {
            g_section = 1;
            update_localized_labels(hwnd);
            layout_controls(hwnd);
            ShowWindow(hwnd, SW_SHOWNORMAL);
            SetForegroundWindow(hwnd);
            refresh_state();
            return 0;
        }
        if (id == ID_TRAY_SHARE) {
            g_section = 0;
            update_localized_labels(hwnd);
            layout_controls(hwnd);
            ShowWindow(hwnd, SW_SHOWNORMAL);
            SetForegroundWindow(hwnd);
            PostMessageW(hwnd, WM_COMMAND, (WPARAM)ID_BTN_SEND_FILE, 0);
            return 0;
        }
        if (id == ID_TRAY_QR) {
            show_qr_window(hwnd);
            return 0;
        }
        if (id == ID_TRAY_EXIT) {
            g_force_quit = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (id >= ID_NAV_SHARE && id <= ID_NAV_DEVICES) {
            g_section = id - ID_NAV_SHARE;
            update_localized_labels(hwnd);
            layout_controls(hwnd);
            refresh_state();
            return 0;
        }
        if (id == ID_BTN_TOGGLE_THEME) {
            g_theme_pref = g_is_dark ? THEME_LIGHT : THEME_DARK;
            init_theme(hwnd);
            update_localized_labels(hwnd);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (id == ID_BTN_TOGGLE_LANG) {
            g_lang_it = !g_lang_it;
            g_status_msg[0] = '\0';
            update_localized_labels(hwnd);
            layout_controls(hwnd);
            refresh_state();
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
                    if (p) { memcpy(p, wpair, cb); GlobalUnlock(hm); SetClipboardData(CF_UNICODETEXT, hm); }
                }
                CloseClipboard();
                snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                         trc("Pairing link copied. Paste it on the other device.",
                             "Link copiato. Incollalo sull'altro dispositivo."));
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
            bool have_path = false;
            if (g_pending_share_file[0]) {
                DWORD attrs = GetFileAttributesW(g_pending_share_file);
                if (attrs != INVALID_FILE_ATTRIBUTES) {
                    wcsncpy(file_buf, g_pending_share_file, MAX_PATH - 1);
                    file_buf[MAX_PATH - 1] = L'\0';
                    have_path = true;
                }
                g_pending_share_file[0] = L'\0';
            }
            if (!have_path) {
                OPENFILENAMEW ofn;
                ZeroMemory(&ofn, sizeof(ofn));
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd;
                ofn.lpstrFile = file_buf;
                ofn.nMaxFile = MAX_PATH;
                ofn.lpstrFilter = g_lang_it ? L"Tutti i file (*.*)\0*.*\0" : L"All files (*.*)\0*.*\0";
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
                have_path = (GetOpenFileNameW(&ofn) == TRUE);
            }
            if (have_path) {
                DWORD attrs = GetFileAttributesW(file_buf);
                bool is_dir = (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
                wchar_t args[1024];
                if (is_dir) {
                    _snwprintf(args, 1023, L"file stream-send-dir %ls %ls --dir \"%ls\" --crypto --format json",
                               host_w, port_w, file_buf);
                } else {
                    _snwprintf(args, 1023, L"file send %ls %ls --file \"%ls\" --crypto --format json",
                               host_w, port_w, file_buf);
                }
                args[1023] = L'\0';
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
                     trc("Requested Deskflow launch.", "Richiesto avvio Deskflow."));
            refresh_state();
        } else if (id == ID_BTN_ARM_RING) {
            char *res = run_cli_capture(L"ring arm --duration 3600 --require-verified --format json");
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Locator armed for 1h", "Avviso attivo per 1 ora"), res ? res : "");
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
        } else if (id == ID_BTN_MEDIA_PREV || id == ID_BTN_MEDIA_PLAY || id == ID_BTN_MEDIA_NEXT) {
            const wchar_t *act = (id == ID_BTN_MEDIA_PREV) ? L"previous"
                               : (id == ID_BTN_MEDIA_NEXT) ? L"next"
                               : L"play-pause";
            wchar_t args[256];
            _snwprintf(args, 255, L"media command win32.system.media %ls --format json", act);
            args[255] = L'\0';
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Media transport", "Controllo media"), res ? res : "error");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_MEDIA_SEND) {
            wchar_t args[512];
            _snwprintf(args, 511, L"media send %ls %ls --crypto --format json", host_w, port_w);
            args[511] = L'\0';
            char *res = run_cli_capture(args);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s: %s",
                     trc("Media snapshot synced", "Stato media inviato"), res ? res : "error");
            free(res);
            refresh_state();
        } else if (id == ID_BTN_REG_SHELL) {
            bool ok = register_windows_shell_integration(true);
            snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                     ok ? trc("Registered Explorer context menu & synapse:// URL handler (user scope).",
                              "Registrati menu contestuale Explorer e protocollo synapse:// (profilo utente).")
                        : trc("Failed to register Windows shell integration.",
                              "Registrazione integrazione shell Windows fallita."));
            refresh_state();
        } else if (id == ID_BTN_WIN_NET) {
            ShellExecuteW(hwnd, L"open", L"ms-settings:network-status", NULL, NULL, SW_SHOWNORMAL);
        } else if (id == ID_BTN_WIN_CLIP) {
            ShellExecuteW(hwnd, L"open", L"ms-settings:clipboard", NULL, NULL, SW_SHOWNORMAL);
        } else if (id == ID_BTN_WIN_NOTIF) {
            ShellExecuteW(hwnd, L"open", L"ms-settings:notifications", NULL, NULL, SW_SHOWNORMAL);
        }
        return 0;
    }

    case WM_DESTROY:
        if (g_tray_active) {
            Shell_NotifyIconW(NIM_DELETE, &g_nid);
            g_tray_active = false;
        }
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

    HMODULE h_user = GetModuleHandleW(L"user32.dll");
    if (h_user) g_get_dpi_fn = (GetDpiForWindowFn)(void *)GetProcAddress(h_user, "GetDpiForWindow");
    HMODULE h_ux = LoadLibraryW(L"uxtheme.dll");
    if (h_ux) g_set_theme_fn = (SetWindowThemeFn)(void *)GetProcAddress(h_ux, "SetWindowTheme");

    GetModuleFileNameW(NULL, g_exe_dir, MAX_PATH);
    wchar_t *slash = wcsrchr(g_exe_dir, L'\\');
    if (slash) *slash = L'\0';
    _snwprintf(g_cli_path, MAX_PATH - 1, L"%ls\\synapse-continuity.exe", g_exe_dir);
    _snwprintf(g_daemon_path, MAX_PATH - 1, L"%ls\\synapse-continuityd.exe", g_exe_dir);

    for (int i = 1; i < __argc; ++i) {
        if (!__wargv) break;
        if (wcscmp(__wargv[i], L"--smoke-exit") == 0) {
            g_headless_mode = true;
            char *res = run_cli_capture(L"selftest --format json");
            bool ok = res && strstr(res, "\"cryptoOk\":true") != NULL;
            free(res);
            return ok ? 0 : 1;
        } else if (wcscmp(__wargv[i], L"--register-shell") == 0) {
            return register_windows_shell_integration(true) ? 0 : 1;
        } else if (wcscmp(__wargv[i], L"--unregister-shell") == 0) {
            return register_windows_shell_integration(false) ? 0 : 1;
        } else if (wcscmp(__wargv[i], L"--share-file") == 0 && i + 1 < __argc) {
            wcsncpy(g_pending_share_file, __wargv[++i], MAX_PATH - 1);
            g_pending_share_file[MAX_PATH - 1] = L'\0';
            g_section = 0;
            snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                     trc("File staged from Explorer. Confirm Target Workstation and click Send File.",
                         "File selezionato da Explorer. Verifica la destinazione e clicca Invia File."));
        } else if (wcscmp(__wargv[i], L"--pair-uri") == 0 && i + 1 < __argc) {
            const wchar_t *u = __wargv[++i];
            if (pair_link_safe(u)) {
                wcsncpy(g_pending_pair_uri, u, CONTINUITY_PAIR_URI_MAX - 1);
                g_pending_pair_uri[CONTINUITY_PAIR_URI_MAX - 1] = L'\0';
                g_section = 6;
                snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                         trc("Pairing link loaded from synapse:// URI. Click Trust Peer to confirm.",
                             "Link caricato da URI synapse://. Clicca Associa per confermare."));
            }
        } else if (wcsncmp(__wargv[i], L"synapse://pair/v1?", 18) == 0 && pair_link_safe(__wargv[i])) {
            wcsncpy(g_pending_pair_uri, __wargv[i], CONTINUITY_PAIR_URI_MAX - 1);
            g_pending_pair_uri[CONTINUITY_PAIR_URI_MAX - 1] = L'\0';
            g_section = 6;
            snprintf(g_status_msg, sizeof(g_status_msg), "%s",
                     trc("Pairing link loaded from synapse:// URI. Click Trust Peer to confirm.",
                         "Link caricato da URI synapse://. Clicca Associa per confermare."));
        } else if (wcscmp(__wargv[i], L"--lang") == 0 && i + 1 < __argc) {
            ++i;
            g_lang_it = (wcscmp(__wargv[i], L"it") == 0 || wcscmp(__wargv[i], L"it_IT") == 0);
        } else if (wcscmp(__wargv[i], L"--theme") == 0 && i + 1 < __argc) {
            ++i;
            if (wcscmp(__wargv[i], L"dark") == 0) g_theme_pref = THEME_DARK;
            else if (wcscmp(__wargv[i], L"light") == 0) g_theme_pref = THEME_LIGHT;
            else g_theme_pref = THEME_SYSTEM;
        } else if (wcscmp(__wargv[i], L"--section") == 0 && i + 1 < __argc) {
            int sec = _wtoi(__wargv[++i]);
            if (sec >= 0 && sec <= 6) g_section = sec;
        } else if (wcscmp(__wargv[i], L"--screenshot-bmp") == 0 && i + 1 < __argc) {
            g_headless_mode = true;
            screenshot_path = __wargv[++i];
        }
    }

    start_background_daemon_if_needed();

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = L"SynapseContinuityFluentWin32";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Synapse Continuity",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        80, 60, 1020, 660,
        NULL, NULL, hInst, NULL);
    ShowWindow(hwnd, screenshot_path ? SW_SHOW : nShow);
    UpdateWindow(hwnd);

    if (screenshot_path) {
        MSG msg;
        DWORD t0 = GetTickCount();
        while (GetTickCount() - t0 < 500U) {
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
    if (g_font_brand) DeleteObject(g_font_brand);
    if (g_font_title) DeleteObject(g_font_title);
    if (g_font_card) DeleteObject(g_font_card);
    if (g_font_ui) DeleteObject(g_font_ui);
    if (g_font_ui_bold) DeleteObject(g_font_ui_bold);
    if (g_font_cap) DeleteObject(g_font_cap);
    if (g_font_mono) DeleteObject(g_font_mono);
    if (g_br_bg) DeleteObject(g_br_bg);
    if (g_br_card) DeleteObject(g_br_card);
    if (g_br_input) DeleteObject(g_br_input);
    return 0;
}

#endif /* _WIN32 */
