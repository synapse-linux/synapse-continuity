// SPDX-License-Identifier: MIT
// First-Party Zero-UAC Native Windows 10/11 User-Scope Graphical Setup for Synapse Continuity
// (SynapseContinuity-<ver>-windows-x86_64-setup.exe).
// Verifies SHA-256 digests of all embedded RT_RCDATA payload resources via sc_sha256 BEFORE
// writing to %LOCALAPPDATA%\Programs\SynapseContinuity, creates Start Menu / Desktop .lnk
// shortcuts via COM IShellLinkW, and registers HKCU Add/Remove Programs metadata.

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
#define COBJMACROS

#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/cross_platform/sc_crypto.h"
#include "setup_payload_manifest.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

#define IDI_APP_ICON 101

#define COL_BG      RGB(0x1a, 0x1b, 0x26)
#define COL_SURFACE RGB(0x13, 0x14, 0x1c)
#define COL_TEXT    RGB(0xa9, 0xb1, 0xd6)

enum {
    ID_EDIT_DIR = 401,
    ID_CHK_STARTMENU,
    ID_CHK_DESKTOP,
    ID_CHK_AUTOSTART,
    ID_CHK_LAUNCH,
    ID_BTN_INSTALL,
    ID_BTN_CANCEL
};

static bool g_lang_it = false;
static HBRUSH g_br_bg = NULL;
static HBRUSH g_br_surface = NULL;
static HFONT g_font_title = NULL;
static HFONT g_font_ui = NULL;
static HFONT g_font_mono = NULL;

static HWND g_edit_dir = NULL;
static HWND g_chk_startmenu = NULL;
static HWND g_chk_desktop = NULL;
static HWND g_chk_autostart = NULL;
static HWND g_chk_launch = NULL;
static HWND g_lbl_status = NULL;
static HWND g_btn_install = NULL;
static int g_exit_code = 0;

static const wchar_t *trw(const wchar_t *en, const wchar_t *it) {
    return g_lang_it ? it : en;
}

static bool mkdir_tree_w(const wchar_t *dir) {
    if (!dir || !dir[0]) return false;
    wchar_t tmp[MAX_PATH];
    wcsncpy(tmp, dir, MAX_PATH - 1);
    tmp[MAX_PATH - 1] = L'\0';
    for (wchar_t *p = tmp; *p; ++p) {
        if (*p == L'/') *p = L'\\';
    }
    size_t len = wcslen(tmp);
    if (len > 3 && tmp[len - 1] == L'\\') tmp[len - 1] = L'\0';
    for (wchar_t *p = tmp + 3; *p; ++p) {
        if (*p == L'\\') {
            *p = L'\0';
            CreateDirectoryW(tmp, NULL);
            *p = L'\\';
        }
    }
    if (!CreateDirectoryW(tmp, NULL)) {
        DWORD err = GetLastError();
        if (err != ERROR_ALREADY_EXISTS) return false;
    }
    return true;
}

static bool create_shell_shortcut(const wchar_t *target_exe, const wchar_t *work_dir,
                                  const wchar_t *lnk_path, const wchar_t *desc) {
    IShellLinkW *psl = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IShellLinkW, (void **)&psl);
    if (FAILED(hr) || !psl) return false;
    IShellLinkW_SetPath(psl, target_exe);
    IShellLinkW_SetWorkingDirectory(psl, work_dir);
    IShellLinkW_SetDescription(psl, desc);
    IShellLinkW_SetIconLocation(psl, target_exe, 0);

    IPersistFile *ppf = NULL;
    hr = IShellLinkW_QueryInterface(psl, &IID_IPersistFile, (void **)&ppf);
    bool ok = false;
    if (SUCCEEDED(hr) && ppf) {
        wchar_t parent[MAX_PATH];
        wcsncpy(parent, lnk_path, MAX_PATH - 1);
        parent[MAX_PATH - 1] = L'\0';
        wchar_t *sl = wcsrchr(parent, L'\\');
        if (sl) {
            *sl = L'\0';
            mkdir_tree_w(parent);
        }
        ok = SUCCEEDED(IPersistFile_Save(ppf, lnk_path, TRUE));
        IPersistFile_Release(ppf);
    }
    IShellLinkW_Release(psl);
    return ok;
}

