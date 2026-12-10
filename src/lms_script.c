#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "lms_script.h"
#include "lms_proto.h"
#include "lms_scrrun.h"
#include "util.h"

/* 当前登记的脚本。UI 线程独占访问，不加锁。 */
static lms_script_pkg_t s_pkg;
static bool s_has = false;

int lms_script_set_file(const char* path, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!path || !path[0]) {
        if (err) _snprintf(err, errcap, "路径无效");
        return -1;
    }

    WCHAR wpath[MAX_PATH * 2] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH * 2) <= 0) {
        if (err) _snprintf(err, errcap, "路径无效");
        return -1;
    }
    if (!lms_scr_path_is_script(wpath)) {
        if (err) _snprintf(err, errcap, "只支持 .ps1 / .bat / .cmd 脚本");
        return 0;
    }

    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &fa)) {
        if (err) _snprintf(err, errcap, "文件不存在或没有访问权限");
        return -1;
    }
    if (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (err) _snprintf(err, errcap, "选的不是文件");
        return -1;
    }
    long long size = ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    if (size <= 0) {
        if (err) _snprintf(err, errcap, "文件是空的");
        return -1;
    }
    if (size > LMS_SCRIPT_MAX_SIZE) {
        if (err) _snprintf(err, errcap, "脚本超过 32MB 上限");
        return -2;
    }

    char sha[65] = "";
    if (!util_sha256_file(path, sha, sizeof(sha))) {
        if (err) _snprintf(err, errcap, "计算校验值失败");
        return -1;
    }

    memset(&s_pkg, 0, sizeof(s_pkg));
    util_utf8_copy(s_pkg.path, sizeof(s_pkg.path), path);

    /* 纯文件名（分隔符两种都认）+ 小写扩展名 */
    const char* base = path;
    for (const char* p = path; *p; p++)
        if (*p == '\\' || *p == '/') base = p + 1;
    util_utf8_copy(s_pkg.name, sizeof(s_pkg.name), base);
    const char* dot = strrchr(base, '.');
    if (dot) {
        for (int i = 0; dot[i] && i < (int)sizeof(s_pkg.ext) - 1; i++)
            s_pkg.ext[i] = (char)tolower((unsigned char)dot[i]);
    }
    s_pkg.size = size;
    util_utf8_copy(s_pkg.sha256, sizeof(s_pkg.sha256), sha);
    s_has = true;

    LOG_INFO("script: registered %s (%lld bytes, sha256 %.8s...)",
             path, size, sha);
    return 1;
}

const lms_script_pkg_t* lms_script_pkg(void) {
    return s_has ? &s_pkg : NULL;
}

void lms_script_clear(void) {
    memset(&s_pkg, 0, sizeof(s_pkg));
    s_has = false;
}
