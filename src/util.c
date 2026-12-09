#include "util.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>
#include <aclapi.h>
#include <sddl.h>
#include <winver.h>
#include <bcrypt.h>

/* ------------------------------------------------------------------ */
/* logging                                                            */
/* ------------------------------------------------------------------ */

static FILE*  g_logFile  = NULL;
static int    g_minLevel = LOG_LEVEL_INFO;
static volatile LONG g_logOpenFailed = 0;   /* 配了日志却打不开 */
static CRITICAL_SECTION g_lock;

static void log_lock_init(void) {
    static volatile LONG inited = 0;
    if (InterlockedCompareExchange(&inited, 1, 0) == 0)
        InitializeCriticalSectionAndSpinCount(&g_lock, 0x400);
}

/* create missing parent directories for path (recursive mkdir). */
static void ensure_parent_dir(const char* path) {
    char tmp[MAX_PATH];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    char* slash = strrchr(tmp, '\\');
    char* fslash = strrchr(tmp, '/');
    /* 两个 strrchr 都可能返回 NULL；直接比较指针大小是未定义行为。
       这里只在两者都非 NULL 时比较（同属一个数组，比较合法），
       保持"取最后一个分隔符"的原有语义。 */
    char* sep;
    if (slash && fslash) sep = (slash > fslash) ? slash : fslash;
    else                 sep = slash ? slash : fslash;
    if (!sep) return;
    *sep = '\0';
    size_t skip = 0;
    if (tmp[0] == '\\' && tmp[1] == '\\') {
        /* UNC: keep \\\\server\\share, create only beneath it */
        char* p = tmp + 2;
        char* s1 = strchr(p, '\\');
        if (!s1) return;
        char* s2 = strchr(s1 + 1, '\\');
        if (!s2) return;
        skip = (size_t)(s2 - tmp);
    } else if (tmp[1] == ':' && (tmp[2] == '\\' || tmp[2] == '/' || tmp[2] == '\0')) {
        skip = 3; /* "C:\\" already exists */
    }
    if (strlen(tmp) <= skip) return;
    for (char* p = tmp + skip + 1; *p; p++) {
        if (*p == '\\' || *p == '/') {
            char save = *p;
            *p = '\0';
            CreateDirectoryA(tmp, NULL);
            *p = save;
        }
    }
    CreateDirectoryA(tmp, NULL);
}

void util_log_init(const char* logFile, int minLevel) {
    log_lock_init();
    if (logFile && logFile[0]) {
        /* open in append; create missing directories first */
        ensure_parent_dir(logFile);
    }
    /* 关旧句柄与换新句柄必须在锁内完成：worker 线程随时可能在 util_logf 里
       读 g_logFile，锁外赋值会撞上 fclose 之后的悬空 FILE*（UI 线程"应用并保存"
       时正好会发生）。文件打开放在锁外，避免持锁做 I/O。 */
    FILE* nf = (logFile && logFile[0]) ? fopen(logFile, "a") : NULL;
    if (logFile && logFile[0] && !nf) {
        /* 打不开就不再静默：记一条 OutputDebugString（此时还没有日志可写），
           并置标志让 GUI 的"查看日志"能把这个失败说出来。 */
        OutputDebugStringA("LANTimeSync: cannot open log file (permission/disk?): ");
        OutputDebugStringA(logFile);
        InterlockedExchange(&g_logOpenFailed, 1);
    } else if (nf) {
        InterlockedExchange(&g_logOpenFailed, 0);
    }
    EnterCriticalSection(&g_lock);
    if (g_logFile) fclose(g_logFile);
    g_logFile = nf;
    g_minLevel = minLevel;
    LeaveCriticalSection(&g_lock);
}

bool util_log_active(void) {
    return InterlockedCompareExchange(&g_logOpenFailed, 0, 0) == 0;
}

void util_log_set_min_level(int level) {
    g_minLevel = level;
}