static void default_install_dir(wchar_t *out, size_t cap) {
    wchar_t local_app[MAX_PATH] = L"";
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH) > 0 && local_app[0]) {
        _snwprintf(out, cap - 1, L"%ls\\Programs\\SynapseContinuity", local_app);
    } else if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, local_app)) && local_app[0]) {
        _snwprintf(out, cap - 1, L"%ls\\Programs\\SynapseContinuity", local_app);
    } else {
        _snwprintf(out, cap - 1, L"C:\\SynapseContinuity");
    }
    out[cap - 1] = L'\0';
}

static void stop_running_continuity_processes(void) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    DWORD self_pid = GetCurrentProcessId();
    bool stopped_any = false;
    PROCESSENTRY32W pe;
    ZeroMemory(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == self_pid) continue;
            if (_wcsicmp(pe.szExeFile, L"synapse-continuity-gui.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"synapse-continuityd.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"synapse-continuity.exe") == 0) {
                HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
                if (hp) {
                    TerminateProcess(hp, 0);
                    WaitForSingleObject(hp, 2000);
                    CloseHandle(hp);
                    stopped_any = true;
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (stopped_any) {
        Sleep(200);
    }
}

static bool perform_user_install(HINSTANCE hInst, const wchar_t *dest_dir,
                                 bool mk_startmenu, bool mk_desktop,
                                 bool enable_autostart, wchar_t *err_out, size_t err_cap) {
    const void *ptrs[SETUP_PAYLOAD_COUNT];
    uint64_t total_bytes = 0U;

    /* Phase 1: Pre-verify 100% of embedded RT_RCDATA resources via SHA-256 BEFORE touching disk */
    for (size_t i = 0; i < SETUP_PAYLOAD_COUNT; ++i) {
        HRSRC hr = FindResourceW(hInst, MAKEINTRESOURCEW(g_setup_payloads[i].res_id), RT_RCDATA);
        if (!hr) {
            _snwprintf(err_out, err_cap - 1, L"Missing embedded resource id=%d", g_setup_payloads[i].res_id);
            return false;
        }
        DWORD sz = SizeofResource(hInst, hr);
        HGLOBAL hg = LoadResource(hInst, hr);
        const void *data = hg ? LockResource(hg) : NULL;
        if (!data || sz != g_setup_payloads[i].expected_size) {
            _snwprintf(err_out, err_cap - 1, L"Size mismatch on %ls", g_setup_payloads[i].rel_name);
            return false;
        }
        uint8_t digest[32];
        sc_sha256(data, (size_t)sz, digest);
        if (memcmp(digest, g_setup_payloads[i].sha256, 32) != 0) {
            _snwprintf(err_out, err_cap - 1, L"SHA-256 integrity failure on %ls", g_setup_payloads[i].rel_name);
            return false;
        }
        ptrs[i] = data;
        total_bytes += sz;
    }

    /* Phase 2: Stop running instances (only after SHA-256 verification passed) and write verified files */
    stop_running_continuity_processes();
    if (!mkdir_tree_w(dest_dir)) {
        _snwprintf(err_out, err_cap - 1, L"Cannot create directory: %ls", dest_dir);
        return false;
    }

    for (size_t i = 0; i < SETUP_PAYLOAD_COUNT; ++i) {
        wchar_t out_file[MAX_PATH];
        _snwprintf(out_file, MAX_PATH - 1, L"%ls\\%ls", dest_dir, g_setup_payloads[i].rel_name);
        out_file[MAX_PATH - 1] = L'\0';
        SetFileAttributesW(out_file, FILE_ATTRIBUTE_NORMAL);
        HANDLE hf = CreateFileW(out_file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf == INVALID_HANDLE_VALUE) {
            _snwprintf(err_out, err_cap - 1, L"Cannot write file: %ls", out_file);
            return false;
        }
        DWORD wr = 0;
        BOOL ok = WriteFile(hf, ptrs[i], g_setup_payloads[i].expected_size, &wr, NULL);
        CloseHandle(hf);
        if (!ok || wr != g_setup_payloads[i].expected_size) {
            _snwprintf(err_out, err_cap - 1, L"Incomplete write on: %ls", out_file);
            return false;
        }
    }

    wchar_t gui_exe[MAX_PATH], daemon_exe[MAX_PATH], uninst_exe[MAX_PATH];
    _snwprintf(gui_exe, MAX_PATH - 1, L"%ls\\synapse-continuity-gui.exe", dest_dir);
    _snwprintf(daemon_exe, MAX_PATH - 1, L"%ls\\synapse-continuityd.exe", dest_dir);
    _snwprintf(uninst_exe, MAX_PATH - 1, L"%ls\\synapse-continuity-uninstall.exe", dest_dir);
    gui_exe[MAX_PATH - 1] = daemon_exe[MAX_PATH - 1] = uninst_exe[MAX_PATH - 1] = L'\0';

    /* Phase 3: Create Start Menu and Desktop shortcuts via COM IShellLinkW */
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (mk_startmenu) {
        wchar_t progs[MAX_PATH] = L"";
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, 0, progs)) && progs[0]) {
            wchar_t lnk[MAX_PATH];
            _snwprintf(lnk, MAX_PATH - 1, L"%ls\\Synapse Continuity.lnk", progs);
            lnk[MAX_PATH - 1] = L'\0';
            create_shell_shortcut(gui_exe, dest_dir, lnk, L"Synapse Continuity Encrypted Cross-Platform Client");
        }
    }
    if (mk_desktop) {
        wchar_t desk[MAX_PATH] = L"";
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, desk)) && desk[0]) {
            wchar_t lnk[MAX_PATH];
            _snwprintf(lnk, MAX_PATH - 1, L"%ls\\Synapse Continuity.lnk", desk);
            lnk[MAX_PATH - 1] = L'\0';
            create_shell_shortcut(gui_exe, dest_dir, lnk, L"Synapse Continuity Encrypted Cross-Platform Client");
        }
    }
    CoUninitialize();

    /* Phase 4: Register User-Scope Windows Uninstall & optional HKCU Autostart */
    HKEY hk = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\SynapseContinuity",
                        0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL) == ERROR_SUCCESS) {
        const wchar_t *disp_name = L"Synapse Continuity";
        const wchar_t *disp_ver = SETUP_VERSION_WSTR;
        const wchar_t *pub = L"Synapse Linux Project";
        const wchar_t *url = L"https://synapse-linux.github.io/continuity/";
        wchar_t uninst_cmd[MAX_PATH + 8];
        _snwprintf(uninst_cmd, MAX_PATH + 7, L"\"%ls\"", uninst_exe);
        uninst_cmd[MAX_PATH + 7] = L'\0';
        DWORD one = 1;
        DWORD kb = (DWORD)((total_bytes + 1023U) / 1024U);

        RegSetValueExW(hk, L"DisplayName", 0, REG_SZ, (const BYTE *)disp_name, (DWORD)((wcslen(disp_name) + 1) * sizeof(wchar_t)));
        RegSetValueExW(hk, L"DisplayVersion", 0, REG_SZ, (const BYTE *)disp_ver, (DWORD)((wcslen(disp_ver) + 1) * sizeof(wchar_t)));
        RegSetValueExW(hk, L"Publisher", 0, REG_SZ, (const BYTE *)pub, (DWORD)((wcslen(pub) + 1) * sizeof(wchar_t)));
        RegSetValueExW(hk, L"URLInfoAbout", 0, REG_SZ, (const BYTE *)url, (DWORD)((wcslen(url) + 1) * sizeof(wchar_t)));
        RegSetValueExW(hk, L"InstallLocation", 0, REG_SZ, (const BYTE *)dest_dir, (DWORD)((wcslen(dest_dir) + 1) * sizeof(wchar_t)));
        RegSetValueExW(hk, L"DisplayIcon", 0, REG_SZ, (const BYTE *)gui_exe, (DWORD)((wcslen(gui_exe) + 1) * sizeof(wchar_t)));
        RegSetValueExW(hk, L"UninstallString", 0, REG_SZ, (const BYTE *)uninst_cmd, (DWORD)((wcslen(uninst_cmd) + 1) * sizeof(wchar_t)));
        RegSetValueExW(hk, L"NoModify", 0, REG_DWORD, (const BYTE *)&one, sizeof(DWORD));
        RegSetValueExW(hk, L"NoRepair", 0, REG_DWORD, (const BYTE *)&one, sizeof(DWORD));
        RegSetValueExW(hk, L"EstimatedSize", 0, REG_DWORD, (const BYTE *)&kb, sizeof(DWORD));
        RegCloseKey(hk);
    }

    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                        0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL) == ERROR_SUCCESS) {
        if (enable_autostart) {
            wchar_t run_cmd[MAX_PATH + 64];
            _snwprintf(run_cmd, MAX_PATH + 63,
                       L"\"%ls\" --bind 0.0.0.0 --tcp-port 52419 --crypto required", daemon_exe);
            run_cmd[MAX_PATH + 63] = L'\0';
            RegSetValueExW(hk, L"SynapseContinuityDaemon", 0, REG_SZ,
                           (const BYTE *)run_cmd, (DWORD)((wcslen(run_cmd) + 1) * sizeof(wchar_t)));
        } else {
            RegDeleteValueW(hk, L"SynapseContinuityDaemon");
        }
        RegCloseKey(hk);
    }

    /* Phase 5 (M09-WIN-02/03): User-scope Explorer context menu & synapse:// URL protocol (zero UAC) */
    {
        const wchar_t *verb_lbl = trw(L"Send with Synapse Continuity...", L"Invia con Synapse Continuity...");
        wchar_t share_cmd[MAX_PATH + 64];
        wchar_t pair_cmd[MAX_PATH + 64];
        wchar_t icon_val[MAX_PATH + 16];
        _snwprintf(share_cmd, MAX_PATH + 63, L"\"%ls\" --share-file \"%%1\"", gui_exe);
        _snwprintf(pair_cmd, MAX_PATH + 63, L"\"%ls\" --pair-uri \"%%1\"", gui_exe);
        _snwprintf(icon_val, MAX_PATH + 15, L"\"%ls\",0", gui_exe);
        share_cmd[MAX_PATH + 63] = pair_cmd[MAX_PATH + 63] = icon_val[MAX_PATH + 15] = L'\0';

        static const wchar_t *const shell_keys[2] = {
            L"Software\\Classes\\*\\shell\\SynapseContinuity",
            L"Software\\Classes\\Directory\\shell\\SynapseContinuity"
        };
        for (int i = 0; i < 2; ++i) {
            HKEY sk = NULL;
            if (RegCreateKeyExW(HKEY_CURRENT_USER, shell_keys[i], 0, NULL, 0, KEY_SET_VALUE, NULL, &sk, NULL) == ERROR_SUCCESS) {
                RegSetValueExW(sk, NULL, 0, REG_SZ, (const BYTE *)verb_lbl, (DWORD)((wcslen(verb_lbl) + 1) * sizeof(wchar_t)));
                RegSetValueExW(sk, L"Icon", 0, REG_SZ, (const BYTE *)gui_exe, (DWORD)((wcslen(gui_exe) + 1) * sizeof(wchar_t)));
                HKEY ck = NULL;
                if (RegCreateKeyExW(sk, L"command", 0, NULL, 0, KEY_SET_VALUE, NULL, &ck, NULL) == ERROR_SUCCESS) {
                    RegSetValueExW(ck, NULL, 0, REG_SZ, (const BYTE *)share_cmd, (DWORD)((wcslen(share_cmd) + 1) * sizeof(wchar_t)));
                    RegCloseKey(ck);
                }
                RegCloseKey(sk);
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
            }
            RegCloseKey(pk);
        }
    }
    return true;
}

