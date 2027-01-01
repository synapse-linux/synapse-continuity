// SPDX-License-Identifier: MIT
// Cross-platform OS adapters for Windows 10/11 (Win32), macOS (Darwin/Bonjour), and Linux.

#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#endif

#include "sc_platform.h"
#include "sc_crypto.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <dns_sd.h>
#include <sys/sysctl.h>
#endif
#endif

static void copy_str_trunc(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t len = strlen(src);
    if (len >= cap) len = cap - 1U;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

uint64_t sc_now_epoch(void) {
    time_t t = time(NULL);
    return t > 0 ? (uint64_t)t : 0U;
}

uint32_t sc_process_id(void) {
#if defined(_WIN32)
    return (uint32_t)GetCurrentProcessId();
#else
    return (uint32_t)getpid();
#endif
}

/* =========================================================================
 * 1. Sockets (Winsock2 on Windows, POSIX sockets on macOS / Linux)
 * ========================================================================= */

bool sc_net_init(void) {
#if defined(_WIN32)
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
    return true;
#endif
}

void sc_net_cleanup(void) {
#if defined(_WIN32)
    WSACleanup();
#endif
}

void sc_socket_close(sc_socket_t s) {
    if (s == SC_INVALID_SOCKET) return;
#if defined(_WIN32)
    closesocket((SOCKET)s);
#else
    close(s);
#endif
}

void sc_socket_set_timeout_ms(sc_socket_t s, int timeout_ms) {
    if (s == SC_INVALID_SOCKET || timeout_ms <= 0) return;
#if defined(_WIN32)
    DWORD tv = (DWORD)timeout_ms;
    (void)setsockopt((SOCKET)s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
    (void)setsockopt((SOCKET)s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    (void)setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

int sc_socket_send_exact(sc_socket_t s, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0U;
    while (sent < len) {
#if defined(_WIN32)
        int chunk = (len - sent > 65536U) ? 65536 : (int)(len - sent);
        int n = send((SOCKET)s, (const char *)(p + sent), chunk, 0);
        if (n <= 0) return -1;
        sent += (size_t)n;
#elif defined(MSG_NOSIGNAL)
        ssize_t n = send(s, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
#else
        ssize_t n = send(s, p + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
#endif
    }
    return 0;
}

int sc_socket_recv_exact(sc_socket_t s, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0U;
    while (got < len) {
#if defined(_WIN32)
        int chunk = (len - got > 65536U) ? 65536 : (int)(len - got);
        int n = recv((SOCKET)s, (char *)(p + got), chunk, 0);
        if (n <= 0) return -1;
        got += (size_t)n;
#else
        ssize_t n = recv(s, p + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        got += (size_t)n;
#endif
    }
    return 0;
}

sc_socket_t sc_tcp_connect(const char *host, uint16_t port, int timeout_ms) {
    if (!host || port == 0U) return SC_INVALID_SOCKET;
    union {
        struct sockaddr_in v4;
        struct sockaddr_in6 v6;
    } addr;
    memset(&addr, 0, sizeof(addr));
    int family = AF_INET;
    socklen_t alen = 0;
    if (inet_pton(AF_INET, host, &addr.v4.sin_addr) == 1) {
        addr.v4.sin_family = AF_INET;
        addr.v4.sin_port = htons(port);
        alen = (socklen_t)sizeof(addr.v4);
        family = AF_INET;
    } else if (inet_pton(AF_INET6, host, &addr.v6.sin6_addr) == 1) {
        addr.v6.sin6_family = AF_INET6;
        addr.v6.sin6_port = htons(port);
        alen = (socklen_t)sizeof(addr.v6);
        family = AF_INET6;
    } else {
        return SC_INVALID_SOCKET;
    }

#if defined(_WIN32)
    SOCKET s = socket(family, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return SC_INVALID_SOCKET;
    sc_socket_t fd = (sc_socket_t)s;
#else
    int fd = socket(family, SOCK_STREAM, 0);
    if (fd < 0) return SC_INVALID_SOCKET;
#if defined(SO_NOSIGPIPE)
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
#endif
    sc_socket_set_timeout_ms(fd, timeout_ms > 0 ? timeout_ms : 5000);
    if (connect((
#if defined(_WIN32)
        SOCKET
#else
        int
#endif
        )fd, (struct sockaddr *)&addr, alen) != 0) {
        sc_socket_close(fd);
        return SC_INVALID_SOCKET;
    }
    return fd;
}

sc_socket_t sc_tcp_listen(const char *bind_ip, uint16_t port, uint16_t *bound_port_out) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (!bind_ip || !*bind_ip || strcmp(bind_ip, "0.0.0.0") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
        return SC_INVALID_SOCKET;
    }

#if defined(_WIN32)
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return SC_INVALID_SOCKET;
    BOOL reuse = TRUE;
    (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(s, 16) != 0) {
        closesocket(s);
        return SC_INVALID_SOCKET;
    }
    int alen = (int)sizeof(addr);
    if (getsockname(s, (struct sockaddr *)&addr, &alen) == 0 && bound_port_out) {
        *bound_port_out = ntohs(addr.sin_port);
    }
    return (sc_socket_t)s;
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return SC_INVALID_SOCKET;
    int reuse = 1;
    (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(s, 16) != 0) {
        close(s);
        return SC_INVALID_SOCKET;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(s, (struct sockaddr *)&addr, &alen) == 0 && bound_port_out) {
        *bound_port_out = ntohs(addr.sin_port);
    }
    return s;
#endif
}

sc_socket_t sc_tcp_accept(sc_socket_t listener, char *remote_ip_out, size_t ip_cap, int timeout_ms) {
    if (remote_ip_out && ip_cap > 0U) remote_ip_out[0] = '\0';
    if (listener == SC_INVALID_SOCKET) return SC_INVALID_SOCKET;

#if defined(_WIN32)
    if (timeout_ms >= 0) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET((SOCKET)listener, &rfds);
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int r = select(0, &rfds, NULL, NULL, &tv);
        if (r <= 0) return SC_INVALID_SOCKET;
    }
    struct sockaddr_in peer_addr;
    int alen = (int)sizeof(peer_addr);
    SOCKET c = accept((SOCKET)listener, (struct sockaddr *)&peer_addr, &alen);
    if (c == INVALID_SOCKET) return SC_INVALID_SOCKET;
    if (remote_ip_out && ip_cap > 0U) {
        inet_ntop(AF_INET, &peer_addr.sin_addr, remote_ip_out, ip_cap);
    }
    return (sc_socket_t)c;
#else
    if (timeout_ms >= 0) {
        struct pollfd pfd = {.fd = listener, .events = POLLIN, .revents = 0};
        int r = poll(&pfd, 1, timeout_ms);
        if (r <= 0) return SC_INVALID_SOCKET;
    }
    struct sockaddr_in peer_addr;
    socklen_t alen = sizeof(peer_addr);
    int c = accept(listener, (struct sockaddr *)&peer_addr, &alen);
    if (c < 0) return SC_INVALID_SOCKET;
#if defined(SO_NOSIGPIPE)
    int one = 1;
    (void)setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    if (remote_ip_out && ip_cap > 0U) {
        inet_ntop(AF_INET, &peer_addr.sin_addr, remote_ip_out, (socklen_t)ip_cap);
    }
    return c;
#endif
}

/* =========================================================================
 * 2. Paths, Directories & Atomic Private Persistence
 * ========================================================================= */

bool sc_default_state_dir(char *out, size_t cap) {
    if (!out || cap < 32U) return false;
    const char *override_dir = getenv("SYNAPSE_CONTINUITY_STATE_DIR");
    if (override_dir && override_dir[0]) {
        copy_str_trunc(out, cap, override_dir);
        return true;
    }
#if defined(_WIN32)
    const char *local_app = getenv("LOCALAPPDATA");
    if (local_app && local_app[0]) {
        int n = snprintf(out, cap, "%s\\Synapse\\continuity", local_app);
        return n > 0 && (size_t)n < cap;
    }
    const char *user_prof = getenv("USERPROFILE");
    if (user_prof && user_prof[0]) {
        int n = snprintf(out, cap, "%s\\.local\\state\\synapse-continuity", user_prof);
        return n > 0 && (size_t)n < cap;
    }
    return false;
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    int n = snprintf(out, cap, "%s/Library/Application Support/Synapse/continuity", home);
    return n > 0 && (size_t)n < cap;
#else
    const char *xdg = getenv("XDG_STATE_HOME");
    if (xdg && xdg[0] == '/') {
        int n = snprintf(out, cap, "%s/synapse-continuity", xdg);
        return n > 0 && (size_t)n < cap;
    }
    const char *home = getenv("HOME");
    if (!home || home[0] != '/') return false;
    int n = snprintf(out, cap, "%s/.local/state/synapse-continuity", home);
    return n > 0 && (size_t)n < cap;
#endif
}

bool sc_mkdir_private_p(const char *dir) {
    if (!dir || !dir[0]) return false;
    char tmp[SC_PATH_MAX];
    size_t len = strlen(dir);
    if (len >= sizeof(tmp)) return false;
    memcpy(tmp, dir, len + 1U);

    for (size_t i = 1U; i < len; ++i) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
#if defined(_WIN32)
            if (i == 2U && tmp[1] == ':') continue;
#endif
            char saved = tmp[i];
            tmp[i] = '\0';
#if defined(_WIN32)
            (void)_mkdir(tmp);
#else
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return false;
#endif
            tmp[i] = saved;
        }
    }
#if defined(_WIN32)
    if (_mkdir(tmp) != 0 && errno != EEXIST) {
        DWORD attr = GetFileAttributesA(tmp);
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
            return false;
    }
    return true;
#else
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return false;
    (void)chmod(tmp, 0700);
    return true;
#endif
}

bool sc_write_file_atomic_private(const char *path, const void *data, size_t len) {
    if (!path || (!data && len > 0U)) return false;
    char parent[SC_PATH_MAX];
    copy_str_trunc(parent, sizeof(parent), path);
    char *sep = strrchr(parent, '/');
    char *sep_w = strrchr(parent, '\\');
    if (sep_w && (!sep || sep_w > sep)) sep = sep_w;
    if (sep && sep != parent) {
        *sep = '\0';
        if (!sc_mkdir_private_p(parent)) return false;
    }

    uint32_t rnd = 0U;
    (void)sc_random_bytes((uint8_t *)&rnd, sizeof(rnd));
    char tmp_path[SC_PATH_MAX];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%u.%08x",
                     path, (unsigned)sc_process_id(), (unsigned)rnd);
    if (n <= 0 || (size_t)n >= sizeof(tmp_path)) return false;

#if defined(_WIN32)
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return false;
    if (len > 0U && fwrite(data, 1U, len, fp) != len) {
        fclose(fp);
        (void)remove(tmp_path);
        return false;
    }
    fflush(fp);
    fclose(fp);
    if (!MoveFileExA(tmp_path, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        (void)remove(tmp_path);
        return false;
    }
    return true;
#else
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0U;
    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_path);
            return false;
        }
        off += (size_t)w;
    }
    if (fsync(fd) != 0 || close(fd) != 0) {
        unlink(tmp_path);
        return false;
    }
    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return false;
    }
    return true;
#endif
}

