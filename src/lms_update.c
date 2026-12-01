#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "lms_update.h"
#include "util.h"

/* 教师端登记的两个更新包（x64 / x86）。UI 线程独占访问，不加锁。 */
static lms_pkg_t s_pkgs[LMS_PKG_SLOTS];
static int       s_n = 0;

typedef struct { WORD lang; WORD cp; } langcp_t;

static bool to_wide(const char* path, WCHAR* out, int cch) {
    out[0] = L'\0';
    if (!path || !path[0]) return false;
    return MultiByteToWideChar(CP_UTF8, 0, path, -1, out, cch) > 0;
}

/* 从 PE 头读目标架构。不认识的机器类型返回 false。 */
static bool pe_arch(const WCHAR* wpath, char* out, int cap) {
    out[0] = '\0';
    FILE* f = NULL;
    if (_wfopen_s(&f, wpath, L"rb") != 0 || !f) return false;

    bool ok = false;
    IMAGE_DOS_HEADER dos;
    if (fread(&dos, sizeof(dos), 1, f) == 1 &&
        dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0) {
        if (_fseeki64(f, dos.e_lfanew, SEEK_SET) == 0) {
            DWORD sig = 0;
            IMAGE_FILE_HEADER fh;
            if (fread(&sig, sizeof(sig), 1, f) == 1 && sig == IMAGE_NT_SIGNATURE &&
                fread(&fh, sizeof(fh), 1, f) == 1) {
                const char* a = NULL;
                switch (fh.Machine) {
                case IMAGE_FILE_MACHINE_AMD64: a = "x64";   break;
                case IMAGE_FILE_MACHINE_I386:  a = "x86";   break;
                case IMAGE_FILE_MACHINE_ARM64: a = "arm64"; break;
                default: break;
                }
                if (a) {
                    strncpy(out, a, (size_t)cap - 1);
                    out[cap - 1] = '\0';
                    ok = true;
                }
            }
        }
    }
    fclose(f);
    return ok;
}

/* 资源里的 OriginalFilename。用它挡掉"误选 teacher.exe"——两者架构相同，
   光比架构分不出来，推错了学生机就变成教师端界面。 */
static bool pe_original_name(const WCHAR* wpath, char* out, int cap) {
    out[0] = '\0';
    DWORD dummy = 0;
    DWORD size = GetFileVersionInfoSizeW(wpath, &dummy);
    if (size == 0) return false;

    void* buf = malloc(size);
    if (!buf) return false;

    if (GetFileVersionInfoW(wpath, 0, size, buf)) {
        langcp_t* tr = NULL;
        UINT cb = 0;
        if (VerQueryValueW(buf, L"\\VarFileInfo\\Translation", (LPVOID*)&tr, &cb) &&
            tr && cb >= sizeof(langcp_t)) {
            UINT n = cb / sizeof(langcp_t);
            for (UINT i = 0; i < n && !out[0]; i++) {
                WCHAR sub[128];
                _snwprintf(sub, 128, L"\\StringFileInfo\\%04x%04x\\OriginalFilename",
                           tr[i].lang, tr[i].cp);
                sub[127] = L'\0';

                WCHAR* val = NULL;
                UINT vl = 0;
                if (VerQueryValueW(buf, sub, (LPVOID*)&val, &vl) && val && vl) {
                    char a[128] = "";
                    WideCharToMultiByte(CP_UTF8, 0, val, -1, a, sizeof(a), NULL, NULL);
                    util_utf8_copy(out, cap, a);
                }
            }
        }
    }
    free(buf);
    return out[0] != '\0';
}

int lms_update_set_pkg(const char* path, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';

    WCHAR wpath[MAX_PATH * 2] = L"";
    if (!to_wide(path, wpath, MAX_PATH * 2)) {
        if (err) _snprintf(err, errcap, "路径无效");
        return -1;
    }
    if (GetFileAttributesW(wpath) == INVALID_FILE_ATTRIBUTES) {
        if (err) _snprintf(err, errcap, "文件不存在或没有访问权限");
        return -1;
    }

    char arch[8] = "";
    if (!pe_arch(wpath, arch, sizeof(arch))) {
        if (err) _snprintf(err, errcap, "不是有效的 Windows 可执行文件");
        return 0;
    }

    char orig[128] = "";
    if (pe_original_name(wpath, orig, sizeof(orig)) && _stricmp(orig, "timesync.exe") != 0) {
        if (err) _snprintf(err, errcap, "这是 %s，不是学生端安装包（应为 timesync.exe）", orig);
        return 0;
    }
    if (!orig[0]) {
        /* 连版本信息都没有的 exe：无从判断来源，直接拒绝。学生端一定有。 */
        if (err) _snprintf(err, errcap, "缺少版本信息，无法确认是学生端安装包");
        return 0;
    }

    char build[32] = "";
    if (!util_file_build(path, build, sizeof(build))) {
        if (err) _snprintf(err, errcap, "读不到文件版本号");
        return 0;
    }

    char sha[65] = "";
    if (!util_sha256_file(path, sha, sizeof(sha))) {
        if (err) _snprintf(err, errcap, "计算校验值失败");
        return -1;
    }

    /* 同一架构只留一个：重新选 x64 包就覆盖上一个 x64 包 */
    int slot = -1;
    for (int i = 0; i < s_n; i++)
        if (_stricmp(s_pkgs[i].arch, arch) == 0) { slot = i; break; }
    if (slot < 0) {
        if (s_n >= LMS_PKG_SLOTS) {
            if (err) _snprintf(err, errcap,
                "最多同时挂两种架构的包，请先清空（当前有 %s）", s_pkgs[0].arch);
            return -3;
        }
        slot = s_n++;
    }

    lms_pkg_t* p = &s_pkgs[slot];
    memset(p, 0, sizeof(*p));
    util_utf8_copy(p->path, sizeof(p->path), path);
    util_utf8_copy(p->build, sizeof(p->build), build);
    util_utf8_copy(p->arch, sizeof(p->arch), arch);
    util_utf8_copy(p->sha256, sizeof(p->sha256), sha);

    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(wpath, GetFileExInfoStandard, &fa)) {
        p->size = ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    }

    LOG_INFO("update: package %s (%s, %lld bytes, sha256 %.8s...)",
             path, build, p->size, sha);
    return 1;
}

const lms_pkg_t* lms_update_pkg_for(const char* arch) {
    if (!arch || !arch[0]) return NULL;
    for (int i = 0; i < s_n; i++)
        if (_stricmp(s_pkgs[i].arch, arch) == 0) return &s_pkgs[i];
    return NULL;
}

int lms_update_pkg_count(void) { return s_n; }

const lms_pkg_t* lms_update_pkg_at(int i) {
    if (i < 0 || i >= s_n) return NULL;
    return &s_pkgs[i];
}

void lms_update_clear(void) {
    memset(s_pkgs, 0, sizeof(s_pkgs));
    s_n = 0;
}