static LRESULT CALLBACK setup_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

        HWND h_title = CreateWindowExW(
            0, L"STATIC",
            trw(L"Synapse Continuity — User-Scope Setup (Zero Admin / UAC)",
                L"Synapse Continuity — Installazione Utente (Zero UAC)"),
            WS_CHILD | WS_VISIBLE, 24, 20, 620, 28, hwnd, NULL, NULL, NULL);
        SendMessageW(h_title, WM_SETFONT, (WPARAM)g_font_title, TRUE);

        HWND h_sub = CreateWindowExW(
            0, L"STATIC",
            trw(L"Installs zero-DLL SYC4 encrypted Continuity client (v" SETUP_VERSION_WSTR L", MIT License) into your Windows profile.",
                L"Installa il client Continuity cifrato SYC4 zero-DLL (v" SETUP_VERSION_WSTR L", Licenza MIT) nel tuo profilo Windows."),
            WS_CHILD | WS_VISIBLE, 24, 54, 620, 38, hwnd, NULL, NULL, NULL);
        SendMessageW(h_sub, WM_SETFONT, (WPARAM)g_font_ui, TRUE);

        HWND h_dir_lbl = CreateWindowExW(
            0, L"STATIC",
            trw(L"Destination folder (User Scope):", L"Cartella di installazione (Profilo Utente):"),
            WS_CHILD | WS_VISIBLE, 24, 102, 420, 20, hwnd, NULL, NULL, NULL);
        SendMessageW(h_dir_lbl, WM_SETFONT, (WPARAM)g_font_ui, TRUE);

        wchar_t def_dir[MAX_PATH];
        default_install_dir(def_dir, MAX_PATH);
        g_edit_dir = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", def_dir,
                                     WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                     24, 126, 616, 28, hwnd, (HMENU)ID_EDIT_DIR, NULL, NULL);
        SendMessageW(g_edit_dir, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        g_chk_startmenu = CreateWindowExW(
            0, L"BUTTON",
            trw(L"Create Windows Start Menu shortcut", L"Crea collegamento nel Menu Start di Windows"),
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 24, 170, 580, 24, hwnd, (HMENU)ID_CHK_STARTMENU, NULL, NULL);
        SendMessageW(g_chk_startmenu, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        SendMessageW(g_chk_startmenu, BM_SETCHECK, BST_CHECKED, 0);

        g_chk_desktop = CreateWindowExW(
            0, L"BUTTON",
            trw(L"Create Desktop shortcut", L"Crea collegamento sul Desktop"),
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 24, 200, 580, 24, hwnd, (HMENU)ID_CHK_DESKTOP, NULL, NULL);
        SendMessageW(g_chk_desktop, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        SendMessageW(g_chk_desktop, BM_SETCHECK, BST_CHECKED, 0);

        g_chk_autostart = CreateWindowExW(
            0, L"BUTTON",
            trw(L"Start encrypted peer listener (synapse-continuityd, TCP 52419) at login",
                L"Avvia servizio cifrato in background (synapse-continuityd, TCP 52419) al login"),
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 24, 230, 610, 24, hwnd, (HMENU)ID_CHK_AUTOSTART, NULL, NULL);
        SendMessageW(g_chk_autostart, WM_SETFONT, (WPARAM)g_font_ui, TRUE);

        g_chk_launch = CreateWindowExW(
            0, L"BUTTON",
            trw(L"Launch Synapse Continuity when setup completes",
                L"Avvia Synapse Continuity al termine dell'installazione"),
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 24, 260, 580, 24, hwnd, (HMENU)ID_CHK_LAUNCH, NULL, NULL);
        SendMessageW(g_chk_launch, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        SendMessageW(g_chk_launch, BM_SETCHECK, BST_CHECKED, 0);

        g_lbl_status = CreateWindowExW(
            0, L"STATIC",
            trw(L"Ready — SHA-256 verification enforced prior to file extraction.",
                L"Pronto — verifica integrità SHA-256 attiva prima dell'estrazione."),
            WS_CHILD | WS_VISIBLE, 24, 302, 616, 22, hwnd, NULL, NULL, NULL);
        SendMessageW(g_lbl_status, WM_SETFONT, (WPARAM)g_font_mono, TRUE);

        g_btn_install = CreateWindowExW(
            0, L"BUTTON", trw(L"Install Now", L"Installa Ora"),
            WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 380, 340, 140, 36,
            hwnd, (HMENU)ID_BTN_INSTALL, NULL, NULL);
        SendMessageW(g_btn_install, WM_SETFONT, (WPARAM)g_font_ui, TRUE);

        HWND b_cancel = CreateWindowExW(
            0, L"BUTTON", trw(L"Cancel", L"Annulla"),
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 530, 340, 110, 36,
            hwnd, (HMENU)ID_BTN_CANCEL, NULL, NULL);
        SendMessageW(b_cancel, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        return 0;
    }

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, COL_TEXT);
        SetBkColor(hdc, msg == WM_CTLCOLOREDIT ? COL_SURFACE : COL_BG);
        return (LRESULT)(msg == WM_CTLCOLOREDIT ? g_br_surface : g_br_bg);
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == ID_BTN_CANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == ID_BTN_INSTALL) {
            wchar_t dir[MAX_PATH] = L"";
            wchar_t err[256] = L"";
            GetWindowTextW(g_edit_dir, dir, MAX_PATH);
            bool mk_sm = (SendMessageW(g_chk_startmenu, BM_GETCHECK, 0, 0) == BST_CHECKED);
            bool mk_dt = (SendMessageW(g_chk_desktop, BM_GETCHECK, 0, 0) == BST_CHECKED);
            bool auto_st = (SendMessageW(g_chk_autostart, BM_GETCHECK, 0, 0) == BST_CHECKED);
            bool do_launch = (SendMessageW(g_chk_launch, BM_GETCHECK, 0, 0) == BST_CHECKED);

            EnableWindow(g_btn_install, FALSE);
            SetWindowTextW(g_lbl_status, trw(L"Verifying SHA-256 & installing...", L"Verifica SHA-256 e installazione..."));
            UpdateWindow(hwnd);

            if (perform_user_install(GetModuleHandleW(NULL), dir, mk_sm, mk_dt, auto_st, err, 256)) {
                SetWindowTextW(g_lbl_status, trw(L"Installation complete!", L"Installazione completata!"));
                if (do_launch) {
                    wchar_t gui_exe[MAX_PATH];
                    _snwprintf(gui_exe, MAX_PATH - 1, L"%ls\\synapse-continuity-gui.exe", dir);
                    gui_exe[MAX_PATH - 1] = L'\0';
                    ShellExecuteW(NULL, L"open", gui_exe, NULL, dir, SW_SHOWNORMAL);
                }
                MessageBoxW(hwnd,
                            trw(L"Synapse Continuity was verified (SHA-256) and installed successfully.",
                                L"Synapse Continuity è stato verificato (SHA-256) e installato correttamente."),
                            L"Synapse Continuity Setup", MB_ICONINFORMATION | MB_OK);
                DestroyWindow(hwnd);
            } else {
                EnableWindow(g_btn_install, TRUE);
                SetWindowTextW(g_lbl_status, err);
                MessageBoxW(hwnd, err, L"Synapse Continuity Setup — Error", MB_ICONERROR | MB_OK);
            }
            return 0;
        }
        break;
    }

    case WM_DESTROY:
        PostQuitMessage(g_exit_code);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, PWSTR lpCmd, int nShow) {
    (void)hPrev;
    (void)lpCmd;

    g_lang_it = ((GetUserDefaultUILanguage() & 0x3ffU) == LANG_ITALIAN);
    bool silent = false;
    bool autostart = false;
    wchar_t custom_dir[MAX_PATH] = L"";
    default_install_dir(custom_dir, MAX_PATH);

    for (int i = 1; i < __argc; ++i) {
        if (!__wargv) break;
        if (wcscmp(__wargv[i], L"--silent") == 0 || wcscmp(__wargv[i], L"/S") == 0) {
            silent = true;
        } else if (wcscmp(__wargv[i], L"--autostart") == 0) {
            autostart = true;
        } else if (wcscmp(__wargv[i], L"--dir") == 0 && i + 1 < __argc) {
            wcsncpy(custom_dir, __wargv[++i], MAX_PATH - 1);
            custom_dir[MAX_PATH - 1] = L'\0';
        } else if (wcscmp(__wargv[i], L"--lang") == 0 && i + 1 < __argc) {
            ++i;
            g_lang_it = (wcscmp(__wargv[i], L"it") == 0 || wcscmp(__wargv[i], L"it_IT") == 0);
        }
    }

    if (silent) {
        wchar_t err[256] = L"";
        bool ok = perform_user_install(hInst, custom_dir, true, false, autostart, err, 256);
        return ok ? 0 : 1;
    }

    g_br_bg = CreateSolidBrush(COL_BG);
    g_br_surface = CreateSolidBrush(COL_SURFACE);
    g_font_title = CreateFontW(-18, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_font_ui = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_font_mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              FIXED_PITCH | FF_MODERN, L"Cascadia Mono");

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = setup_wnd_proc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = g_br_bg;
    wc.lpszClassName = L"SynapseContinuitySetupClass";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Synapse Continuity Setup",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        120, 100, 680, 435,
        NULL, NULL, hInst, NULL);
    ShowWindow(hwnd, nShow);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DeleteObject(g_font_title);
    DeleteObject(g_font_ui);
    DeleteObject(g_font_mono);
    DeleteObject(g_br_bg);
    DeleteObject(g_br_surface);
    return g_exit_code;
}

#endif /* _WIN32 */
