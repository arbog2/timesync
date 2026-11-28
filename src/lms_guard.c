#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "lms_guard.h"
#include "util.h"
#include "service.h"

#define GUARD_MAX_PROC  512
#define GUARD_SCAN_MAX  60000

typedef struct {
    DWORD pid;
    char  name[64];          /* 小写 exe 名 */
    char  path[MAX_PATH];    /* UTF-8 全路径 */
} guard_proc_t;

static struct {
    CRITICAL_SECTION cs;
    bool   csInit;
    guard_cfg_t pol;
    char   cfgPath[MAX_PATH];
    HANDLE th;
    volatile LONG stop;
    bool   inService;
    bool   svcRunning;
    DWORD  lastFileCheck;
    FILETIME ft;
    bool   haveFt;
    DWORD  lastScan;
    DWORD  lastSvcCheck;
    DWORD  keepWin[16];
    int    keepCnt[16];
    DWORD  killLog[32];
    DWORD  keepLog[16];
} g;

static guard_proc_t s_procs[GUARD_MAX_PROC];

static void lower_ascii(char* s) {
    for (; s && *s; s++) {
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
    }
}

static bool is_protected(const char* name) {
    static const char* prot[] = {
        "system", "smss.exe", "csrss.exe", "wininit.exe", "winlogon.exe",
        "services.exe", "lsass.exe", "svchost.exe", "explorer.exe", "dwm.exe",
        "taskhostw.exe", "sihost.exe", "ctfmon.exe", "fontdrvhost.exe",
        "spoolsv.exe", "audiodg.exe", "wudfhost.exe", "timesync.exe"
    };
    for (int i = 0; i < (int)(sizeof(prot) / sizeof(prot[0])); i++) {
        if (_stricmp(name, prot[i]) == 0) return true;
    }
    return false;
}

static void to_utf8(const WCHAR* w, char* out, int cap) {
    out[0] = '\0';
    if (!w || cap <= 0) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}

/* 取进程全路径。打不开的（受保护/已退出/别的会话）就留空，
   匹配时按 exe 名兜底。 */
static void query_path(DWORD pid, char* out, int cap) {
    out[0] = '\0';
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return;
    WCHAR wpath[MAX_PATH] = L"";
    DWORD n = MAX_PATH;
    if (QueryFullProcessImageNameW(h, 0, wpath, &n)) {
        to_utf8(wpath, out, cap);
    }
    CloseHandle(h);
}

static int snapshot(guard_proc_t* arr, int cap) {
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W pe;
    ZeroMemory(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (n >= cap) break;
            arr[n].pid = pe.th32ProcessID;
            to_utf8(pe.szExeFile, arr[n].name, sizeof(arr[n].name));
            lower_ascii(arr[n].name);
            arr[n].path[0] = '\0';
            n++;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return n;
}

static bool path_matches(const char* entry, const char* path, const char* name) {
    if (!entry || !entry[0]) return false;
    if (strchr(entry, '\\')) {
        /* 全路径条目：路径拿不到时按文件名兜底，避免"权限不够 = 判定没运行"
           导致把已经在跑的进程重复拉起。 */
        if (path && path[0]) return _stricmp(entry, path) == 0;
        const char* base = strrchr(entry, '\\');
        return base && _stricmp(base + 1, name) == 0;
    }
    return _stricmp(entry, name) == 0;
}

static bool entry_is_running(const guard_cfg_t* p, int idx, guard_proc_t* procs, int n) {
    for (int i = 0; i < n; i++) {
        if (path_matches(p->keep[idx], procs[i].path, procs[i].name))
            return true;
    }
    return false;
}

static void start_entry(const guard_cfg_t* p, int idx, DWORD now) {
    if (!p->keep[idx][0]) return;

    if (g.keepWin[idx] == 0 || now - g.keepWin[idx] > 60000) {
        g.keepWin[idx] = now;
        g.keepCnt[idx] = 0;
    }
    if (g.keepCnt[idx] >= 3) {
        if (g.keepLog[idx] == 0 || now - g.keepLog[idx] > 60000) {
            LOG_WARN("guard: keep '%s' restart storm, paused 60s", p->keep[idx]);
            g.keepLog[idx] = now;
        }
        return;
    }

    WCHAR wpath[MAX_PATH * 2] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, p->keep[idx], -1, wpath,
                            (int)(sizeof(wpath) / sizeof(wpath[0]))) <= 0)
        return;

    if (GetFileAttributesW(wpath) == INVALID_FILE_ATTRIBUTES) {
        if (g.keepLog[idx] == 0 || now - g.keepLog[idx] > 60000) {
            LOG_WARN("guard: keep file missing: %s", p->keep[idx]);
            g.keepLog[idx] = now;
        }
        return;
    }

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (CreateProcessW(wpath, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        LOG_INFO("guard: restarted %s (pid=%lu)", p->keep[idx], (unsigned long)pi.dwProcessId);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        g.keepCnt[idx]++;
    } else {
        if (g.keepLog[idx] == 0 || now - g.keepLog[idx] > 60000) {
            LOG_WARN("guard: restart %s failed err=%lu", p->keep[idx], GetLastError());
            g.keepLog[idx] = now;
        }
    }
}