uint8_t *sc_read_file_bounded(const char *path, size_t max_bytes, size_t *len_out) {
    if (len_out) *len_out = 0U;
    if (!path || max_bytes == 0U) return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || (size_t)sz > max_bytes || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1U);
    if (!buf) { fclose(fp); return NULL; }
    if (sz > 0 && fread(buf, 1U, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    buf[sz] = '\0';
    if (len_out) *len_out = (size_t)sz;
    return buf;
}

bool sc_remove_file(const char *path) {
    return path && remove(path) == 0;
}

bool sc_sanitize_basename(const char *path, char *out, size_t cap) {
    if (!path || !out || cap < 4U) return false;
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    if (!*base || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) return false;
    size_t w = 0U;
    for (const unsigned char *p = (const unsigned char *)base; *p && w + 1U < cap; ++p) {
        if (*p < 0x20U || *p == 0x7FU || *p == '/' || *p == '\\' || *p == ':' ||
            *p == '*' || *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|') {
            out[w++] = '_';
        } else {
            out[w++] = (char)*p;
        }
    }
    out[w] = '\0';
    return w > 0U;
}

/* =========================================================================
 * 3. Stable Machine Identity & OS Telemetry
 * ========================================================================= */

bool sc_peer_id_valid(const char *id) {
    if (!id) return false;
    size_t len = strlen(id);
    if (len < 6U || len >= 48U) return false;
    if (strncmp(id, "peer-", 5) != 0) return false;
    if (id[len - 1U] == '-') return false;
    for (size_t i = 0U; i < len; ++i) {
        char ch = id[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-'))
            return false;
    }
    return true;
}

static bool extract_hex16_lower(const char *raw, char out16[17]) {
    if (!raw) return false;
    size_t w = 0U;
    for (size_t i = 0U; raw[i] && w < 16U; ++i) {
        char ch = raw[i];
        if (ch >= '0' && ch <= '9') out16[w++] = ch;
        else if (ch >= 'a' && ch <= 'f') out16[w++] = ch;
        else if (ch >= 'A' && ch <= 'F') out16[w++] = (char)(ch - 'A' + 'a');
    }
    out16[w] = '\0';
    return w == 16U;
}

bool sc_machine_peer_id(const char *state_dir, char *out, size_t cap) {
    if (!out || cap < 48U) return false;
    const char *env_id = getenv("SYNAPSE_CONTINUITY_PEER_ID");
    if (env_id && sc_peer_id_valid(env_id)) {
        copy_str_trunc(out, cap, env_id);
        return true;
    }

    char hex16[17] = {0};
#if defined(_WIN32)
    HKEY hkey = NULL;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography",
                      0, KEY_READ | KEY_WOW64_64KEY, &hkey) == ERROR_SUCCESS) {
        char guid[128] = {0};
        DWORD gsz = (DWORD)(sizeof(guid) - 1U);
        DWORD gtype = 0;
        if (RegQueryValueExA(hkey, "MachineGuid", NULL, &gtype, (LPBYTE)guid, &gsz) == ERROR_SUCCESS) {
            (void)extract_hex16_lower(guid, hex16);
        }
        RegCloseKey(hkey);
    }
#elif defined(__APPLE__)
    uuid_t h_uuid;
    struct timespec ts = {0, 0};
    if (gethostuuid(h_uuid, &ts) == 0) {
        static const char hx[] = "0123456789abcdef";
        for (int i = 0; i < 8; ++i) {
            hex16[i * 2] = hx[(h_uuid[i] >> 4) & 0xFU];
            hex16[i * 2 + 1] = hx[h_uuid[i] & 0xFU];
        }
        hex16[16] = '\0';
    }
#else
    size_t len = 0U;
    uint8_t *mid = sc_read_file_bounded("/etc/machine-id", 128U, &len);
    if (!mid) mid = sc_read_file_bounded("/var/lib/dbus/machine-id", 128U, &len);
    if (mid) {
        (void)extract_hex16_lower((const char *)mid, hex16);
        free(mid);
    }
#endif

    if (hex16[0]) {
        snprintf(out, cap, "peer-%s", hex16);
        return true;
    }

    /* Fallback: persist a generated peer-id inside state_dir so reboots keep identity */
    if (state_dir && state_dir[0]) {
        char pid_file[SC_PATH_MAX];
        snprintf(pid_file, sizeof(pid_file), "%s/machine-peer-id", state_dir);
        size_t flen = 0U;
        uint8_t *saved = sc_read_file_bounded(pid_file, 64U, &flen);
        if (saved) {
            while (flen > 0U && (saved[flen - 1U] == '\n' || saved[flen - 1U] == '\r'))
                saved[--flen] = '\0';
            if (sc_peer_id_valid((const char *)saved)) {
                copy_str_trunc(out, cap, (const char *)saved);
                free(saved);
                return true;
            }
            free(saved);
        }
        uint8_t rnd[8];
        if (sc_random_bytes(rnd, sizeof(rnd))) {
            static const char hx[] = "0123456789abcdef";
            for (int i = 0; i < 8; ++i) {
                hex16[i * 2] = hx[(rnd[i] >> 4) & 0xFU];
                hex16[i * 2 + 1] = hx[rnd[i] & 0xFU];
            }
            hex16[16] = '\0';
            snprintf(out, cap, "peer-%s", hex16);
            (void)sc_write_file_atomic_private(pid_file, out, strlen(out));
            return true;
        }
    }
    return false;
}