void util_logf(int level, const char* fmt, ...) {
    static const char* lv[] = { "D", "I", "W", "E" };
    if (level < g_minLevel)
        return;
    log_lock_init();
    SYSTEMTIME st;
    GetLocalTime(&st);

    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;

    int li = level;
    if (li < 0) li = 0;
    if (li > LOG_LEVEL_ERROR) li = LOG_LEVEL_ERROR;

    EnterCriticalSection(&g_lock);

    if (g_logFile) {
        fprintf(g_logFile, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] [%s] %.*s\n",
                st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                lv[li], n, buf);
        /* 按级刷盘：ERROR 立即刷（出事时日志是唯一现场），INFO 及以下攒批。
           此前每条 fflush 在高频日志（guard 每轮扫描）下是实打实的 IO 开销；
           计数器在 g_lock 内累加，与文件指针同一临界区，无额外同步面。 */
        static int s_sinceFlush = 0;
        if (li >= LOG_LEVEL_ERROR || ++s_sinceFlush >= 50) {
            fflush(g_logFile);
            s_sinceFlush = 0;
        }
    }

    /* also surface to debugger for dev */
    if (IsDebuggerPresent()) {
        char line[2300];
        _snprintf(line, sizeof(line),
                  "[%02d:%02d:%02d.%03d] [%s] %.*s\n",
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                  lv[li], n, buf);
        OutputDebugStringA(line);
    }

    LeaveCriticalSection(&g_lock);
}

/* ------------------------------------------------------------------ */
/* shared state lock                                                  */
/* ------------------------------------------------------------------ */

static CRITICAL_SECTION g_stateLock;
static volatile LONG    g_stateLockInited = 0;

/* 惰性初始化：util.c 没有构造函数，多个翻译单元在静态初始化阶段都可能引用它，
   用 InterlockedCompareExchange 保证只 InitializeCriticalSection 一次。 */
static void state_lock_init(void) {
    if (InterlockedCompareExchange(&g_stateLockInited, 1, 0) == 0)
        InitializeCriticalSectionAndSpinCount(&g_stateLock, 0x400);
}

void util_state_lock(void) {
    state_lock_init();
    EnterCriticalSection(&g_stateLock);
}

void util_state_unlock(void) {
    LeaveCriticalSection(&g_stateLock);
}

/* ------------------------------------------------------------------ */
/* program directory ACL                                              */
/* ------------------------------------------------------------------ */

/* SDDL：P = 受保护的 DACL（切断 ProgramData 的继承，否则继承来的 RX 会把
   下面这条 Users 条目盖掉）。四条 ACE 覆盖全部需要访问的身份：
   BA = Administrators(F)，SY = SYSTEM(F)，CO = 创建者所有者(F)，
   BU = BUILTIN\Users(GRGWGX：泛读 + 泛写 + 泛执行)。
   ConvertStringSecurityDescriptorToSecurityDescriptorW 自 XP 起可用，Win7 无虞。 */
#define LANTS_SDDL L"D:P(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)(A;OICI;FA;;;CO)(A;OICI;GRGWGX;;;BU)"

static void grant_users_modify(const WCHAR* dirW) {
    if (!dirW || !dirW[0]) return;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            LANTS_SDDL, SDDL_REVISION_1, &sd, NULL))
        return;
    /* PSECURITY_DESCRIPTOR 是自描述的安全描述符（Win32 里表现为一个
       不透明的指针），没有公开的结构体定义，不能直接 ->Dacl；
       必须用 GetSecurityDescriptorDacl 从里面取出 DACL 指针。 */
    PACL dacl = NULL;
    BOOL present = FALSE, defaulted = FALSE;
    if (!GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) || !dacl) {
        LocalFree(sd);
        return;
    }
    /* 整条 DACL 覆盖式设置：幂等，重复调用结果一致 */
    DWORD rc = SetNamedSecurityInfoW((LPWSTR)dirW, SE_FILE_OBJECT,
                                     DACL_SECURITY_INFORMATION,
                                     NULL, NULL, dacl, NULL);
    LocalFree(sd);
    if (rc != ERROR_SUCCESS)
        LOG_DEBUG("SetNamedSecurityInfo(%ls) rc=%lu (ignored)", dirW, rc);
}

void util_ensure_program_dir(void) {
    char prog[MAX_PATH] = "";
    if (!GetEnvironmentVariableA("ProgramData", prog, sizeof(prog)))
        return;
    char dir[MAX_PATH + 32] = "";
    _snprintf(dir, sizeof(dir), "%s\\LANTimeSync", prog);
    dir[sizeof(dir) - 1] = '\0';

    if (GetFileAttributesA(dir) == INVALID_FILE_ATTRIBUTES) {
        ensure_parent_dir(dir);        /* 递归建父目录 */
        CreateDirectoryA(dir, NULL);
    }
    /* 无论刚才新建的还是已存在的，都把 DACL 设一遍。
       目录可能由 SYSTEM（开机先跑的服务）或 /RL HIGHEST 任务先建好，
       那种情况下属主是 SYSTEM、普通用户写不进去——这正是要修的静默失败。 */
    WCHAR dirW[MAX_PATH] = L"";
    /* dir 来自 GetEnvironmentVariableA，是 ANSI。按 CP_UTF8 解会在路径含
       非 ASCII 时转换失败，dirW 变空、DACL 直接跳过——授权静默失效。 */
    if (MultiByteToWideChar(CP_ACP, 0, dir, -1, dirW, MAX_PATH) > 0)
        grant_users_modify(dirW);
}

