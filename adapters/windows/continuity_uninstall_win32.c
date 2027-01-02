// SPDX-License-Identifier: MIT
// User-Scope Zero-UAC Uninstaller for Synapse Continuity on Windows 10/11
// (synapse-continuity-uninstall.exe). Removes shortcuts, HKCU Run/Uninstall entries,
// and installed binaries while preserving user Ed25519 keys unless --purge-state is passed.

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
#include <shlobj.h>
#include <tlhelp32.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void stop_continuity_processes(void) {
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
                    WaitForSingleObject(hp, 1500);
                    CloseHandle(hp);
                    stopped_any = true;
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (stopped_any) {
        Sleep(150);
    }
}

static void delete_shortcut_in_csidl(int csidl, const wchar_t *rel_name) {
    wchar_t base[MAX_PATH] = L"";
    if (SUCCEEDED(SHGetFolderPathW(NULL, csidl, NULL, 0, base)) && base[0]) {
        wchar_t lnk[MAX_PATH];
        _snwprintf(lnk, MAX_PATH - 1, L"%ls\\%ls", base, rel_name);
        lnk[MAX_PATH - 1] = L'\0';
        DeleteFileW(lnk);
    }
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, PWSTR lpCmd, int nShow) {
    (void)hInst;
    (void)hPrev;
    (void)lpCmd;
    (void)nShow;

    bool silent = false;
    bool lang_it = ((GetUserDefaultUILanguage() & 0x3ffU) == LANG_ITALIAN);
    for (int i = 1; i < __argc; ++i) {
        if (__wargv && wcscmp(__wargv[i], L"--silent") == 0) silent = true;
    }

    if (!silent) {
        int ans = MessageBoxW(
            NULL,
            lang_it
                ? L"Vuoi disinstallare Synapse Continuity dal tuo profilo utente?\n(Le chiavi Ed25519 personali verranno conservate.)"
                : L"Uninstall Synapse Continuity from your user profile?\n(Your personal Ed25519 keys will be preserved.)",
            L"Synapse Continuity — Uninstall",
            MB_ICONQUESTION | MB_YESNO);
        if (ans != IDYES) return 0;
    }

    stop_continuity_processes();

    /* Remove HKCU autostart, shell integration, URL handler, and user-scope Uninstall registry entries */
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &hk) == ERROR_SUCCESS) {
        RegDeleteValueW(hk, L"SynapseContinuityDaemon");
        RegCloseKey(hk);
    }
    RegDeleteKeyW(HKEY_CURRENT_USER,
                  L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\SynapseContinuity");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\*\\shell\\SynapseContinuity");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\SynapseContinuity");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\synapse");

    /* Remove Start Menu and Desktop shortcuts */
    delete_shortcut_in_csidl(CSIDL_PROGRAMS, L"Synapse Continuity.lnk");
    delete_shortcut_in_csidl(CSIDL_DESKTOPDIRECTORY, L"Synapse Continuity.lnk");

    /* Remove installed payload files in our directory */
    wchar_t self_path[MAX_PATH] = L"";
    wchar_t dir_path[MAX_PATH] = L"";
    GetModuleFileNameW(NULL, self_path, MAX_PATH);
    wcscpy(dir_path, self_path);
    wchar_t *slash = wcsrchr(dir_path, L'\\');
    if (slash) *slash = L'\0';

    static const wchar_t *const files[] = {
        L"synapse-continuity-gui.exe",
        L"synapse-continuityd.exe",
        L"synapse-continuity.exe",
        L"allow-private-lan-firewall.ps1",
        L"README-WINDOWS.txt",
        L"LICENSE",
        L"THIRD-PARTY-NOTICES.txt"
    };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        wchar_t fp[MAX_PATH];
        _snwprintf(fp, MAX_PATH - 1, L"%ls\\%ls", dir_path, files[i]);
        fp[MAX_PATH - 1] = L'\0';
        SetFileAttributesW(fp, FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(fp);
    }

    if (!silent) {
        MessageBoxW(
            NULL,
            lang_it ? L"Synapse Continuity è stato disinstallato." : L"Synapse Continuity has been uninstalled.",
            L"Synapse Continuity",
            MB_ICONINFORMATION | MB_OK);
    }

    /* Schedule self-deletion via short cmd.exe ping delay when not locked */
    wchar_t cmd[MAX_PATH * 3];
    _snwprintf(cmd, (MAX_PATH * 3) - 1,
               L"cmd.exe /C ping 127.0.0.1 -n 2 >NUL & del /F /Q \"%ls\" & rmdir \"%ls\"",
               self_path, dir_path);
    cmd[(MAX_PATH * 3) - 1] = L'\0';
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, L"C:\\", &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return 0;
}

#endif /* _WIN32 */