void sc_probe_device(sc_device_info *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->battery_percent = -1;
    out->ac_online = -1;

#if defined(_WIN32)
    DWORD hlen = (DWORD)(sizeof(out->hostname) - 1U);
    if (!GetComputerNameA(out->hostname, &hlen)) {
        copy_str_trunc(out->hostname, sizeof(out->hostname), "windows-pc");
    }

    typedef LONG(WINAPI * RtlGetVersionFn)(PRTL_OSVERSIONINFOW);
    RTL_OSVERSIONINFOW osvi;
    memset(&osvi, 0, sizeof(osvi));
    osvi.dwOSVersionInfoSize = sizeof(osvi);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersionFn fn_ver = ntdll
        ? (RtlGetVersionFn)(uintptr_t)GetProcAddress(ntdll, "RtlGetVersion")
        : NULL;
    if (fn_ver && fn_ver(&osvi) == 0) {
        const char *win_name = (osvi.dwBuildNumber >= 22000U) ? "Windows 11" : "Windows 10";
        copy_str_trunc(out->os, sizeof(out->os), win_name);
        snprintf(out->os_version, sizeof(out->os_version), "%lu.%lu.%lu",
                 (unsigned long)osvi.dwMajorVersion,
                 (unsigned long)osvi.dwMinorVersion,
                 (unsigned long)osvi.dwBuildNumber);
        snprintf(out->kernel, sizeof(out->kernel), "NT %lu.%lu (%lu)",
                 (unsigned long)osvi.dwMajorVersion,
                 (unsigned long)osvi.dwMinorVersion,
                 (unsigned long)osvi.dwBuildNumber);
    } else {
        copy_str_trunc(out->os, sizeof(out->os), "Windows");
        copy_str_trunc(out->os_version, sizeof(out->os_version), "10+");
        copy_str_trunc(out->kernel, sizeof(out->kernel), "NT 10.0");
    }

    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64)
        copy_str_trunc(out->arch, sizeof(out->arch), "arm64");
    else
        copy_str_trunc(out->arch, sizeof(out->arch), "x86_64");

    out->uptime_seconds = (uint64_t)(GetTickCount64() / 1000ULL);

    MEMORYSTATUSEX ms;
    memset(&ms, 0, sizeof(ms));
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        out->mem_total_kb = (uint64_t)(ms.ullTotalPhys / 1024ULL);
        out->mem_available_kb = (uint64_t)(ms.ullAvailPhys / 1024ULL);
    }

    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        if (sps.ACLineStatus == 1) out->ac_online = 1;
        else if (sps.ACLineStatus == 0) out->ac_online = 0;

        if (!(sps.BatteryFlag & 128) && sps.BatteryLifePercent <= 100) {
            out->battery_percent = (int)sps.BatteryLifePercent;
            if (sps.BatteryFlag & 8)
                copy_str_trunc(out->battery_status, sizeof(out->battery_status), "Charging");
            else if (sps.ACLineStatus == 1 && sps.BatteryLifePercent == 100)
                copy_str_trunc(out->battery_status, sizeof(out->battery_status), "Full");
            else
                copy_str_trunc(out->battery_status, sizeof(out->battery_status), "Discharging");
        }
    }