static void scan(const guard_cfg_t* p) {
    int n = snapshot(s_procs, GUARD_MAX_PROC);
    if (n == 0) return;

    DWORD me = GetCurrentProcessId();
    for (int i = 0; i < n; i++) {
        if (s_procs[i].pid == me) continue;
        if (!s_procs[i].path[0]) query_path(s_procs[i].pid, s_procs[i].path, sizeof(s_procs[i].path));
    }

    /* 黑名单：按 exe 名匹配，发现即结束 */
    for (int b = 0; b < p->block_n && b < 32; b++) {
        const char* want = p->block[b];
        if (!want[0]) continue;
        char wantLower[64];
        strncpy(wantLower, want, sizeof(wantLower) - 1);
        wantLower[sizeof(wantLower) - 1] = '\0';
        lower_ascii(wantLower);

        if (is_protected(wantLower)) continue;

        for (int i = 0; i < n; i++) {
            if (s_procs[i].pid == me) continue;
            if (_stricmp(s_procs[i].name, wantLower) != 0) continue;

            HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, s_procs[i].pid);
            DWORD now = GetTickCount();
            if (h) {
                if (TerminateProcess(h, 1))
                    LOG_INFO("guard: blocked %s (pid=%lu)", want, (unsigned long)s_procs[i].pid);
                else
                    LOG_WARN("guard: kill %s failed err=%lu", want, GetLastError());
                CloseHandle(h);
            } else {
                if (g.killLog[b] == 0 || now - g.killLog[b] > 10000) {
                    LOG_WARN("guard: kill %s denied err=%lu (need service/SYSTEM)",
                             want, GetLastError());
                    g.killLog[b] = now;
                }
            }
        }
    }

    /* 白名单：不在运行就拉起 */
    for (int k = 0; k < p->keep_n && k < 16; k++) {
        if (!p->keep[k][0]) continue;
        if (!entry_is_running(p, k, s_procs, n))
            start_entry(p, k, GetTickCount());
    }
}

static bool file_changed(const char* path, FILETIME* out) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return false;
    *out = fad.ftLastWriteTime;
    return true;
}

static void watch_config(void) {
    if (!g.cfgPath[0]) return;
    FILETIME ft;
    if (!file_changed(g.cfgPath, &ft)) return;
    if (g.haveFt && CompareFileTime(&ft, &g.ft) == 0) return;

    g.ft = ft;
    g.haveFt = true;

    config_t tmp;
    if (config_load(&tmp, g.cfgPath)) {
        EnterCriticalSection(&g.cs);
        g.pol = tmp.guard;
        LeaveCriticalSection(&g.cs);
        LOG_INFO("guard: policy reloaded (enabled=%d keep=%d block=%d)",
                 tmp.guard.enabled ? 1 : 0, tmp.guard.keep_n, tmp.guard.block_n);
    }
}

static DWORD WINAPI guard_thread(LPVOID param) {
    (void)param;
    LOG_INFO("guard: thread started (service=%d)", g.inService ? 1 : 0);

    while (InterlockedCompareExchange(&g.stop, 0, 0) == 0) {
        Sleep(200);
        DWORD now = GetTickCount();

        if (now - g.lastFileCheck >= 2000) {
            g.lastFileCheck = now;
            watch_config();
        }
        if (!g.inService && now - g.lastSvcCheck >= 5000) {
            g.lastSvcCheck = now;
            svc_state_t st = service_query_state();
            g.svcRunning = (st == SVC_RUNNING || st == SVC_START_PENDING);
        }

        guard_cfg_t p;
        EnterCriticalSection(&g.cs);
        p = g.pol;
        LeaveCriticalSection(&g.cs);

        if (!p.enabled) continue;
        if (!g.inService && g.svcRunning) continue;

        int iv = p.interval_ms;
        if (iv < 500) iv = 500;
        if (iv > GUARD_SCAN_MAX) iv = GUARD_SCAN_MAX;
        if (now - g.lastScan < (DWORD)iv) continue;
        g.lastScan = now;

        scan(&p);
    }

    LOG_INFO("guard: thread stopped");
    return 0;
}

void lms_guard_start(config_t* cfg, const char* cfgPath, bool in_service) {
    if (!g.csInit) {
        InitializeCriticalSection(&g.cs);
        g.csInit = true;
    }
    if (g.th) return;

    EnterCriticalSection(&g.cs);
    g.pol = cfg->guard;
    LeaveCriticalSection(&g.cs);
    g.inService = in_service;
    g.cfgPath[0] = '\0';
    if (cfgPath) {
        strncpy(g.cfgPath, cfgPath, sizeof(g.cfgPath) - 1);
        g.cfgPath[sizeof(g.cfgPath) - 1] = '\0';
    }
    g.haveFt = false;
    g.lastFileCheck = 0;
    g.lastScan = 0;
    g.lastSvcCheck = 0;
    memset(g.keepWin, 0, sizeof(g.keepWin));
    memset(g.keepCnt, 0, sizeof(g.keepCnt));
    memset(g.killLog, 0, sizeof(g.killLog));
    memset(g.keepLog, 0, sizeof(g.keepLog));
    InterlockedExchange(&g.stop, 0);

    g.th = CreateThread(NULL, 0, guard_thread, NULL, 0, NULL);
    if (!g.th) LOG_ERROR("guard: CreateThread failed err=%lu", GetLastError());
}

void lms_guard_stop(void) {
    if (!g.th) return;
    InterlockedExchange(&g.stop, 1);
    WaitForSingleObject(g.th, 5000);
    CloseHandle(g.th);
    g.th = NULL;
}

void lms_guard_reload(const config_t* cfg) {
    if (!g.csInit) return;
    EnterCriticalSection(&g.cs);
    g.pol = cfg->guard;
    LeaveCriticalSection(&g.cs);
    LOG_INFO("guard: policy applied (enabled=%d keep=%d block=%d)",
             cfg->guard.enabled ? 1 : 0, cfg->guard.keep_n, cfg->guard.block_n);
}

bool lms_guard_active(void) {
    return g.th != NULL;
}