/* ------------------------------------------------------------------ */
/* single instance                                                    */
/* ------------------------------------------------------------------ */

HANDLE util_single_instance(const char* name) {
    /* CreateMutex 成功时不保证清零 last-error；上一个 API 若恰好留下
       ERROR_ALREADY_EXISTS，不清零会把刚建的互斥误判为已存在并关掉它。 */
    SetLastError(0);
    HANDLE h = CreateMutexA(NULL, TRUE, name);
    if (h && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        return NULL;
    }
    return h; /* keep open for process lifetime */
}

/* ------------------------------------------------------------------ */
/* privilege / architecture probes                                    */
/* ------------------------------------------------------------------ */

/* IsWow64Process 在 Win7 起由 kernel32 导出，但为了不把它变成静态导入项
   （它只在本模块用一次），这里照旧走 GetProcAddress。 */
bool util_is_wow64(void) {
    BOOL wow = FALSE;
    HMODULE h = GetModuleHandleW(L"kernel32.dll");
    if (h) {
        typedef BOOL (WINAPI *PFN_IsWow64)(HANDLE, PBOOL);
        PFN_IsWow64 p = (PFN_IsWow64)GetProcAddress(h, "IsWow64Process");
        if (p) p(GetCurrentProcess(), &wow);
    }
    return wow != FALSE;
}

bool util_is_elevated(void) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION el;
    DWORD ret = 0;
    BOOL elevated = FALSE;
    if (GetTokenInformation(tok, TokenElevation, &el, sizeof(el), &ret))
        elevated = el.TokenIsElevated;
    CloseHandle(tok);
    return elevated != FALSE;
}

void util_get_windows_dir(WCHAR* out, size_t cap) {
    if (!out || cap == 0) return;
    UINT n = GetWindowsDirectoryW(out, (DWORD)cap);
    if (n == 0 || n >= cap) wcscpy(out, L"C:\\Windows");
}

void util_build_sys_bin_path(const WCHAR* leaf, WCHAR* out, size_t cap) {
    if (!out || cap == 0) return;
    WCHAR win[MAX_PATH] = L"";
    util_get_windows_dir(win, MAX_PATH);

    /* 只有 WOW64 时才可能需要 Sysnative。探针失败（属性读不到）时按"没有
       Sysnative"处理即可：32 位纯 32 位系统上拼接出 Sysnative 路径会得到
       ERROR_PATH_NOT_FOUND，两处失败分支都会收敛到 System32。 */
    bool useSysnative = false;
    if (util_is_wow64()) {
        WCHAR probe[MAX_PATH] = L"";
        _snwprintf(probe, MAX_PATH, L"%s\\Sysnative", win);
        probe[MAX_PATH - 1] = L'\0';
        if (!(GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES &&
              GetLastError() == ERROR_PATH_NOT_FOUND))
            useSysnative = true;
    }
    /* 用 bool 标志而不是比较字符串字面量地址（后者依赖字面量合并，/W4 报 C4130） */
    const WCHAR* sys = useSysnative ? L"Sysnative" : L"System32";
    _snwprintf(out, cap, L"%s\\%s\\%s", win, sys, leaf);
    out[cap - 1] = L'\0';
}

/* ------------------------------------------------------------------ */
/* time helpers                                                       */
/* ------------------------------------------------------------------ */

/* FILETIME epoch: 1601-01-01; unix epoch: 1970-01-01 -> 11644473600 s */
uint64_t util_filetime_to_unix_ms(const FILETIME* ft) {
    ULARGE_INTEGER u;
    u.LowPart  = ft->dwLowDateTime;
    u.HighPart = ft->dwHighDateTime;
    return (u.QuadPart / 10000ULL) - 11644473600000ULL;
}

void util_unix_ms_to_filetime(uint64_t ms, FILETIME* ft) {
    ULARGE_INTEGER u;
    u.QuadPart = (ms + 11644473600000ULL) * 10000ULL;
    ft->dwLowDateTime  = u.LowPart;
    ft->dwHighDateTime = u.HighPart;
}