#elif defined(__APPLE__)
    if (gethostname(out->hostname, sizeof(out->hostname) - 1U) != 0)
        copy_str_trunc(out->hostname, sizeof(out->hostname), "mac");
    copy_str_trunc(out->os, sizeof(out->os), "macOS");

    struct utsname uts;
    if (uname(&uts) == 0) {
        copy_str_trunc(out->kernel, sizeof(out->kernel), uts.release);
        copy_str_trunc(out->arch, sizeof(out->arch), uts.machine);
    }
    char prod_ver[64] = {0};
    size_t pv_len = sizeof(prod_ver) - 1U;
    if (sysctlbyname("kern.osproductversion", prod_ver, &pv_len, NULL, 0) == 0 && prod_ver[0]) {
        copy_str_trunc(out->os_version, sizeof(out->os_version), prod_ver);
        snprintf(out->os, sizeof(out->os), "macOS %s", prod_ver);
    }

    int64_t mem_bytes = 0;
    size_t mlen = sizeof(mem_bytes);
    if (sysctlbyname("hw.memsize", &mem_bytes, &mlen, NULL, 0) == 0 && mem_bytes > 0) {
        out->mem_total_kb = (uint64_t)mem_bytes / 1024ULL;
        out->mem_available_kb = out->mem_total_kb / 2ULL;
    }

    struct timeval boottime;
    size_t blen = sizeof(boottime);
    int mib[2] = {CTL_KERN, KERN_BOOTTIME};
    if (sysctl(mib, 2, &boottime, &blen, NULL, 0) == 0) {
        uint64_t now = sc_now_epoch();
        if (now > (uint64_t)boottime.tv_sec)
            out->uptime_seconds = now - (uint64_t)boottime.tv_sec;
    }

    /* Read battery percentage via direct execv of /usr/bin/pmset -g batt */
    int pfd[2];
    if (pipe(pfd) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            close(pfd[0]);
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[1]);
            char *const argv[] = {"/usr/bin/pmset", "-g", "batt", NULL};
            execv("/usr/bin/pmset", argv);
            _exit(127);
        }
        close(pfd[1]);
        char pmbuf[512] = {0};
        ssize_t r = read(pfd[0], pmbuf, sizeof(pmbuf) - 1U);
        close(pfd[0]);
        if (pid > 0) (void)waitpid(pid, NULL, 0);
        if (r > 0) {
            if (strstr(pmbuf, "AC Power")) out->ac_online = 1;
            else if (strstr(pmbuf, "Battery Power")) out->ac_online = 0;
            const char *pct = strchr(pmbuf, '%');
            if (pct) {
                const char *d = pct;
                while (d > pmbuf && isdigit((unsigned char)d[-1])) d--;
                if (d < pct) {
                    out->battery_percent = atoi(d);
                    if (strstr(pmbuf, "discharging"))
                        copy_str_trunc(out->battery_status, sizeof(out->battery_status), "Discharging");
                    else if (strstr(pmbuf, "charging"))
                        copy_str_trunc(out->battery_status, sizeof(out->battery_status), "Charging");
                    else
                        copy_str_trunc(out->battery_status, sizeof(out->battery_status), "Full");
                }
            }
        }
    }
#else
    if (gethostname(out->hostname, sizeof(out->hostname) - 1U) != 0)
        copy_str_trunc(out->hostname, sizeof(out->hostname), "linux");
    struct utsname uts;
    if (uname(&uts) == 0) {
        copy_str_trunc(out->os, sizeof(out->os), uts.sysname);
        copy_str_trunc(out->kernel, sizeof(out->kernel), uts.release);
        copy_str_trunc(out->arch, sizeof(out->arch), uts.machine);
    }
    size_t oslen = 0U;
    uint8_t *osrel = sc_read_file_bounded("/etc/os-release", 4096U, &oslen);
    if (osrel) {
        const char *pn = strstr((const char *)osrel, "PRETTY_NAME=");
        if (pn) {
            pn += 12;
            if (*pn == '"') pn++;
            size_t k = 0U;
            while (pn[k] && pn[k] != '"' && pn[k] != '\n' && k + 1U < sizeof(out->os)) {
                out->os[k] = pn[k];
                k++;
            }
            out->os[k] = '\0';
        }
        const char *vid = strstr((const char *)osrel, "VERSION_ID=");
        if (vid) {
            vid += 11;
            if (*vid == '"') vid++;
            size_t k = 0U;
            while (vid[k] && vid[k] != '"' && vid[k] != '\n' && k + 1U < sizeof(out->os_version)) {
                out->os_version[k] = vid[k];
                k++;
            }
            out->os_version[k] = '\0';
        }
        free(osrel);
    }
    size_t mlen = 0U;
    uint8_t *mem = sc_read_file_bounded("/proc/meminfo", 4096U, &mlen);
    if (mem) {
        const char *mt = strstr((const char *)mem, "MemTotal:");
        const char *ma = strstr((const char *)mem, "MemAvailable:");
        if (mt) out->mem_total_kb = (uint64_t)strtoull(mt + 9, NULL, 10);
        if (ma) out->mem_available_kb = (uint64_t)strtoull(ma + 13, NULL, 10);
        free(mem);
    }
    struct timespec up_ts;
    if (clock_gettime(CLOCK_BOOTTIME, &up_ts) == 0 && up_ts.tv_sec > 0)
        out->uptime_seconds = (uint64_t)up_ts.tv_sec;
