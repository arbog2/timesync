#define UNICODE
#define _UNICODE

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lms_studentcfg.h"
#include "lms_agent.h"
#include "util.h"

#define IDC_SC_HOST      4201
#define IDC_SC_PORT      4202
#define IDC_SC_TOKEN     4203
#define IDC_SC_HB        4204
#define IDC_SC_STATUS    4205
#define IDC_SC_LOCAL     4206
#define IDC_SC_SAVE      4207
#define IDC_SC_CANCEL    4208

static HWND s_main;
static HWND s_dlg;
static config_t* s_cfg;
static char s_cfgPath[MAX_PATH];
static HFONT s_font;

static void u2w(const char* s, WCHAR* out, int cap) {
    out[0] = L'\0';
    if (!s || cap <= 0) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
    out[cap - 1] = L'\0';
}

static void get_u8(HWND p, int id, char* out, int cap) {
    static WCHAR w[1024];
    w[0] = 0;
    GetDlgItemTextW(p, id, w, 1024);
    out[0] = '\0';
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}

static int get_int(HWND p, int id, int def) {
    WCHAR w[32] = L"";
    GetDlgItemTextW(p, id, w, 32);
    return w[0] ? _wtoi(w) : def;
}

static HWND mk_label(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, L"STATIC", t, WS_CHILD | WS_VISIBLE | SS_LEFT,
                             x, y, w, h, p, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    return c;
}

static HWND mk_edit(HWND p, int id, int x, int y, int w, int h, DWORD style) {
    HWND c = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | style,
                             x, y, w, h, p, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    return c;
}

static HWND mk_button(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, L"BUTTON", t, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                             x, y, w, h, p, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    return c;
}

static HWND mk_group(HWND p, const WCHAR* t, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, L"BUTTON", t, WS_CHILD | WS_VISIBLE | BS_GROUPBOX,
                             x, y, w, h, p, NULL, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    return c;
}

static void refresh_status(HWND hwnd) {
    WCHAR w[256];
    _snwprintf(w, 256, L"连接：%s",
               lms_agent_connected() ? L"已连接教师机" : L"未连接（正在重试）");
    w[255] = 0;
    SetWindowTextW(GetDlgItem(hwnd, IDC_SC_STATUS), w);

    char host[64] = "", ip[46] = "";
    lms_agent_identity(host, sizeof(host), ip, sizeof(ip));
    WCHAR wh[64], wi[64];
    u2w(host, wh, 64);
    u2w(ip, wi, 64);
    _snwprintf(w, 256, L"本机：%s / %s", wh[0] ? wh : L"-", wi[0] ? wi : L"-");
    w[255] = 0;
    SetWindowTextW(GetDlgItem(hwnd, IDC_SC_LOCAL), w);
}

static void save_and_close(HWND hwnd) {
    char host[128] = "", token[64] = "";
    get_u8(hwnd, IDC_SC_HOST, host, sizeof(host));
    get_u8(hwnd, IDC_SC_TOKEN, token, sizeof(token));
    int port = get_int(hwnd, IDC_SC_PORT, 8900);
    int hb = get_int(hwnd, IDC_SC_HB, 10);

    if (!host[0]) {
        MessageBoxW(hwnd, L"教师机地址不能为空。", L"提示", MB_ICONWARNING);
        return;
    }
    if (port < 1 || port > 65535) {
        MessageBoxW(hwnd, L"端口必须在 1-65535 之间。", L"提示", MB_ICONWARNING);
        return;
    }
    if (hb < 1 || hb > 3600) hb = 10;

    util_state_lock();
    strncpy(s_cfg->link.host, host, sizeof(s_cfg->link.host) - 1);
    s_cfg->link.host[sizeof(s_cfg->link.host) - 1] = '\0';
    s_cfg->link.port = port;
    strncpy(s_cfg->link.token, token, sizeof(s_cfg->link.token) - 1);
    s_cfg->link.token[sizeof(s_cfg->link.token) - 1] = '\0';
    s_cfg->link.hb_sec = hb;
    util_state_unlock();

    if (!config_save(s_cfg, s_cfgPath)) {
        MessageBoxW(hwnd, L"保存配置失败。", L"错误", MB_ICONERROR);
        return;
    }

    LOG_INFO("student settings saved: teacher=%s:%d token=%s hb=%d",
             host, port, token[0] ? "(set)" : "(none)", hb);

    lms_agent_reconnect();
    MessageBoxW(hwnd, L"已保存，正在按新地址重连。", L"机房设置", MB_ICONINFORMATION);
    DestroyWindow(hwnd);
}