void util_utf8_copy(char* dst, int cap, const char* src) {
    if (!dst || cap <= 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= (size_t)cap) {
        n = (size_t)cap - 1;
        /* 回退到字符边界：UTF-8 的续字节形如 10xxxxxx */
        while (n > 0 && (((unsigned char)src[n] & 0xC0) == 0x80)) n--;
        /* 头字节声明了一个装不下的完整序列时，连头一起去掉 */
        if (n > 0) {
            unsigned char lead = (unsigned char)src[n - 1];
            int need = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
            if ((size_t)(n - 1 + need) > (size_t)cap - 1) n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ------------------------------------------------------------------ */
/* 版本 / 架构 / 哈希                                                  */
/* ------------------------------------------------------------------ */

bool util_file_build(const char* path, char* out, int cap) {
    if (out && cap > 0) out[0] = '\0';
    if (!path || !path[0] || !out || cap <= 0) return false;

    WCHAR wpath[MAX_PATH * 2] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH * 2) <= 0) return false;

    DWORD dummy = 0;
    DWORD size = GetFileVersionInfoSizeW(wpath, &dummy);
    if (size == 0) return false;   /* 没链接资源，或资源里没有 VERSIONINFO */

    void* buf = malloc(size);
    if (!buf) return false;

    bool ok = false;
    if (GetFileVersionInfoW(wpath, 0, size, buf)) {
        VS_FIXEDFILEINFO* fi = NULL;
        UINT len = 0;
        if (VerQueryValueW(buf, L"\\", (LPVOID*)&fi, &len) &&
            fi && len >= sizeof(VS_FIXEDFILEINFO) &&
            fi->dwSignature == VS_FFI_SIGNATURE) {
            char tmp[48];
            _snprintf(tmp, sizeof(tmp), "%u.%u.%u.%u",
                      (unsigned)HIWORD(fi->dwFileVersionMS),
                      (unsigned)LOWORD(fi->dwFileVersionMS),
                      (unsigned)HIWORD(fi->dwFileVersionLS),
                      (unsigned)LOWORD(fi->dwFileVersionLS));
            tmp[sizeof(tmp) - 1] = '\0';
            util_utf8_copy(out, cap, tmp);
            ok = true;
        }
    }
    free(buf);
    return ok;
}

bool util_self_build(char* out, int cap) {
    char self[MAX_PATH * 2] = "";
    WCHAR wpath[MAX_PATH] = L"";
    if (!GetModuleFileNameW(NULL, wpath, MAX_PATH)) {
        if (out && cap > 0) out[0] = '\0';
        return false;
    }
    WideCharToMultiByte(CP_UTF8, 0, wpath, -1, self, sizeof(self), NULL, NULL);
    return util_file_build(self, out, cap);
}

const char* util_arch(void) {
#if defined(_M_X64) || defined(_M_AMD64)
    return "x64";
#elif defined(_M_ARM64)
    return "arm64";
#else
    return "x86";
#endif
}

bool util_sha256_file(const char* path, char* hex, int cap) {
    if (hex && cap > 0) hex[0] = '\0';
    if (!path || !path[0] || !hex || cap < 65) return false;

    WCHAR wpath[MAX_PATH * 2] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH * 2) <= 0) return false;

    FILE* f = NULL;
    if (_wfopen_s(&f, wpath, L"rb") != 0 || !f) return false;

    BCRYPT_ALG_HANDLE  hAlg  = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    PUCHAR  obj  = NULL;
    DWORD   objLen = 0, hashLen = 0, cb = 0;
    unsigned char digest[32];
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) goto done;
    if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH,
                          (PUCHAR)&objLen, sizeof(objLen), &cb, 0) != 0) goto done;
    obj = (PUCHAR)malloc(objLen);
    if (!obj) goto done;
    if (BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH,
                          (PUCHAR)&hashLen, sizeof(hashLen), &cb, 0) != 0) goto done;
    if (hashLen != 32) goto done;
    if (BCryptCreateHash(hAlg, &hHash, obj, objLen, NULL, 0, 0) != 0) goto done;

    {
        unsigned char buf[64 * 1024];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            if (BCryptHashData(hHash, buf, (ULONG)n, 0) != 0) goto done;
        }
        if (ferror(f)) goto done;   /* 读一半出错：结果不可信，别拿去比较 */
    }
    if (BCryptFinishHash(hHash, digest, 32, 0) != 0) goto done;

    for (int i = 0; i < 32; i++)
        _snprintf(hex + i * 2, 3, "%02x", digest[i]);
    hex[64] = '\0';
    ok = true;

done:
    if (hHash) BCryptDestroyHash(hHash);
    if (obj)   free(obj);
    if (hAlg)  BCryptCloseAlgorithmProvider(hAlg, 0);
    fclose(f);
    return ok;
}