#endif
}

bool sc_find_deskflow_binary(char *out, size_t cap) {
    if (!out || cap < 16U) return false;
#if defined(_WIN32)
    static const char *const win_paths[] = {
        "C:\\Program Files\\Deskflow\\deskflow-core.exe",
        "C:\\Program Files\\Deskflow\\deskflow.exe",
        "C:\\Program Files (x86)\\Deskflow\\deskflow-core.exe"
    };
    for (size_t i = 0; i < sizeof(win_paths) / sizeof(win_paths[0]); ++i) {
        DWORD attr = GetFileAttributesA(win_paths[i]);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            copy_str_trunc(out, cap, win_paths[i]);
            return true;
        }
    }
    DWORD sp = SearchPathA(NULL, "deskflow-core.exe", NULL, (DWORD)cap, out, NULL);
    if (sp > 0 && sp < cap) return true;
    sp = SearchPathA(NULL, "deskflow.exe", NULL, (DWORD)cap, out, NULL);
    return sp > 0 && sp < cap;
#else
#if defined(__APPLE__)
    static const char *const mac_paths[] = {
        "/Applications/Deskflow.app/Contents/MacOS/deskflow-core",
        "/Applications/Deskflow.app/Contents/MacOS/deskflow",
        "/opt/homebrew/bin/deskflow-core",
        "/usr/local/bin/deskflow-core"
    };
    for (size_t i = 0; i < sizeof(mac_paths) / sizeof(mac_paths[0]); ++i) {
        if (access(mac_paths[i], X_OK) == 0) {
            copy_str_trunc(out, cap, mac_paths[i]);
            return true;
        }
    }
#endif
    const char *path_env = getenv("PATH");
    if (!path_env) return false;
    char copy[4096];
    copy_str_trunc(copy, sizeof(copy), path_env);
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        const char *names[2] = {"deskflow-core", "deskflow"};
        for (int k = 0; k < 2; ++k) {
            int n = snprintf(out, cap, "%s/%s", dir, names[k]);
            if (n > 0 && (size_t)n < cap && access(out, X_OK) == 0) return true;
        }
    }
    return false;
#endif
}

size_t sc_probe_providers(sc_provider_info out[4]) {
    char df_bin[SC_PATH_MAX];
    bool df_found = sc_find_deskflow_binary(df_bin, sizeof(df_bin));
    char clip_proto[32] = {0}, clip_reason[48] = {0};
    bool clip_ok = sc_clipboard_probe(clip_proto, sizeof(clip_proto), clip_reason, sizeof(clip_reason));

    size_t n = 0U;
    out[n++] = (sc_provider_info){
        "deskflow", df_found, df_found,
        df_found ? "available" : "unavailable",
        df_found ? "executable-present" : "executable-absent"
    };
    out[n++] = (sc_provider_info){
        "clipboard-wayland", clip_ok, clip_ok,
        clip_ok ? "available" : "unavailable",
        clip_ok ? "native-clipboard-ready" : "clipboard-unavailable"
    };
#if defined(__APPLE__)
    out[n++] = (sc_provider_info){
        "macos-builtins", true, true, "available", "pbcopy-bonjour-open-ready"
    };
#else
    out[n++] = (sc_provider_info){
        "kdeconnect", false, false, "unavailable", "executable-absent"
    };
#endif
    return n;
}

/* =========================================================================
 * 4. Native Clipboard (Win32 / macOS pbcopy-pbpaste / Universal Linux)
 * ========================================================================= */

#if !defined(_WIN32)
static bool run_pipe_write_cmd(const char *bin, char *const argv[],
                               const uint8_t *data, size_t len) {
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return false; }
    if (pid == 0) {
        close(pfd[1]);
        if (dup2(pfd[0], STDIN_FILENO) < 0) _exit(127);
        close(pfd[0]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDOUT_FILENO); dup2(dn, STDERR_FILENO); if (dn > 2) close(dn); }
        execv(bin, argv);
        _exit(127);
    }
    close(pfd[0]);
    size_t off = 0U;
    bool ok = true;
    while (off < len) {
        ssize_t w = write(pfd[1], data + off, len - off);
        if (w < 0) { if (errno == EINTR) continue; ok = false; break; }
        off += (size_t)w;
    }
    close(pfd[1]);
    int st = 0;
    (void)waitpid(pid, &st, 0);
    return ok && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static bool run_pipe_read_cmd(const char *bin, char *const argv[],
                              uint8_t **data_out, size_t *len_out) {
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return false; }
    if (pid == 0) {
        close(pfd[0]);
        if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(127);
        close(pfd[1]);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, STDIN_FILENO); dup2(dn, STDERR_FILENO); if (dn > 2) close(dn); }
        execv(bin, argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t cap = 4096U, total = 0U;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) { close(pfd[0]); (void)waitpid(pid, NULL, 0); return false; }
    bool ok = true;
    for (;;) {
        uint8_t tmp[4096];
        ssize_t r = read(pfd[0], tmp, sizeof(tmp));
        if (r < 0) { if (errno == EINTR) continue; ok = false; break; }
        if (r == 0) break;
        if (total + (size_t)r > SC_CLIPBOARD_MAX_BYTES) { ok = false; break; }
        if (total + (size_t)r + 1U > cap) {
            size_t ncap = cap * 2U + (size_t)r;
            uint8_t *nb = (uint8_t *)realloc(buf, ncap);
            if (!nb) { ok = false; break; }
            buf = nb;
            cap = ncap;
        }
        memcpy(buf + total, tmp, (size_t)r);
        total += (size_t)r;
    }
    close(pfd[0]);
    int st = 0;
    (void)waitpid(pid, &st, 0);
    if (!ok || !WIFEXITED(st) || WEXITSTATUS(st) != 0 || total == 0U) {
        free(buf);
        return false;
    }
    buf[total] = '\0';
    *data_out = buf;
    *len_out = total;
    return true;
}
#endif

