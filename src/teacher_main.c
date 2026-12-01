#define UNICODE
#define _UNICODE

#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "util.h"
#include "lms_teacher.h"
#include "lms_db.h"
#include "lms_teachui.h"

static config_t g_cfg;
static char g_cfgPath[MAX_PATH];

int main(void) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 2;

    char cfgOverride[MAX_PATH] = "";
    int nArgs = 0;
    LPWSTR* argvW = CommandLineToArgvW(GetCommandLineW(), &nArgs);
    for (int i = 1; i < nArgs; i++) {
        char b[128] = "";
        if (WideCharToMultiByte(CP_UTF8, 0, argvW[i], -1, b, sizeof(b), NULL, NULL) == 0)
            continue;
        if (strcmp(b, "--config") == 0 && i + 1 < nArgs) {
            if (WideCharToMultiByte(CP_UTF8, 0, argvW[++i], -1,
                                    cfgOverride, sizeof(cfgOverride) - 1, NULL, NULL) == 0)
                cfgOverride[0] = '\0';
        }
    }
    LocalFree(argvW);

    util_ensure_program_dir();

    bool cfgCreated = false;
    if (cfgOverride[0]) {
        strncpy(g_cfgPath, cfgOverride, sizeof(g_cfgPath) - 1);
        g_cfgPath[sizeof(g_cfgPath) - 1] = '\0';
    } else {
        /* 只认 exe 同目录的 teacher.ini；不存在就现场生成。 */
        config_resolve_local("teacher.ini", ROLE_TEACHER, g_cfgPath, sizeof(g_cfgPath), &cfgCreated);
    }

    bool loaded = config_load(&g_cfg, g_cfgPath);
    if (!loaded) {
        /* 第一次运行：日志单独落到 teacher.log，避免和同机的学生端混在一起 */
        char prog[MAX_PATH] = "";
        GetEnvironmentVariableA("ProgramData", prog, sizeof(prog));
        _snprintf(g_cfg.log_file, sizeof(g_cfg.log_file),
                  "%s\\LANTimeSync\\teacher.log", prog);
        g_cfg.log_file[sizeof(g_cfg.log_file) - 1] = '\0';
    }
    g_cfg.role = ROLE_TEACHER;

    util_log_init(g_cfg.log_enabled ? g_cfg.log_file : NULL, g_cfg.log_level);
    if (cfgCreated)
        LOG_INFO("created default config next to exe: %s", g_cfgPath);
    else if (!loaded)
        LOG_WARN("config missing and cannot be created next to exe: %s (using defaults)", g_cfgPath);
    LOG_INFO("teacher.exe starting (port=%d, cfg=%s)", g_cfg.link.port, g_cfgPath);

    HANDLE mtx = util_single_instance("Local\\LANTimeSync.Teacher");
    if (!mtx) {
        HWND h = FindWindowW(L"LMSTeacherWnd", NULL);
        if (h) {
            ShowWindow(h, SW_SHOW);
            SetForegroundWindow(h);
        } else {
            LOG_INFO("another teacher.exe is already running");
        }
        WSACleanup();
        return 0;
    }

    if (!lms_teacher_start(NULL, &g_cfg, NULL, g_cfgPath))
        LOG_ERROR("teacher server failed to start");

    lms_teachui_set_standalone(true);
    if (!lms_teachui_open(&g_cfg, g_cfgPath, NULL)) {
        LOG_ERROR("teacher window create failed");
        lms_teacher_stop();
        CloseHandle(mtx);
        WSACleanup();
        return 1;
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    LOG_INFO("teacher.exe exiting");
    lms_teacher_stop();
    lms_db_close();     /* 显式关库：让 SQLite 收尾并释放文件锁，不靠进程退出兜底 */
    CloseHandle(mtx);
    WSACleanup();
    return 0;
}