bool util_random_bytes(unsigned char* out, int n) {
    if (!out || n <= 0) return false;
    BCRYPT_ALG_HANDLE hAlg = NULL;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_RNG_ALGORITHM, NULL, 0) != 0)
        return false;
    NTSTATUS st = BCryptGenRandom(hAlg, out, (ULONG)n, 0);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return st == 0;   /* STATUS_SUCCESS */
}

/* HMAC-SHA256：提供者打开时加 HMAC 标志，CreateHash 的 pbSecret 直接传
   原始密钥即可（不需要 GenerateSymmetricKey——那是为对称加密准备的；
   此前误走那条路并把同一块 obj 同时给 key 与 hash，CreateHash 失败）。
   用 CreateHash/HashData 老路径而不用 Win10+ 的 BCryptHash，保 Win7 目标。 */
bool util_hmac_sha256(const unsigned char* key, int keylen,
                      const unsigned char* data, int len,
                      unsigned char out32[32]) {
    if (!key || keylen <= 0 || !data || len < 0 || !out32) return false;
    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    PUCHAR obj = NULL;
    DWORD objLen = 0, hashLen = 0, cb = 0;
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) goto done;
    if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH,
                          (PUCHAR)&objLen, sizeof(objLen), &cb, 0) != 0) goto done;
    if (BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH,
                          (PUCHAR)&hashLen, sizeof(hashLen), &cb, 0) != 0) goto done;
    if (hashLen != 32) goto done;
    obj = (PUCHAR)malloc(objLen);
    if (!obj) goto done;
    if (BCryptCreateHash(hAlg, &hHash, obj, objLen,
                         (PUCHAR)key, (ULONG)keylen, 0) != 0) goto done;
    if (len > 0 && BCryptHashData(hHash, (PUCHAR)data, (ULONG)len, 0) != 0) goto done;
    if (BCryptFinishHash(hHash, out32, 32, 0) != 0) goto done;
    ok = true;

done:
    if (hHash) BCryptDestroyHash(hHash);
    if (obj) free(obj);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    return ok;
}

bool util_hmac_sha256_file(const char* path,
                           const unsigned char* key, int keylen,
                           char* hex, int cap) {
    if (hex && cap > 0) hex[0] = '\0';
    if (!path || !path[0] || !key || keylen <= 0 || !hex || cap < 65) return false;

    WCHAR wpath[MAX_PATH * 2] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH * 2) <= 0) return false;

    FILE* f = NULL;
    if (_wfopen_s(&f, wpath, L"rb") != 0 || !f) return false;

    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    PUCHAR obj = NULL;
    DWORD objLen = 0, hashLen = 0, cb = 0;
    unsigned char digest[32];
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) goto done;
    if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH,
                          (PUCHAR)&objLen, sizeof(objLen), &cb, 0) != 0) goto done;
    if (BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH,
                          (PUCHAR)&hashLen, sizeof(hashLen), &cb, 0) != 0) goto done;
    if (hashLen != 32) goto done;
    obj = (PUCHAR)malloc(objLen);
    if (!obj) goto done;
    /* 同 util_hmac_sha256：CreateHash 的 secret 直接传原始密钥 */
    if (BCryptCreateHash(hAlg, &hHash, obj, objLen,
                         (PUCHAR)key, (ULONG)keylen, 0) != 0) goto done;

    {
        unsigned char buf[64 * 1024];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            if (BCryptHashData(hHash, buf, (ULONG)n, 0) != 0) goto done;
        }
        if (ferror(f)) goto done;
    }
    if (BCryptFinishHash(hHash, digest, 32, 0) != 0) goto done;

    for (int i = 0; i < 32; i++)
        _snprintf(hex + i * 2, 3, "%02x", digest[i]);
    hex[64] = '\0';
    ok = true;

done:
    if (hHash) BCryptDestroyHash(hHash);
    if (obj) free(obj);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    fclose(f);
    return ok;
}

int util_vercmp(const char* a, const char* b) {
    int va[4] = { 0, 0, 0, 0 };
    int vb[4] = { 0, 0, 0, 0 };

    /* 加宽度限制：超长数字串喂 %d 是 UB（溢出）。版本号四段各限 6 位字符，
       足够覆盖到 999999 的构建号，超长的段按截断值参与比较但不溢出。 */
    if (a) sscanf(a, "%6d.%6d.%6d.%6d", &va[0], &va[1], &va[2], &va[3]);
    if (b) sscanf(b, "%6d.%6d.%6d.%6d", &vb[0], &vb[1], &vb[2], &vb[3]);

    for (int i = 0; i < 4; i++) {
        if (va[i] > vb[i]) return 1;
        if (va[i] < vb[i]) return -1;
    }
    return 0;
}