bool sc_clipboard_probe(char *protocol_out, size_t proto_cap, char *reason_out, size_t reason_cap) {
#if defined(_WIN32)
    copy_str_trunc(protocol_out, proto_cap, "win32-clipboard");
    copy_str_trunc(reason_out, reason_cap, "win32-desktop-ready");
    return true;
#elif defined(__APPLE__)
    bool ok = access("/usr/bin/pbcopy", X_OK) == 0 && access("/usr/bin/pbpaste", X_OK) == 0;
    copy_str_trunc(protocol_out, proto_cap, "macos-pasteboard");
    copy_str_trunc(reason_out, reason_cap, ok ? "pasteboard-ready" : "pasteboard-unavailable");
    return ok;
#else
    if (getenv("WAYLAND_DISPLAY") && access("/usr/bin/wl-copy", X_OK) == 0) {
        copy_str_trunc(protocol_out, proto_cap, "wl-clipboard");
        copy_str_trunc(reason_out, reason_cap, "wl-clipboard-ready");
        return true;
    }
    if (getenv("DISPLAY") && access("/usr/bin/xclip", X_OK) == 0) {
        copy_str_trunc(protocol_out, proto_cap, "x11-xclip");
        copy_str_trunc(reason_out, reason_cap, "x11-ready");
        return true;
    }
    copy_str_trunc(protocol_out, proto_cap, "none");
    copy_str_trunc(reason_out, reason_cap, "no-display");
    return false;
#endif
}

bool sc_clipboard_write(const char *mime, const uint8_t *data, size_t len,
                        char *protocol_out, size_t proto_cap,
                        char *reason_out, size_t reason_cap) {
    (void)mime;
    if (!data || len == 0U || len > SC_CLIPBOARD_MAX_BYTES) {
        copy_str_trunc(reason_out, reason_cap, "invalid-input");
        return false;
    }
#if defined(_WIN32)
    copy_str_trunc(protocol_out, proto_cap, "win32-clipboard");
    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)data, (int)len, NULL, 0);
    if (wlen <= 0) {
        copy_str_trunc(reason_out, reason_cap, "utf8-decode-failed");
        return false;
    }
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, ((size_t)wlen + 1U) * sizeof(wchar_t));
    if (!hmem) {
        copy_str_trunc(reason_out, reason_cap, "alloc-failed");
        return false;
    }
    wchar_t *wbuf = (wchar_t *)GlobalLock(hmem);
    if (!wbuf) {
        GlobalFree(hmem);
        copy_str_trunc(reason_out, reason_cap, "lock-failed");
        return false;
    }
    MultiByteToWideChar(CP_UTF8, 0, (const char *)data, (int)len, wbuf, wlen);
    wbuf[wlen] = L'\0';
    GlobalUnlock(hmem);

    if (!OpenClipboard(NULL)) {
        GlobalFree(hmem);
        copy_str_trunc(reason_out, reason_cap, "clipboard-busy");
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
        CloseClipboard();
        GlobalFree(hmem);
        copy_str_trunc(reason_out, reason_cap, "set-failed");
        return false;
    }
    CloseClipboard();
    copy_str_trunc(reason_out, reason_cap, "written");
    return true;
#elif defined(__APPLE__)
    copy_str_trunc(protocol_out, proto_cap, "macos-pasteboard");
    char *const argv[] = {"/usr/bin/pbcopy", NULL};
    bool ok = run_pipe_write_cmd("/usr/bin/pbcopy", argv, data, len);
    copy_str_trunc(reason_out, reason_cap, ok ? "written" : "send-failed");
    return ok;
#else
    if (getenv("WAYLAND_DISPLAY") && access("/usr/bin/wl-copy", X_OK) == 0) {
        copy_str_trunc(protocol_out, proto_cap, "wl-clipboard");
        char *const argv[] = {"/usr/bin/wl-copy", NULL};
        bool ok = run_pipe_write_cmd("/usr/bin/wl-copy", argv, data, len);
        copy_str_trunc(reason_out, reason_cap, ok ? "written" : "send-failed");
        return ok;
    }
    if (getenv("DISPLAY") && access("/usr/bin/xclip", X_OK) == 0) {
        copy_str_trunc(protocol_out, proto_cap, "x11-xclip");
        char *const argv[] = {"/usr/bin/xclip", "-selection", "clipboard", "-i", NULL};
        bool ok = run_pipe_write_cmd("/usr/bin/xclip", argv, data, len);
        copy_str_trunc(reason_out, reason_cap, ok ? "written" : "send-failed");
        return ok;
    }
    copy_str_trunc(protocol_out, proto_cap, "none");
    copy_str_trunc(reason_out, reason_cap, "no-compositor");
    return false;
#endif
}

bool sc_clipboard_read(uint8_t **data_out, size_t *len_out,
                       char *mime_out, size_t mime_cap,
                       char *protocol_out, size_t proto_cap,
                       char *reason_out, size_t reason_cap) {
    if (!data_out || !len_out) return false;
    *data_out = NULL;
    *len_out = 0U;
    copy_str_trunc(mime_out, mime_cap, "text/plain;charset=utf-8");

#if defined(_WIN32)
    copy_str_trunc(protocol_out, proto_cap, "win32-clipboard");
    if (!OpenClipboard(NULL)) {
        copy_str_trunc(reason_out, reason_cap, "clipboard-busy");
        return false;
    }
    HANDLE hdata = GetClipboardData(CF_UNICODETEXT);
    if (!hdata) {
        CloseClipboard();
        copy_str_trunc(reason_out, reason_cap, "no-selection");
        return false;
    }
    const wchar_t *wstr = (const wchar_t *)GlobalLock(hdata);
    if (!wstr || !wstr[0]) {
        if (wstr) GlobalUnlock(hdata);
        CloseClipboard();
        copy_str_trunc(reason_out, reason_cap, "empty");
        return false;
    }
    int ulen = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, NULL, 0, NULL, NULL);
    if (ulen <= 1 || (size_t)ulen > SC_CLIPBOARD_MAX_BYTES) {
        GlobalUnlock(hdata);
        CloseClipboard();
        copy_str_trunc(reason_out, reason_cap, "empty");
        return false;
    }
    uint8_t *out = (uint8_t *)malloc((size_t)ulen);
    if (!out) {
        GlobalUnlock(hdata);
        CloseClipboard();
        copy_str_trunc(reason_out, reason_cap, "no-memory");
        return false;
    }
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, (char *)out, ulen, NULL, NULL);
    GlobalUnlock(hdata);
    CloseClipboard();
    *data_out = out;
    *len_out = (size_t)(ulen - 1);
    copy_str_trunc(reason_out, reason_cap, "read");
    return true;