static LRESULT CALLBACK ScProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        if (!s_font) {
            HDC dc = GetDC(NULL);
            int dpi = GetDeviceCaps(dc, LOGPIXELSY);
            ReleaseDC(NULL, dc);
            s_font = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
        }

        mk_group(hwnd, L"教师机连接", 12, 10, 516, 202);
        mk_label(hwnd, IDC_SC_STATUS, L"连接：--", 24, 30, 480, 20);
        mk_label(hwnd, IDC_SC_LOCAL, L"本机：--", 24, 52, 480, 20);

        mk_label(hwnd, 0, L"教师机地址", 24, 86, 80, 20);
        mk_edit(hwnd, IDC_SC_HOST, 112, 82, 260, 24, 0);
        mk_label(hwnd, 0, L"端口", 392, 86, 36, 20);
        mk_edit(hwnd, IDC_SC_PORT, 432, 82, 72, 24, ES_NUMBER);

        mk_label(hwnd, 0, L"共享密钥", 24, 118, 80, 20);
        mk_edit(hwnd, IDC_SC_TOKEN, 112, 114, 260, 24, ES_PASSWORD);
        mk_label(hwnd, 0, L"心跳(秒)", 392, 118, 60, 20);
        mk_edit(hwnd, IDC_SC_HB, 456, 114, 48, 24, ES_NUMBER);

        mk_label(hwnd, 0,
                 L"保存后立即断开当前连接并按新地址重连；密钥要和教师端一致。",
                 24, 152, 480, 20);
        mk_label(hwnd, 0,
                 L"教师端默认监听 8900。地址可以是 IP，也可以是机器名。",
                 24, 174, 480, 20);

        mk_button(hwnd, IDC_SC_SAVE, L"保存并重连", 288, 224, 120, 32);
        mk_button(hwnd, IDC_SC_CANCEL, L"取消", 420, 224, 90, 32);

        WCHAR w[128];
        u2w(s_cfg->link.host, w, 128);
        SetDlgItemTextW(hwnd, IDC_SC_HOST, w);
        SetDlgItemInt(hwnd, IDC_SC_PORT, s_cfg->link.port, FALSE);
        u2w(s_cfg->link.token, w, 64);
        SetDlgItemTextW(hwnd, IDC_SC_TOKEN, w);
        SetDlgItemInt(hwnd, IDC_SC_HB, s_cfg->link.hb_sec > 0 ? s_cfg->link.hb_sec : 10, FALSE);

        refresh_status(hwnd);
        SetTimer(hwnd, 1, 1000, NULL);
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) refresh_status(hwnd);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_SC_SAVE: save_and_close(hwnd); return 0;
        case IDC_SC_CANCEL: DestroyWindow(hwnd); return 0;
        default: break;
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        s_dlg = NULL;
        if (s_main) {
            EnableWindow(s_main, TRUE);
            SetForegroundWindow(s_main);
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void lms_studentcfg_open(HWND main, config_t* cfg, const char* cfgPath) {
    if (s_dlg) {
        SetForegroundWindow(s_dlg);
        return;
    }
    if (!cfg) return;

    s_main = main;
    s_cfg = cfg;
    s_cfgPath[0] = '\0';
    if (cfgPath) {
        strncpy(s_cfgPath, cfgPath, sizeof(s_cfgPath) - 1);
        s_cfgPath[sizeof(s_cfgPath) - 1] = '\0';
    }

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = ScProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSStudentCfg";
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassW(&wc);

    RECT pr;
    if (!main || !GetWindowRect(main, &pr))
        SetRect(&pr, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    int w = 540, h = 310;
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    if (main) EnableWindow(main, FALSE);
    s_dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LMSStudentCfg", L"机房设置（学生端）",
                            WS_POPUP | WS_CAPTION | WS_SYSMENU,
                            x, y, w, h, main, NULL, GetModuleHandleW(NULL), NULL);
    if (!s_dlg) {
        if (main) EnableWindow(main, TRUE);
        return;
    }
    ShowWindow(s_dlg, SW_SHOW);
    SetForegroundWindow(s_dlg);
}