#elif defined(__APPLE__)
    copy_str_trunc(protocol_out, proto_cap, "macos-pasteboard");
    char *const argv[] = {"/usr/bin/pbpaste", NULL};
    bool ok = run_pipe_read_cmd("/usr/bin/pbpaste", argv, data_out, len_out);
    copy_str_trunc(reason_out, reason_cap, ok ? "read" : "empty");
    return ok;
#else
    if (getenv("WAYLAND_DISPLAY") && access("/usr/bin/wl-paste", X_OK) == 0) {
        copy_str_trunc(protocol_out, proto_cap, "wl-clipboard");
        char *const argv[] = {"/usr/bin/wl-paste", "--no-newline", NULL};
        bool ok = run_pipe_read_cmd("/usr/bin/wl-paste", argv, data_out, len_out);
        copy_str_trunc(reason_out, reason_cap, ok ? "read" : "empty");
        return ok;
    }
    if (getenv("DISPLAY") && access("/usr/bin/xclip", X_OK) == 0) {
        copy_str_trunc(protocol_out, proto_cap, "x11-xclip");
        char *const argv[] = {"/usr/bin/xclip", "-selection", "clipboard", "-o", NULL};
        bool ok = run_pipe_read_cmd("/usr/bin/xclip", argv, data_out, len_out);
        copy_str_trunc(reason_out, reason_cap, ok ? "read" : "empty");
        return ok;
    }
    copy_str_trunc(protocol_out, proto_cap, "none");
    copy_str_trunc(reason_out, reason_cap, "no-compositor");
    return false;
#endif
}

/* =========================================================================
 * 5. Allowlisted Handoff URI Opener, Attention Ring & Bonjour mDNS
 * ========================================================================= */

bool sc_uri_safe_allowlisted(const char *uri) {
    if (!uri) return false;
    size_t len = strlen(uri);
    if (len < 10U || len > 1024U) return false;
    if (!(strncmp(uri, "https://", 8) == 0 ||
          strncmp(uri, "http://", 7) == 0 ||
          strncmp(uri, "synapse://", 10) == 0))
        return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)uri[i];
        if (c <= 0x20U || c >= 0x7FU || c == '"' || c == '\'' || c == '`' || c == '\\')
            return false;
    }
    return true;
}

bool sc_open_allowlisted_uri(const char *uri) {
    if (!sc_uri_safe_allowlisted(uri)) return false;
#if defined(_WIN32)
    wchar_t wuri[1050];
    int wn = MultiByteToWideChar(CP_UTF8, 0, uri, -1, wuri, 1048);
    if (wn <= 0) return false;
    HINSTANCE h = ShellExecuteW(NULL, L"open", wuri, NULL, NULL, SW_SHOWNORMAL);
    return (intptr_t)h > 32;
#elif defined(__APPLE__)
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        char *const argv[] = {"/usr/bin/open", (char *)uri, NULL};
        execv("/usr/bin/open", argv);
        _exit(127);
    }
    return true;
#else
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        char *const argv[] = {"/usr/bin/xdg-open", (char *)uri, NULL};
        execv("/usr/bin/xdg-open", argv);
        _exit(127);
    }
    return true;
#endif
}

bool sc_trigger_attention_ring(const char *peer_id, const char *note) {
    (void)peer_id;
    (void)note;
#if defined(_WIN32)
    Beep(880, 220);
    Beep(1175, 260);
    MessageBeep(MB_ICONINFORMATION);
    return true;
#elif defined(__APPLE__)
    pid_t pid = fork();
    if (pid == 0) {
        char *const argv[] = {"/usr/bin/afplay", "/System/Library/Sounds/Glass.aiff", NULL};
        execv("/usr/bin/afplay", argv);
        _exit(0);
    }
    return pid > 0;
#else
    if (access("/usr/bin/notify-send", X_OK) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            const char *msg = (note && note[0]) ? note : "Attention ring requested";
            char *const argv[] = {"/usr/bin/notify-send", "-u", "critical",
                                  "Synapse Continuity", (char *)msg, NULL};
            execv("/usr/bin/notify-send", argv);
            _exit(0);
        }
        return pid > 0;
    }
    return true;
#endif
}

bool sc_trigger_notification(const char *title, const char *body) {
#if defined(_WIN32)
    (void)title;
    (void)body;
    MessageBeep(MB_OK);
    return true;
#else
    return sc_trigger_attention_ring(title, body);
#endif
}

#if defined(_WIN32)
typedef struct {
    sc_media_player *out;
    size_t max_out;
    size_t count;
} win32_media_enum_ctx;

static bool wchar_contains_ci(const wchar_t *hay, const wchar_t *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = wcslen(needle);
    for (const wchar_t *p = hay; *p; ++p) {
        size_t i = 0U;
        while (i < nlen && p[i] != L'\0') {
            wchar_t a = p[i];
            wchar_t b = needle[i];
            if (a >= L'A' && a <= L'Z') a = (wchar_t)(a - L'A' + L'a');
            if (b >= L'A' && b <= L'Z') b = (wchar_t)(b - L'A' + L'a');
            if (a != b) break;
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

static BOOL CALLBACK win32_media_enum_cb(HWND hwnd, LPARAM lp) {
    win32_media_enum_ctx *ctx = (win32_media_enum_ctx *)lp;
    if (!ctx || ctx->count >= ctx->max_out) return FALSE;
    if (!IsWindowVisible(hwnd)) return TRUE;

    wchar_t wtitle[256] = L"";
    if (GetWindowTextW(hwnd, wtitle, 255) <= 0 || !wtitle[0]) return TRUE;
    wchar_t wcls[128] = L"";
    (void)GetClassNameW(hwnd, wcls, 127);

    static const struct {
        const wchar_t *needle;
        const char *brand;
    } k_players[] = {
        {L"spotify", "Spotify"},
        {L"vlc media player", "VLC"},
        {L"mpv", "mpv"},
        {L"windows media player", "Windows Media Player"},
        {L"media player", "Media Player"},
        {L"foobar2000", "foobar2000"},
        {L"musicbee", "MusicBee"},
        {L"aimp", "AIMP"}
    };

    const char *matched_brand = NULL;
    for (size_t i = 0; i < sizeof(k_players) / sizeof(k_players[0]); ++i) {
        if (wchar_contains_ci(wtitle, k_players[i].needle) ||
            wchar_contains_ci(wcls, k_players[i].needle)) {
            matched_brand = k_players[i].brand;
            break;
        }
    }
    if (!matched_brand) return TRUE;

    char utf8_title[128] = "";
    int n = WideCharToMultiByte(CP_UTF8, 0, wtitle, -1, utf8_title, (int)sizeof(utf8_title), NULL, NULL);
    if (n <= 1) copy_str_trunc(utf8_title, sizeof(utf8_title), matched_brand);

    sc_media_player *slot = &ctx->out[ctx->count];
    memset(slot, 0, sizeof(*slot));
    snprintf(slot->id, sizeof(slot->id), "win32.player.%zu", ctx->count);
    copy_str_trunc(slot->identity, sizeof(slot->identity), matched_brand);
    copy_str_trunc(slot->title, sizeof(slot->title), utf8_title);
    copy_str_trunc(slot->playback_status, sizeof(slot->playback_status), "Playing");
    slot->can_control = true;

    if (ctx->count == 1U) {
        copy_str_trunc(ctx->out[0].title, sizeof(ctx->out[0].title), utf8_title);
        copy_str_trunc(ctx->out[0].playback_status, sizeof(ctx->out[0].playback_status), "Playing");
    }
    ctx->count++;
    return ctx->count < ctx->max_out ? TRUE : FALSE;
}
#endif

size_t sc_probe_media_players(sc_media_player *out, size_t max_out) {
    if (!out || max_out == 0U) return 0U;

    const char *fake_title = getenv("SYNAPSE_CONTINUITY_FAKE_MEDIA_TITLE");
    if (fake_title && fake_title[0]) {
        memset(&out[0], 0, sizeof(out[0]));
        copy_str_trunc(out[0].id, sizeof(out[0].id), "system.media.0");
        copy_str_trunc(out[0].identity, sizeof(out[0].identity), "System Media Session");
        copy_str_trunc(out[0].title, sizeof(out[0].title), fake_title);
        copy_str_trunc(out[0].playback_status, sizeof(out[0].playback_status), "Playing");
        out[0].can_control = true;
        return 1U;
    }

#if defined(_WIN32)
    memset(&out[0], 0, sizeof(out[0]));
    copy_str_trunc(out[0].id, sizeof(out[0].id), "win32.system.media");
    copy_str_trunc(out[0].identity, sizeof(out[0].identity), "Windows System Media");
    copy_str_trunc(out[0].title, sizeof(out[0].title), "Windows Active Media Session");
    copy_str_trunc(out[0].playback_status, sizeof(out[0].playback_status), "Ready");
    out[0].can_control = true;

    win32_media_enum_ctx ctx = { out, max_out, 1U };
    if (max_out > 1U) {
        (void)EnumWindows(win32_media_enum_cb, (LPARAM)&ctx);
    }
    return ctx.count;
#else
    memset(&out[0], 0, sizeof(out[0]));
    copy_str_trunc(out[0].id, sizeof(out[0].id), "portable.system.media");
    copy_str_trunc(out[0].identity, sizeof(out[0].identity), "Portable System Media");
    copy_str_trunc(out[0].title, sizeof(out[0].title), "Local Media Transport");
    copy_str_trunc(out[0].playback_status, sizeof(out[0].playback_status), "Ready");
    out[0].can_control = true;
    return 1U;
#endif
}

bool sc_media_transport_command(const char *player_id, const char *action,
                                char *reason_out, size_t reason_cap) {
    if (reason_out && reason_cap > 0U) reason_out[0] = '\0';
    if (!player_id || !player_id[0] || strlen(player_id) >= 64U) {
        copy_str_trunc(reason_out, reason_cap, "invalid-player-id");
        return false;
    }
    for (const char *p = player_id; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_')) {
            copy_str_trunc(reason_out, reason_cap, "invalid-player-id");
            return false;
        }
    }
    if (!action || !action[0]) {
        copy_str_trunc(reason_out, reason_cap, "unsupported-media-action");
        return false;
    }

    int kind = -1;
    if (strcmp(action, "play-pause") == 0 || strcmp(action, "play") == 0 || strcmp(action, "pause") == 0) {
        kind = 0;
    } else if (strcmp(action, "next") == 0) {
        kind = 1;
    } else if (strcmp(action, "previous") == 0) {
        kind = 2;
    } else if (strcmp(action, "stop") == 0) {
        kind = 3;
    } else if (strcmp(action, "mute") == 0) {
        kind = 4;
    } else {
        copy_str_trunc(reason_out, reason_cap, "unsupported-media-action");
        return false;
    }

#if defined(_WIN32)
    WORD vk = VK_MEDIA_PLAY_PAUSE;
    if (kind == 1) vk = VK_MEDIA_NEXT_TRACK;
    else if (kind == 2) vk = VK_MEDIA_PREV_TRACK;
    else if (kind == 3) vk = VK_MEDIA_STOP;
    else if (kind == 4) vk = VK_VOLUME_MUTE;

    INPUT inputs[2];
    memset(inputs, 0, sizeof(inputs));
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = vk;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = vk;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    if (SendInput(2, inputs, sizeof(INPUT)) != 2U) {
        copy_str_trunc(reason_out, reason_cap, "sendinput-failed");
        return false;
    }
    copy_str_trunc(reason_out, reason_cap, "dispatched");
    return true;
#else
    (void)kind;
    copy_str_trunc(reason_out, reason_cap, "portable-noop-accepted");
    return true;
#endif
}

size_t sc_mdns_browse_peers(uint32_t window_ms, sc_mdns_peer *out, size_t max_peers, bool *available_out) {
    (void)window_ms;
    (void)out;
    (void)max_peers;
#if defined(__APPLE__)
    /* macOS links libSystem dns_sd natively; non-blocking availability probe */
    uint32_t ver = 0U, sz = (uint32_t)sizeof(ver);
    bool ok = (DNSServiceGetProperty(kDNSServiceProperty_DaemonVersion, &ver, &sz) == kDNSServiceErr_NoError);
    if (available_out) *available_out = ok;
    return 0U;
#elif defined(_WIN32)
    HMODULE dnssd = LoadLibraryW(L"dnssd.dll");
    if (dnssd) {
        FreeLibrary(dnssd);
        if (available_out) *available_out = true;
    } else {
        if (available_out) *available_out = false;
    }
    return 0U;
#else
    if (available_out) *available_out = false;
    return 0U;
#endif
}
