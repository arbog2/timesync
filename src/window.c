#define UNICODE
#define _UNICODE
#include <winsock2.h>
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>
#include <time.h>

#include "window.h"
#include "resource.h"
#include "auth.h"
#include "config.h"
#include "startup.h"
#include "task.h"
#include "timeset.h"
#include "util.h"
#include "version.h"
#include "service.h"
#include "ntpserver.h"
#include "watermark.h"
#include "cguard.h"
#include "trayguard.h"
#include "netguard.h"
#include "lms_studentcfg.h"
#include "lms_notify.h"

// ---- 内部状态 ----
static config_t*     s_cfg = NULL;
static task_state_t* s_state = NULL;
static char          s_cfgPath[MAX_PATH] = "";
static char          s_exeDir[MAX_PATH] = "";
static HWND          s_hMain = NULL;
static HFONT         s_hFont = NULL;

#define WM_TRAYICON (WM_APP + 100)
#define ID_TRAY     1
#define TIMER_STATUS 1
#define TIMER_WM_CHECK 96
#define TIMER_TRAY_RETRY 97
#define TIMER_ONCE_RESULT 98

/* 水印自检间隔。切主题/explorer 重排 Z 序是低频事件，5 秒足够快，
   又不至于让"遍历一次 Z 序"变成可测的负担。 */
#define WM_CHECK_MS 5000
/* 开机自启时计划任务往往跑在 Explorer/任务栏就绪之前，此时 NIM_ADD 直接失败。
   每 3 秒重试一次直到加上为止；开销只是一次 Shell_NotifyIcon 调用。 */
#define TRAY_RETRY_MS 3000
/* 提权 --once 的结果回传：300ms 一轮，最多 100 轮（30s）。
   UAC 确认 + 子进程启动 + 3 次采样（每轮最长 timeout_ms）远小于这个上限，
   上限只用来兜住"子进程被拦在别处 / 崩溃"的死等。 */
#define ONCE_RESULT_MAX_TRIES 100
#define WM_SVC_DONE  (WM_APP + 101)
#define WM_NTP_DONE  (WM_APP + 102)
#define WM_STARTUP_DONE (WM_APP + 103)

/* 开机自启动的增删在后台线程里做。
   过去它直接跑在 UI 线程上：startup_set(true/false) 内部要串行调
   2~3 次 schtasks（每次最长等 8 秒），勾选时还会对 schtasks.exe 弹一次
   UAC——界面会冻结十几秒，而且用户看到的是"任务计划程序"请求授权而不是
   本程序，容易误判成中病毒。搬进工作线程后前台不卡，
   与 svc_launch / ntp_launch 同一套模式。 */
typedef struct { HWND hwnd; bool enable; DWORD result; DWORD err; } startup_job_t;
static volatile LONG s_startupBusy = 0;

static volatile LONG s_svcBusy = 0;

/* ---- 标签页布局：页面号、控件注册表、页面原点 ----
   声明放在这里（而不是 build_ui 旁边），因为 refresh_service_status /
   refresh_ntp_status 要用 s_curPage 判断"这些按钮当前该不该显示"。

   控件仍然全部是主窗口的直接子窗口：整个文件里到处是 GetDlgItem(hwnd, IDC_xxx)，
   挂到子页窗口上会让它们全部失效。代价是切换页要自己 ShowWindow，
   并且任何"按状态显隐"的逻辑都要再叠一层页面判断。 */
enum { PAGE_SYNC = 0, PAGE_SERVICE, PAGE_NETLOCK, PAGE_SECURITY,
       PAGE_STARTUP, PAGE_WATERMARK, PAGE_TOOLS, PAGE_COUNT };
#define PAGE_FIXED (-1)          /* 底部固定条：任何页都显示 */

#define TAB_X 12
#define TAB_Y 8
#define TAB_W 616
#define TAB_H 372

typedef struct { HWND h; int page; } ctrl_rec_t;
static ctrl_rec_t s_ctrls[160];
static int  s_ctrlCount = 0;
static int  s_pageOX = 0, s_pageOY = 0;   /* 内容区相对窗口原点的偏移 */
static int  s_curPage = PAGE_SYNC;
static HWND s_hTab = NULL;
static int  s_buildPage = PAGE_FIXED;     /* 建控件时的当前页 */

/* 提权 --once 子进程的结果文件与轮询状态（仅 UI 线程访问） */
static WCHAR s_onceResult[MAX_PATH] = L"";
static int   s_onceTries = 0;

/* 托盘图标状态（仅 UI 线程访问）。
   s_trayAdded 为 FALSE 期间 TIMER_TRAY_RETRY 会持续重试 NIM_ADD，
   覆盖"开机时 Explorer 尚未就绪"与"explorer 崩溃重启"两种情形。 */
static BOOL  s_trayAdded = FALSE;
static HICON s_hTrayIcon = NULL;
/* RegisterWindowMessage 的进程内缓存：TaskbarCreated（任务栏重建广播）与
   LANTimeSync_ShowWindow（单实例唤起）。同一字符串在各进程内返回值相同，
   可跨进程用作消息 ID。 */
static UINT  s_msgTaskbarCreated = 0;
static UINT  s_msgShowWindow = 0;

/* 状态栏刷新：定义在文件后部，poll_once_result 要用它提前回填界面 */
static void refresh_status(HWND hwnd);

typedef enum { SVC_OP_INSTALL = 1, SVC_OP_UNINSTALL, SVC_OP_START, SVC_OP_STOP } svc_op_t;
typedef struct { HWND hwnd; svc_op_t op; DWORD result; DWORD err; } svc_job_t;

// ---- 本机时钟服务 (W32Time NTP Server) ----
static volatile LONG s_ntpBusy = 0;
typedef enum { NTP_OP_ENABLE = 1, NTP_OP_DISABLE, NTP_OP_CHECK } ntp_op_t;
typedef struct { HWND hwnd; ntp_op_t op; DWORD result; DWORD err; ntp_state_t st; } ntp_job_t;

static void ensure_font(HWND hwnd) {
    if (s_hFont) return;
    HDC hdc = GetDC(hwnd);
    int dpi = GetDeviceCaps(hdc, LOGPIXELSY);
    ReleaseDC(hwnd, hdc);
    int h = -MulDiv(9, dpi, 72);
    s_hFont = CreateFontW(h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    if (!s_hFont)
        s_hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
}

// ---- helpers ----
static void utf8_to_w(const char* s, WCHAR* out, int cap) {
    if (!out || cap <= 0) return;
    if (!s || !s[0]) { out[0]=L'\0'; return; }
    /* 转换失败（含空间不足）时不写入任何内容，必须显式置空，
       否则调用方会读到未初始化的栈缓冲。 */
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap) == 0)
        out[0]=L'\0';
}
static void w_to_utf8(const WCHAR* w, char* out, int cap) {
    if (!out || cap <= 0) return;
    if (!w || !w[0]) { out[0]='\0'; return; }
    /* WideCharToMultiByte 空间不足时返回 0 且一个字节都不写；
       忽略返回值会让调用方对未初始化的 tmp 做 strlen。 */
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL) == 0)
        out[0]='\0';
}
static int w_to_int(const WCHAR* w, int def) {
    if (!w || !w[0]) return def;
    WCHAR* end; long v = wcstol(w, &end, 10);
    if (end==w) return def;
    return (int)v;
}
static void open_path_w(const WCHAR* p) {
    ShellExecuteW(NULL, L"open", p, NULL, NULL, SW_SHOWNORMAL);
}
static void show_info(const WCHAR* msg, const WCHAR* title) {
    MessageBoxW(s_hMain, msg, title, MB_OK | MB_ICONINFORMATION);
}
static void show_err(const WCHAR* msg, const WCHAR* title) {
    MessageBoxW(s_hMain, msg, title, MB_OK | MB_ICONWARNING);
}
/* 读一个 UTF-8 文本文件到 buf；文件不存在或读失败时 buf 置空串。
   结果文件由子进程以字节模式写出，无需转码即可按 UTF-8 解析。 */
static void wchar_to_utf8_file(const WCHAR* wpath, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    FILE* f = NULL;
    _wfopen_s(&f, wpath, L"rb");
    if (!f) return;
    size_t n = fread(out, 1, cap - 1, f);
    out[n] = '\0';
    fclose(f);
}

// ---- 文件/目录操作 ----
static void do_open_dir_gui(void) {
    WCHAR wdir[MAX_PATH]=L"";
    utf8_to_w(s_exeDir, wdir, MAX_PATH);
    if (GetFileAttributesW(wdir)==INVALID_FILE_ATTRIBUTES) {
        show_err(L"程序目录不存在。", L"提示");
        return;
    }
    open_path_w(wdir);
}
static void do_view_log_gui(void) {
    if (!s_cfg || !s_cfg->log_file[0]) {
        show_info(L"未配置日志文件。\n请在配置中设置日志路径。", L"提示");
        return;
    }
    WCHAR wpath[MAX_PATH]=L"";
    utf8_to_w(s_cfg->log_file, wpath, MAX_PATH);
    if (GetFileAttributesW(wpath)==INVALID_FILE_ATTRIBUTES) {
        WCHAR msg[MAX_PATH+96];
        _snwprintf(msg, MAX_PATH+96, L"日志文件不存在：\n%s\n\n请确认已开启日志且程序有写入权限。", wpath);
        msg[MAX_PATH+95]=L'\0';
        show_info(msg, L"提示");
        return;
    }
    /* 日志开了、文件也在，但当前进程根本没打开成功（最常见是标准用户
       撞上由 SYSTEM 先建的文件/目录权限）：util_log_init 只能静默降级，
       这里把这件事说出来，否则用户只会看到日志不更新却完全看不出原因。 */
    if (s_cfg->log_enabled && !util_log_active()) {
        WCHAR msg[512];
        _snwprintf(msg, 512, L"注意：本进程当前无法写入该日志文件（可能是权限或磁盘问题）。\n\n路径：%s", wpath);
        msg[511] = L'\0';
        show_info(msg, L"提示");
    }
    open_path_w(wpath);
}

static void do_edit_config_gui(void) {
    WCHAR wpath[MAX_PATH]=L"";
    utf8_to_w(s_cfgPath, wpath, MAX_PATH);
    if (!wpath[0]) { show_err(L"未找到配置文件路径。", L"错误"); return; }
    if (GetFileAttributesW(wpath)==INVALID_FILE_ATTRIBUTES) {
        WCHAR wdir[MAX_PATH]=L""; wcscpy(wdir, wpath);
        WCHAR* bs = wcsrchr(wdir, L'\\');
        if (bs) { *bs=L'\0'; CreateDirectoryW(wdir, NULL); }
        /* 和启动时自动生成用同一份模板，避免两处配置内容不一致。
           路径仍是 s_cfgPath（exe 同目录的 student.ini），不写到别处。 */
        char apath[MAX_PATH * 2] = "";
        w_to_utf8(wpath, apath, (int)sizeof(apath));
        config_write_default(apath, ROLE_STUDENT);
    }
    HINSTANCE r = ShellExecuteW(NULL, L"open", wpath, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) ShellExecuteW(NULL, L"open", L"notepad.exe", wpath, NULL, SW_SHOWNORMAL);
}
LRESULT CALLBACK AboutWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

/* "关于"对话框的两个字体句柄。Win32 控件不拥有通过 WM_SETFONT 收到的字体，
   应用负责销毁——过去这里只借不还，每开一次"关于"泄漏 2 个 GDI 句柄；
   常驻托盘进程反复打开就会攒到 GDI 上限（约 10000/进程），之后
   CreateFontW 等分配开始失败，表现为字体回退、绘制异常。
   句柄在窗口关闭后由 do_about_gui 统一释放，WM_DESTROY 里不再碰
   （重复 DeleteObject 同一个句柄是未定义行为）。 */
typedef struct { HFONT plain; HFONT bold; } about_fonts_t;

static void do_about_gui(void) {
    const WCHAR* cls = L"LANTimeSyncAboutDlg";
    UnregisterClassW(cls, GetModuleHandleW(NULL));
    WNDCLASSW wc; memset(&wc,0,sizeof(wc));
    wc.lpfnWndProc = AboutWndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = cls;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE+1);
    INITCOMMONCONTROLSEX icc; icc.dwSize=sizeof(icc); icc.dwICC=ICC_LINK_CLASS;
    InitCommonControlsEx(&icc);
    RegisterClassW(&wc);

    about_fonts_t fonts; memset(&fonts, 0, sizeof(fonts));
    fonts.plain = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                               L"Microsoft YaHei UI");
    if (!fonts.plain) fonts.plain = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    fonts.bold = CreateFontW(-12, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                             L"Microsoft YaHei UI");

    int W=380, H=200;
    RECT rc={0,0,W,H}; AdjustWindowRect(&rc, WS_CAPTION|WS_SYSMENU|WS_POPUP, FALSE);
    int winW=rc.right-rc.left, winH=rc.bottom-rc.top;
    int sx=(GetSystemMetrics(SM_CXSCREEN)-winW)/2;
    int sy=(GetSystemMetrics(SM_CYSCREEN)-winH)/2;
    HWND hwnd = CreateWindowExW(0, cls, L"关于 LAN Time Sync",
                                WS_CAPTION|WS_SYSMENU|WS_POPUP|WS_VISIBLE,
                                sx, sy, winW, winH, s_hMain, NULL, GetModuleHandleW(NULL), &fonts);
    if (!hwnd) {
        if (fonts.plain != GetStockObject(DEFAULT_GUI_FONT)) DeleteObject(fonts.plain);
        if (fonts.bold && fonts.bold != GetStockObject(DEFAULT_GUI_FONT)) DeleteObject(fonts.bold);
        return;
    }
    EnableWindow(s_hMain, FALSE);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsWindow(hwnd) && IsDialogMessageW(hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (!IsWindow(hwnd)) break;
    }
    MSG tmp; while (PeekMessageW(&tmp,NULL,WM_QUIT,WM_QUIT,PM_REMOVE)) { if(tmp.wParam==0) PostQuitMessage(0); }
    EnableWindow(s_hMain, TRUE);
    SetForegroundWindow(s_hMain);
    UnregisterClassW(cls, GetModuleHandleW(NULL));
    /* 窗口已销毁，字体安全释放。GetStockObject 返回的是共享库存对象，不能删 */
    if (fonts.plain != GetStockObject(DEFAULT_GUI_FONT)) DeleteObject(fonts.plain);
    if (fonts.bold && fonts.bold != GetStockObject(DEFAULT_GUI_FONT)) DeleteObject(fonts.bold);
}

LRESULT CALLBACK AboutWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW* cs=(CREATESTRUCTW*)lp;
            /* 字体由 do_about_gui 创建并随窗口关闭释放；这里只借用不销毁 */
            about_fonts_t* fonts = (about_fonts_t*)cs->lpCreateParams;
            HFONT hf = fonts ? fonts->plain : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
            HFONT hfBold = fonts ? fonts->bold : NULL;
            HWND s1=CreateWindowW(L"STATIC",L"LAN Time Sync",WS_CHILD|WS_VISIBLE|SS_CENTER,16,16,348,20,hwnd,NULL,GetModuleHandleW(NULL),NULL);
            if(hfBold) SendMessageW(s1,WM_SETFONT,(WPARAM)hfBold,TRUE);
            HWND s2=CreateWindowW(L"STATIC",L"局域网强制时钟同步（SNTP over UDP）",WS_CHILD|WS_VISIBLE|SS_CENTER,16,38,348,16,hwnd,NULL,GetModuleHandleW(NULL),NULL);
            SendMessageW(s2,WM_SETFONT,(WPARAM)hf,TRUE);
            /* 版本号直接从 version.h 拼，不读资源也不写死：
               教师端/学生端同一份宏，两边永远一致。 */
            WCHAR wver[64] = L"";
            _snwprintf(wver, 64, L"版本 %u.%u.%u.%u",
                       APP_VER_MAJOR, APP_VER_MINOR, APP_VER_PATCH, APP_VER_BUILD);
            wver[63] = L'\0';
            HWND sVer=CreateWindowW(L"STATIC",wver,WS_CHILD|WS_VISIBLE|SS_CENTER,16,60,348,16,hwnd,NULL,GetModuleHandleW(NULL),NULL);
            SendMessageW(sVer,WM_SETFONT,(WPARAM)hf,TRUE);
            HWND s3=CreateWindowW(L"STATIC",L"作者：arbog",WS_CHILD|WS_VISIBLE|SS_CENTER,16,82,348,16,hwnd,NULL,GetModuleHandleW(NULL),NULL);
            SendMessageW(s3,WM_SETFONT,(WPARAM)hf,TRUE);
            HWND s4=CreateWindowW(L"STATIC",L"江苏高中信息技术",WS_CHILD|WS_VISIBLE|SS_CENTER,16,102,348,16,hwnd,NULL,GetModuleHandleW(NULL),NULL);
            SendMessageW(s4,WM_SETFONT,(WPARAM)hf,TRUE);
            // 可点击链接：优先用 SysLink，失败回退为普通 Static + 手型光标
            INITCOMMONCONTROLSEX icc2; icc2.dwSize=sizeof(icc2); icc2.dwICC=ICC_LINK_CLASS; InitCommonControlsEx(&icc2);
            // SysLink 无居中样式，用父窗口宽度与链接文本宽度计算居中 x
            const WCHAR* aboutUrl = L"https://pd.qq.com/g/656378514005520142";
            int linkW = 0; { HDC hdcLink=GetDC(hwnd); HFONT old=(HFONT)SelectObject(hdcLink,hf); SIZE sz; GetTextExtentPoint32W(hdcLink, aboutUrl, (int)wcslen(aboutUrl), &sz); SelectObject(hdcLink,old); ReleaseDC(hwnd,hdcLink); linkW=sz.cx+8; }
            int linkX = (380 - linkW)/2; if(linkX<16) linkX=16;
            HWND link=CreateWindowW(WC_LINK,L"<a href=\"https://pd.qq.com/g/656378514005520142\">https://pd.qq.com/g/656378514005520142</a>",WS_CHILD|WS_VISIBLE|WS_TABSTOP,linkX,126,linkW,16,hwnd,(HMENU)1001,GetModuleHandleW(NULL),NULL);
            if(!link) {
                link=CreateWindowW(L"STATIC",L"https://pd.qq.com/g/656378514005520142",WS_CHILD|WS_VISIBLE|SS_CENTER|SS_NOTIFY,16,126,348,16,hwnd,(HMENU)1001,GetModuleHandleW(NULL),NULL);
                SendMessageW(link,WM_SETFONT,(WPARAM)hf,TRUE);
            } else {
                SendMessageW(link,WM_SETFONT,(WPARAM)hf,TRUE);
            }
            HWND ok=CreateWindowW(L"BUTTON",L"确定",WS_CHILD|WS_VISIBLE|BS_DEFPUSHBUTTON|WS_TABSTOP,154,158,72,24,hwnd,(HMENU)IDOK,GetModuleHandleW(NULL),NULL);
            SendMessageW(ok,WM_SETFONT,(WPARAM)hf,TRUE);
            SetFocus(ok);
            return 0;
        }
        case WM_COMMAND:
            if(LOWORD(wp)==IDOK || LOWORD(wp)==IDCANCEL) { DestroyWindow(hwnd); return 0; }
            if(LOWORD(wp)==1001) { ShellExecuteW(NULL,L"open",L"https://pd.qq.com/g/656378514005520142",NULL,NULL,SW_SHOWNORMAL); return 0; }
            break;
        case WM_NOTIFY: {
            LPNMHDR nm=(LPNMHDR)lp;
            if(nm->idFrom==1001 && (nm->code==NM_CLICK || nm->code==NM_RETURN)) {
                PNMLINK pl=(PNMLINK)lp;
                ShellExecuteW(NULL,L"open",pl->item.szUrl,NULL,NULL,SW_SHOWNORMAL);
                return 0;
            }
            break;
        }
        case WM_CLOSE: DestroyWindow(hwnd); return 0;
        case WM_DESTROY: PostQuitMessage(1); return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
static bool apply_live_server_from_ui(HWND hwnd) {
    // 仅把服务器地址/端口从文本框实时同步到 s_cfg（不落盘），供立即同步使用
    WCHAR w[512]; char tmp[512];
    GetWindowTextW(GetDlgItem(hwnd?hwnd:s_hMain, IDC_EDIT_SERVER), w, 512);
    w_to_utf8(w, tmp, 512);
    char* p=tmp; while(*p==' '||*p=='\t') p++;
    char* e=p+strlen(p); while(e>p && (e[-1]==' '||e[-1]=='\t'||e[-1]=='\r'||e[-1]=='\n')) e--; *e='\0';
    if (!p[0]) { show_err(L"服务器地址不能为空。", L"错误"); return false; }
    /* s_cfg 就是 main.c 的 g_cfg，worker 线程每秒都在读它。写入必须在状态锁内
       完成，否则 worker 可能读到写了一半的 server 串。字符串解析放在锁外，
       锁内只有一次内存写入。 */
    util_state_lock();
    strncpy(s_cfg->server, p, sizeof(s_cfg->server)-1); s_cfg->server[sizeof(s_cfg->server)-1]='\0';
    util_state_unlock();
    GetWindowTextW(GetDlgItem(hwnd?hwnd:s_hMain, IDC_EDIT_PORT), w, 64);
    int port = w_to_int(w, s_cfg->port);
    if (port<=0||port>65535) { show_err(L"端口范围 1-65535。", L"错误"); return false; }
    util_state_lock();
    s_cfg->port = port;
    util_state_unlock();
    return true;
}

static void do_sync_now_gui(HWND hwnd) {
    HWND h = hwnd ? hwnd : s_hMain;
    if (!apply_live_server_from_ui(h)) return;
    WCHAR wserver[128]=L""; utf8_to_w(s_cfg->server, wserver, 128);
    WCHAR hint[256]; _snwprintf(hint,256,L"正在同步 %s:%d ...", wserver, s_cfg->port);
    SetWindowTextW(GetDlgItem(s_hMain, IDC_LABEL_STATUS), hint);

    // 管理员身份运行（UAC 提权后）可直接同步，不应再弹 runas；
    // 仅当非提权且确实缺 SeSystemtimePrivilege 时才走 runas 提权。
    if (timeset_is_elevated() || timeset_enable_priv()) {
        task_request_sync();
        return;
    }
    // 无权限：用 runas 提权跑 --once。需让子进程用到文本框里的实时地址，
    // 因此先把当前 s_cfg（含实时 server/port）写入临时配置文件。
    // 同步结果由子进程写进 s_onceResult，父进程轮询取回——/SUBSYSTEM:WINDOWS
    // 的子进程没有控制台，printf 的结果无处可看。
    WCHAR wtmp[MAX_PATH]=L"";
    GetTempPathW(MAX_PATH, wtmp);
    WCHAR wtmpFile[MAX_PATH]=L"";
    GetTempFileNameW(wtmp, L"lts", 0, wtmpFile);
    WCHAR wresFile[MAX_PATH]=L"";
    GetTempFileNameW(wtmp, L"ltsres", 0, wresFile);
    /* GetTempFileName 失败时目标缓冲不写入内容（保持 L""）。TEMP 路径超长
       或权限不足时会走到这里，那时后续 --config/--result 参数都是空的，
       提权子进程会静默跑一次空配置的同步。先显式拦掉并说明原因。 */
    if (!wtmpFile[0] || !wresFile[0]) {
        MessageBoxW(s_hMain,
                   L"无法在临时目录下创建工作文件。\n请检查 %TEMP% 路径长度与权限，或把程序移到更短的路径后重试。",
                   L"提示", MB_OK | MB_ICONWARNING);
        return;
    }
    /* GetTempFileName 会先建出一个空文件；子进程是原子改名落地的，
       留着这个空壳会让父进程立刻误判"结果已就绪"并读到空内容。 */
    DeleteFileW(wresFile);

    /* wide-char write, no ACP/UTF-8 loss; child deletes it via --temp-config */
    bool tmpOk = config_save_w(s_cfg, wtmpFile);
    if (!tmpOk) {
        /* GetTempFileName 已经真的建出了这个 0 字节文件，而它的自我清理
           （--temp-config）在子进程里做；子进程不会启动时没人来删。
           过去这里直接落到"用原配置路径"分支，wtmpFile 永远留在 %TEMP%。 */
        DeleteFileW(wtmpFile);
        wtmpFile[0] = L'\0';
    }
    WCHAR exe[MAX_PATH]=L"";
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    WCHAR params[1400]=L"";
    bool paramsOk = true;
    if (tmpOk) {
        /* _snwprintf 截断时返回 -1，会得到一个不完整的 --config 路径，
           提权子进程于是加载不到配置。宁可显式失败也不要静默用错配置。 */
        if (_snwprintf(params, 1400, L"--once --temp-config --config \"%s\" --result \"%s\"",
                       wtmpFile, wresFile) < 0) paramsOk = false;
    } else {
        WCHAR wcfg[MAX_PATH]=L""; utf8_to_w(s_cfgPath, wcfg, MAX_PATH);
        if (wcfg[0]) { if (_snwprintf(params, 1400, L"--once --config \"%s\" --result \"%s\"", wcfg, wresFile) < 0) paramsOk = false; }
        else if (_snwprintf(params, 1400, L"--once --result \"%s\"", wresFile) < 0) paramsOk = false;
    }
    params[1399]=L'\0';
    if (!paramsOk) {
        /* 子进程不会启动，--temp-config 的自我清理也就不会发生，
           此处自行删除临时配置，避免在 %TEMP% 留下垃圾。 */
        if (tmpOk) DeleteFileW(wtmpFile);
        DeleteFileW(wresFile);
        MessageBoxW(s_hMain, L"配置路径过长，无法发起提权同步。\n请把程序移到更短的路径后重试。", L"提示", MB_OK | MB_ICONWARNING);
        return;
    }
    HINSTANCE r = ShellExecuteW(NULL, L"runas", exe, params, NULL, SW_HIDE);
    if ((INT_PTR)r <= 32) {
        if ((INT_PTR)r == 42) {   // SE_ERR_CANCELLED：用户拒了 UAC，什么都不会发生
            DeleteFileW(wtmpFile);
            DeleteFileW(wresFile);
            return;
        }
        DeleteFileW(wtmpFile);
        DeleteFileW(wresFile);
        MessageBoxW(s_hMain, L"需要管理员权限才能修改系统时间。\n请右键以管理员身份运行，或安装为系统服务。", L"提示", MB_OK | MB_ICONINFORMATION);
    } else {
        s_onceResult[0] = L'\0';
        wcscpy(s_onceResult, wresFile);
        s_onceTries = 0;
        SetTimer(hwnd, TIMER_ONCE_RESULT, 300, NULL);
        SetWindowTextW(GetDlgItem(s_hMain, IDC_LABEL_STATUS), L"已发起提权同步，等待结果...");
    }
}

/* 轮询提权子进程写回的结果文件。就绪后把 offset/rtt/成功标志灌进共享的
   task_state，界面上"偏移/RTT/上次同步/状态"随之刷新。
   注意：此处不再弹任何对话框——结果只落在界面状态栏上。 */
static void poll_once_result(HWND hwnd) {
    if (!s_onceResult[0]) return;
    if (++s_onceTries > ONCE_RESULT_MAX_TRIES) {
        KillTimer(hwnd, TIMER_ONCE_RESULT);
        DeleteFileW(s_onceResult);
        s_onceResult[0] = L'\0';
        SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_STATUS), L"提权同步超时：未收到子进程结果。");
        return;
    }

    HANDLE hf = CreateFileW(s_onceResult, GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, 0, NULL);
    if (hf == INVALID_HANDLE_VALUE) return;   // 还没写好
    CloseHandle(hf);

    // 子进程以原子改名落地，看到的一定是完整文件
    char buf[1024] = "";
    wchar_to_utf8_file(s_onceResult, buf, sizeof(buf));
    KillTimer(hwnd, TIMER_ONCE_RESULT);
    DeleteFileW(s_onceResult);
    s_onceResult[0] = L'\0';

    long long off = 0, rtt = 0;
    int ok = 0;
    char err[256] = "";
    char key[32] = "", val[512] = "";
    char* line = buf;
    while (line && *line) {
        char* eol = strpbrk(line, "\r\n");
        if (eol) *eol = '\0';
        char* eq = strchr(line, '=');
        if (eq) {
            size_t kl = (size_t)(eq - line);
            if (kl < sizeof(key)) {
                memcpy(key, line, kl); key[kl] = '\0';
                strncpy(val, eq + 1, sizeof(val) - 1); val[sizeof(val) - 1] = '\0';
                if      (strcmp(key, "ok")     == 0) ok  = atoi(val);
                else if (strcmp(key, "offset") == 0) off = _strtoi64(val, NULL, 10);
                else if (strcmp(key, "rtt")    == 0) rtt = _strtoi64(val, NULL, 10);
                else if (strcmp(key, "error")  == 0) { strncpy(err, val, sizeof(err)-1); err[sizeof(err)-1]='\0'; }
            }
        }
        line = eol ? eol + 1 : NULL;
    }
    if (strcmp(err, "-") == 0) err[0] = '\0';

    // 灌进共享状态：与 task_sync_once 用同一组原子写，worker 线程并发同步时也不会写坏 64 位量
    InterlockedExchange64(&s_state->last_offset_ms, off);
    InterlockedExchange64(&s_state->last_rtt_ms,    rtt);
    InterlockedExchange64(&s_state->last_sync_sec,  (LONGLONG)time(NULL));
    // 成功才计入 synced_count。过去这里无条件自增，提权同步失败也会被
    // 算成一次成功，界面上"成功次数"与"上次同步: 失败"自相矛盾。
    if (ok) InterlockedIncrement(&s_state->synced_count);
    else    InterlockedIncrement(&s_state->failed_count);
    /* last_error 与 task_sync_once 共用同一把状态锁：
       过去两侧各写各的，UI 可能读到新旧混合的串，把 UTF-8 多字节序列
       从中间切断，状态栏偶发空白。 */
    util_state_lock();
    strncpy(s_state->last_error, err, sizeof(s_state->last_error) - 1);
    s_state->last_error[sizeof(s_state->last_error) - 1] = '\0';
    util_state_unlock();
    s_state->last_success = ok ? TRUE : FALSE;
    refresh_status(hwnd);
}

// ---- 托盘 ----
/* UIPI 放行：开机自启任务以 /RL HIGHEST 运行时进程是高完整性，
   Explorer（中完整性）发来的托盘回调与 TaskbarCreated 广播会被 UIPI 静默丢弃，
   现象就是"图标在、点击无反应"。ChangeWindowMessageFilter(Ex) 把这几条
   消息加入允许列表。动态取函数地址：在比 Win7 更老的系统上安静跳过。 */
static void tray_allow_message(HWND hwnd, UINT msg) {
    if (!msg) return;
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (!hUser) return;
    typedef BOOL (WINAPI *PFN_CWMFEx)(HWND, UINT, DWORD, void*);
    PFN_CWMFEx pEx = (PFN_CWMFEx)GetProcAddress(hUser, "ChangeWindowMessageFilterEx");
    if (pEx && hwnd) {
        /* MSGFLT_ALLOW = 1 */
        if (pEx(hwnd, msg, 1, NULL)) return;
    }
    typedef BOOL (WINAPI *PFN_CWMF)(UINT, DWORD);
    PFN_CWMF p = (PFN_CWMF)GetProcAddress(hUser, "ChangeWindowMessageFilter");
    if (p) p(msg, 1 /* MSGFLT_ADD */);
}

static HICON tray_icon(void) {
    /* 图标句柄缓存后复用：重试循环里每次 LoadIcon 会泄漏 GDI 句柄 */
    if (!s_hTrayIcon) {
        s_hTrayIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP));
        if (!s_hTrayIcon) s_hTrayIcon = LoadIconW(NULL, IDI_APPLICATION);
    }
    return s_hTrayIcon;
}

/* 返回 TRUE 表示图标已确认加上。Explorer 尚未就绪 / 任务栏正忙时
   NIM_ADD 会返回 FALSE，调用方（WM_CREATE / 重试定时器 / TaskbarCreated）
   负责稍后重试，不在此阻塞等待。 */
static BOOL tray_add(HWND hwnd) {
    NOTIFYICONDATAW nid; memset(&nid,0,sizeof(nid));
    /* Windows 7 只认识 NOTIFYICONDATA_V3_SIZE（x64 968 / x86 952 字节）；
       直接传 sizeof(nid)（含 guidItem/hBalloonIcon 等 Vista 之后新增字段，
       x64 976 / x86 956）在旧系统上可能导致 Shell_NotifyIcon 失败、托盘图标不出现。
       这里按目标版本传对应大小。 */
    nid.cbSize = NOTIFYICONDATAW_V3_SIZE;
    nid.hWnd = hwnd;
    nid.uID = ID_TRAY;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon = tray_icon();
    wcscpy(nid.szTip, L"LAN Time Sync");
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        if (!s_trayAdded) LOG_INFO("tray icon added");
        s_trayAdded = TRUE;
        return TRUE;
    }
    /* 极少数环境只接受 V2/V1：逐级回退重试 */
    nid.cbSize = NOTIFYICONDATAW_V2_SIZE;
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        if (!s_trayAdded) LOG_INFO("tray icon added (V2 fallback)");
        s_trayAdded = TRUE;
        return TRUE;
    }
    nid.cbSize = NOTIFYICONDATAW_V1_SIZE;
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        if (!s_trayAdded) LOG_INFO("tray icon added (V1 fallback)");
        s_trayAdded = TRUE;
        return TRUE;
    }
    /* 仍失败：最常见的是开机时任务栏还没建好。记一条 warn 供现场排查，
       置 s_trayAdded=FALSE 让重试定时器继续。GetLastError 在
       Shell_NotifyIcon 失败时通常无意义，不记录。 */
    LOG_WARN("tray NIM_ADD failed (explorer not ready?), will retry");
    s_trayAdded = FALSE;
    return FALSE;
}
static void tray_remove(HWND hwnd) {
    NOTIFYICONDATAW nid; memset(&nid,0,sizeof(nid));
    nid.cbSize=NOTIFYICONDATAW_V3_SIZE; nid.hWnd=hwnd; nid.uID=ID_TRAY;
    if (!Shell_NotifyIconW(NIM_DELETE,&nid)) {
        nid.cbSize=NOTIFYICONDATAW_V2_SIZE;
        Shell_NotifyIconW(NIM_DELETE,&nid);
    }
    s_trayAdded = FALSE;
}
static void tray_show_menu(HWND hwnd) {
    HMENU m = CreatePopupMenu();
    WCHAR wserver[128]=L""; if (s_cfg && s_cfg->server[0]) utf8_to_w(s_cfg->server, wserver, 128);
    WCHAR buf[256]=L"";
    if (wserver[0]) _snwprintf(buf,256,L"同步服务器: %s", wserver); else wcscpy(buf,L"LAN Time Sync");
    buf[255]=L'\0';
    AppendMenuW(m, MF_STRING|MF_GRAYED, 0, buf);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 3001, L"显示主窗口");
    AppendMenuW(m, MF_STRING, 3002, L"立即同步");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 3003, L"查看日志");
    AppendMenuW(m, MF_STRING, 3005, L"编辑配置");
    AppendMenuW(m, MF_STRING, 3008, L"机房设置");
    AppendMenuW(m, MF_STRING, 3006, L"关于");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 3007, L"退出");
    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    int id = (int)TrackPopupMenu(m, TPM_RETURNCMD|TPM_NONOTIFY|TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
    switch(id){
        case 3001: {
            static DWORD lastMenuBring = 0;
            DWORD now = GetTickCount();
            if (now - lastMenuBring < 600) break;
            lastMenuBring = now;
            if (auth_is_set() && !auth_prompt_verify(hwnd)) break;
            window_bring_to_front(hwnd); break;
        }
        case 3002: do_sync_now_gui(hwnd); break;
        case 3003: do_view_log_gui(); break;
        case 3005: {
            if (auth_is_set() && !auth_prompt_verify(hwnd)) break;
            window_bring_to_front(hwnd); break;
        }
        case 3008: {
            if (auth_is_set() && !auth_prompt_verify(hwnd)) break;
            lms_studentcfg_open(hwnd, s_cfg, s_cfgPath);
            break;
        }
        case 3006: do_about_gui(); break;
        case 3007:
            PostMessageW(hwnd, WM_COMMAND, IDC_BTN_EXIT, 0);
            break;
        default: break;
    }
}

// ---- 网络防护：界面逻辑 ----
/* 子开关只有总开关打开时才有意义：置灰比"勾了但不生效"清楚得多 */
static void netlock_sync_enable_state(HWND hwnd) {
    BOOL on = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK) == BST_CHECKED;
    EnableWindow(GetDlgItem(hwnd, IDC_CHECK_NETLOCK_UI),   on);
    EnableWindow(GetDlgItem(hwnd, IDC_CHECK_NETLOCK_HIDE), on);
    EnableWindow(GetDlgItem(hwnd, IDC_CHECK_NETLOCK_REEN), on);
    EnableWindow(GetDlgItem(hwnd, IDC_CHECK_NETLOCK_REST), on);
    EnableWindow(GetDlgItem(hwnd, IDC_BTN_NETLOCK_APPLY),  on);
    EnableWindow(GetDlgItem(hwnd, IDC_BTN_NETLOCK_REMOVE), on);
}

/* 只用一次快照去填三行文本。netguard_status 会实时读注册表，
   所以提权子进程刚写完策略，这里 1 秒内就能看到"已锁住"。 */
static void refresh_netlock_status(HWND hwnd) {
    netguard_status_t st;
    netguard_status(&st);

    const WCHAR* pol;
    if (st.policy) {
        /* 光有 HKLM 那份不够：ADMX 里这组策略是 class="User"，面板读的是用户级那份。
           分开显示，免得"写着已锁住、面板照旧能禁用"这种状态没人能看出差在哪。 */
        if (st.owned) {
            if (st.hklm && st.hkuser)       pol = L"策略：已锁住（机器 + 当前用户，本程序写入）";
            else if (st.hkuser)             pol = L"策略：仅当前用户生效（机器级被拒，需管理员）";
            else                            pol = L"策略：仅机器级在位（用户级未写入，面板不会变灰）";
        } else {
            pol = L"策略：已存在（不是本程序写的，未做改动）";
        }
    } else {
        pol = L"策略：未生效";
    }
    SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NETLOCK_STATUS), pol);

    WCHAR buf[512];
    /* 守护没跑时（总开关关着、或服务还没装）状态缓存里没有网卡统计，
       这里补一次只读探测——否则这一行永远是"0 张"，看着像探测坏了。 */
    int adapters = st.adapters, disabled = st.disabled;
    if (!st.running) netguard_probe(&adapters, &disabled);
    _snwprintf(buf, 512, L"网卡：%d 张，其中 %d 张被禁用 ｜ 已恢复禁用 %d 次 ｜ 已还原配置 %d 次 ｜ 本机守护：%s",
               adapters, disabled, st.recoveries, st.drifts,
               st.running ? L"运行中" : L"未运行");
    buf[511] = L'\0';
    SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NETLOCK_STAT), buf);

    WCHAR wlast[256] = L"";
    if (st.last[0]) utf8_to_w(st.last, wlast, 256);
    _snwprintf(buf, 512, L"最近事件：%s", wlast[0] ? wlast : L"（无）");
    buf[511] = L'\0';
    SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NETLOCK_LAST), buf);
}

/* 把这一页的五个复选框写回配置并落盘。
   守护线程每 15 秒回读配置文件，服务进程用的又是它自己那份内存配置，
   所以只改内存不落盘等于"只在当前进程里看起来生效"。 */
static bool netlock_store(HWND hwnd) {
    config_t nc;
    util_state_lock();
    nc = *s_cfg;
    util_state_unlock();
    nc.netlock_enabled       = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK)      == BST_CHECKED;
    nc.netlock_block_ui      = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK_UI)   == BST_CHECKED;
    nc.netlock_hide_settings = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK_HIDE) == BST_CHECKED;
    nc.netlock_reenable      = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK_REEN) == BST_CHECKED;
    nc.netlock_restore_cfg   = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK_REST) == BST_CHECKED;
    util_state_lock();
    *s_cfg = nc;
    util_state_unlock();
    if (!config_save(s_cfg, s_cfgPath)) {
        LOG_WARN("netlock: config_save failed");
        return false;
    }
    cguard_note_saved(s_cfgPath);
    return true;
}

/* 写策略要管理员权限：以 runas 再起一个自己（--netlock-apply / --netlock-remove）。
   不等待子进程：状态由 1 秒定时器回读，界面不会被 UAC 卡住。 */
static void netlock_launch(HWND hwnd, const WCHAR* mode) {
    WCHAR exe[MAX_PATH] = L"";
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return;
    WCHAR wcfg[MAX_PATH] = L"";
    utf8_to_w(s_cfgPath, wcfg, MAX_PATH);

    WCHAR params[MAX_PATH * 2 + 64];
    _snwprintf(params, MAX_PATH * 2 + 64, L"%s --config \"%s\"", mode, wcfg);
    params[MAX_PATH * 2 + 63] = L'\0';

    SHELLEXECUTEINFOW ei;
    ZeroMemory(&ei, sizeof ei);
    ei.cbSize       = sizeof ei;
    ei.fMask        = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    ei.lpVerb       = L"runas";
    ei.lpFile       = exe;
    ei.lpParameters = params;
    ei.nShow        = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&ei)) {
        DWORD e = GetLastError();
        if (e == ERROR_CANCELLED) {
            /* 用户点了"否"：不是错误，但策略确实没写，界面要能看出来 */
            LOG_INFO("netlock: elevation cancelled by user (%ls)", mode);
            SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NETLOCK_LAST),
                           L"最近事件：提权被取消，策略未改动");
        } else {
            LOG_WARN("netlock: ShellExecuteEx(runas) failed err=%lu", e);
            SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NETLOCK_LAST),
                           L"最近事件：提权失败，策略未改动");
        }
        return;
    }
    if (ei.hProcess) CloseHandle(ei.hProcess);
    LOG_INFO("netlock: launched %ls", mode);
}

// ---- 配置读写到界面 ----
static void ui_load_from_cfg(HWND hwnd) {
    WCHAR w[512];
    utf8_to_w(s_cfg->server, w, 512); SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_SERVER), w);
    _snwprintf(w, 64, L"%d", s_cfg->port); SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_PORT), w);
    _snwprintf(w, 64, L"%d", s_cfg->interval_minutes); SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_INTERVAL), w);
    _snwprintf(w, 64, L"%d", s_cfg->retry_seconds); SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_RETRY), w);
    _snwprintf(w, 64, L"%d", s_cfg->timeout_ms); SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_TIMEOUT), w);
    _snwprintf(w, 64, L"%d", s_cfg->max_offset_ms); SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_MAXOFF), w);
    _snwprintf(w, 64, L"%d", s_cfg->min_offset_ms); SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_MINOFF), w);
    CheckDlgButton(hwnd, IDC_CHECK_FORCE, s_cfg->force_flag ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHECK_ALLOWLARGE, s_cfg->allow_large_offset ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHECK_SYNCONSTART, s_cfg->sync_on_start ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHECK_LOGENABLED, s_cfg->log_enabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHECK_WATERMARK, s_cfg->watermark_enabled ? BST_CHECKED : BST_UNCHECKED);

    /* 水印细节 */
    utf8_to_w(s_cfg->watermark_text, w, 512);
    SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_WM_TEXT), w);
    _snwprintf(w, 64, L"%d", s_cfg->watermark_size);
    SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_WM_SIZE), w);
    _snwprintf(w, 64, L"%d", s_cfg->watermark_opacity);
    SetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_WM_OPACITY), w);
    CheckDlgButton(hwnd, IDC_CHECK_WM_ONTOP, s_cfg->watermark_on_top ? BST_CHECKED : BST_UNCHECKED);

    /* 网络防护 */
    CheckDlgButton(hwnd, IDC_CHECK_NETLOCK,      s_cfg->netlock_enabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHECK_NETLOCK_UI,   s_cfg->netlock_block_ui ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHECK_NETLOCK_HIDE, s_cfg->netlock_hide_settings ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHECK_NETLOCK_REEN, s_cfg->netlock_reenable ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHECK_NETLOCK_REST, s_cfg->netlock_restore_cfg ? BST_CHECKED : BST_UNCHECKED);
    netlock_sync_enable_state(hwnd);
}

static bool ui_save_to_cfg(HWND hwnd) {
    WCHAR w[512]; char tmp[512];
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_SERVER), w, 512); w_to_utf8(w, tmp, 512);
    // 去掉首尾空格
    char* p=tmp; while(*p==' '||*p=='\t') p++; char* e=p+strlen(p); while(e>p && (e[-1]==' '||e[-1]=='\t')) e--; *e='\0';
    if (!p[0]) { show_err(L"服务器地址不能为空。", L"错误"); return false; }

    /* 从控件解析出的值先全部落到局部变量，再一次性在状态锁内拷进 s_cfg。
       过去是逐字段直接写 s_cfg，而 worker 线程正在同一份结构体上读——
       其中"重载配置"还是整结构体赋值，可能让某次同步读到"新 server + 旧
       timeout"这类混合配置。锁内只有内存写入，没有控件/文件 IO。 */
    config_t nc;
    util_state_lock();
    nc = *s_cfg;          /* 以当前配置为基准，只改界面上出现的那些字段 */
    util_state_unlock();
    strncpy(nc.server, p, sizeof(nc.server)-1); nc.server[sizeof(nc.server)-1]='\0';
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_PORT), w, 64); nc.port = w_to_int(w, s_cfg->port);
    if (nc.port<=0||nc.port>65535) { show_err(L"端口范围 1-65535。", L"错误"); return false; }
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_INTERVAL), w, 64); nc.interval_minutes = w_to_int(w, s_cfg->interval_minutes);
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_RETRY), w, 64); nc.retry_seconds = w_to_int(w, s_cfg->retry_seconds);
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_TIMEOUT), w, 64); nc.timeout_ms = w_to_int(w, s_cfg->timeout_ms);
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_MAXOFF), w, 64); nc.max_offset_ms = w_to_int(w, s_cfg->max_offset_ms);
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_MINOFF), w, 64); nc.min_offset_ms = w_to_int(w, s_cfg->min_offset_ms);
    nc.force_flag = IsDlgButtonChecked(hwnd, IDC_CHECK_FORCE)==BST_CHECKED;
    /* force_enabled 是"是否写时钟"的总开关（config 中的 force_enabled），
       force_flag 是"激进/保守"模式选择。界面上的"强制模式"复选框对应 force_flag，
       不能把总开关一并赋值：否则用户在界面上取消勾选"强制模式"会静默关闭总开关，
       此后程序只测量不校时（日志里仍显示正常），排查起来非常隐蔽。 */
    nc.allow_large_offset = IsDlgButtonChecked(hwnd, IDC_CHECK_ALLOWLARGE)==BST_CHECKED;
    nc.sync_on_start = IsDlgButtonChecked(hwnd, IDC_CHECK_SYNCONSTART)==BST_CHECKED;
    nc.log_enabled = IsDlgButtonChecked(hwnd, IDC_CHECK_LOGENABLED)==BST_CHECKED;

    /* 水印细节：文字/字高/不透明度/层级 */
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_WM_TEXT), w, 512);
    w_to_utf8(w, nc.watermark_text, (int)sizeof(nc.watermark_text));
    nc.watermark_enabled = IsDlgButtonChecked(hwnd, IDC_CHECK_WATERMARK)==BST_CHECKED;
    nc.watermark_on_top  = IsDlgButtonChecked(hwnd, IDC_CHECK_WM_ONTOP)==BST_CHECKED;
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_WM_SIZE), w, 64);
    {
        int v = w_to_int(w, nc.watermark_size);
        /* 字号/不透明度都直接进窗口绘制，越界值会画出天量字或全透明，
           在界面这一层就夹住，别指望下游每处都校验 */
        if (v < 0)   v = 0;
        if (v > 400) v = 400;
        nc.watermark_size = v;
    }
    GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_WM_OPACITY), w, 64);
    {
        int v = w_to_int(w, nc.watermark_opacity);
        if (v < 0)   v = 0;
        if (v > 255) v = 255;
        nc.watermark_opacity = v;
    }

    /* 网络防护 */
    nc.netlock_enabled       = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK)==BST_CHECKED;
    nc.netlock_block_ui      = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK_UI)==BST_CHECKED;
    nc.netlock_hide_settings = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK_HIDE)==BST_CHECKED;
    nc.netlock_reenable      = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK_REEN)==BST_CHECKED;
    nc.netlock_restore_cfg   = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK_REST)==BST_CHECKED;
    // 日志路径与配置文件固定使用默认路径，不再由界面输入
    {
        config_t def; config_init_defaults(&def);
        strncpy(nc.log_file, def.log_file, sizeof(nc.log_file)-1);
        nc.log_file[sizeof(nc.log_file)-1]='\0';
    }
    /* 一次性替换整份配置：worker 要么看到旧配置、要么看到新配置，
       不会看到两者混合。 */
    util_state_lock();
    *s_cfg = nc;
    util_state_unlock();
    // 保存到文件
    if (!config_save(s_cfg, s_cfgPath)) {
        WCHAR wpath[MAX_PATH * 2];
        utf8_to_w(s_cfgPath, wpath, MAX_PATH * 2);
        WCHAR msg[600]; _snwprintf(msg,600,L"保存配置失败：\n%ls\n\n若路径在 ProgramData，请以管理员身份运行。", wpath);
        show_err(msg, L"保存失败");
        return false;
    }
    // 若启用日志则重建日志句柄
    util_log_init(s_cfg->log_enabled ? s_cfg->log_file : NULL, s_cfg->log_level);
    /* 告诉配置守卫"这是用户主动保存的"：取消宽限观察并把当前文件设为基线。
       否则老师刚改的配置可能在 3 分钟后被守卫当成"外部篡改"回滚掉。 */
    cguard_note_saved(s_cfgPath);
    LOG_INFO("config saved via GUI to %s", s_cfgPath);
    /* 水印文字/字号/透明度/层级都在水印页上，保存后立刻重画，
       不用重启程序去猜有没有生效。 */
    watermark_apply(GetModuleHandleW(NULL), s_cfg);
    /* 网络防护的开关也在这里落盘：勾上之后本进程内的守护线程立即接管，
       已经被禁用的网卡在 1 秒内被拉回来（服务在跑时由服务那份守护负责）。 */
    if (s_cfg->netlock_enabled) netguard_start(s_cfg, s_cfgPath);
    refresh_netlock_status(hwnd);
    return true;
}

static void set_svc_busy(HWND hwnd, BOOL busy) {
    InterlockedExchange(&s_svcBusy, busy ? 1 : 0);
    EnableWindow(GetDlgItem(hwnd, IDC_BTN_SVC_INSTALL),   !busy);
    EnableWindow(GetDlgItem(hwnd, IDC_BTN_SVC_UNINSTALL), !busy);
    EnableWindow(GetDlgItem(hwnd, IDC_BTN_SVC_START),     !busy);
    EnableWindow(GetDlgItem(hwnd, IDC_BTN_SVC_STOP),      !busy);
}

/* startup_is_enabled() may shell out to schtasks (seconds) when the task
   files are not readable; never call it on the 1s UI timer directly.
   Cache 30s, invalidate after toggle / service ops. */
static BOOL s_autoValid = FALSE;
static BOOL s_autoOn = FALSE;
static DWORD s_autoTick = 0;
static BOOL autostart_cached(void) {
    DWORD now = GetTickCount();
    if (s_autoValid && (now - s_autoTick) < 30000) return s_autoOn;
    s_autoOn = startup_is_enabled() ? TRUE : FALSE;
    s_autoTick = now;
    s_autoValid = TRUE;
    return s_autoOn;
}
static void autostart_invalidate(void) { s_autoValid = FALSE; }

/* 看门狗：服务已安装但停了、且不是本会话内用户亲手停的，就静默把它拉起来。
   覆盖"sc stop"这类干净停止——失败恢复动作只管异常退出，干净停止它不管。
   保守策略：只在能静默成功时动手。非提权下 StartService 报 ACCESS_DENIED
   是常态，此时只记一条 debug，不弹 UAC、不弹框打草惊蛇。
   尝试频率上限 60 秒一次，避免二进制缺失等永久失败时空转刷日志。
   s_userStoppedSvc 是会话级意图标记：用户亲手点的"停止/卸载"要尊重，
   否则老师自己停了服务，看门狗 30 秒后又给拉起来，会以为见鬼了。 */
static BOOL  s_userStoppedSvc = FALSE;
static DWORD s_watchdogTick   = 0;

/* 看门狗真正动手的部分跑在独立线程里：StartService 在服务卡住时会阻塞
   到 SCM 超时（默认约 30 秒），放 UI 线程上等于界面假死。
   和 svc_worker_thread 不复用：那个完成后会 PostMessage 进 on_svc_done，
   而看门狗必须全程静默（失败不弹框、不碰 s_svcBusy，避免和用户操作互相干扰）。
   线程与节流的关系：节流标记在起线程前就打上，SCM 超时 30 秒 < 节流 60 秒，
   所以同一时间最多只有一个看门狗线程在跑。 */
static DWORD WINAPI watchdog_thread(LPVOID param) {
    (void)param;
    if (service_start_svc()) {
        LOG_INFO("watchdog: service was stopped unexpectedly, restarted");
    } else {
        DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED)
            LOG_DEBUG("watchdog: not elevated, skip silent restart");
        else
            LOG_WARN("watchdog: restart service failed err=%lu", e);
    }
    return 0;
}

static void watchdog_maybe_start_service(void) {
    if (s_userStoppedSvc) return;
    DWORD now = GetTickCount();
    if (now - s_watchdogTick < 60000) return;   /* 无符号减法，回绕安全 */
    s_watchdogTick = now;
    HANDLE th = CreateThread(NULL, 0, watchdog_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
    else LOG_DEBUG("watchdog: CreateThread failed err=%lu", GetLastError());
}

static void refresh_service_status(HWND hwnd) {
    if (InterlockedCompareExchange(&s_svcBusy, 0, 0)) return; // 操作进行中不刷
    svc_state_t st = service_query_state();
    /* 看门狗挂在这里：状态已经查出来了，不增加额外 SCM 开销。
       操作进行中（s_svcBusy）时上面已直接返回，不会和用户点的启停打架。 */
    if (st == SVC_STOPPED) watchdog_maybe_start_service();

    WCHAR w[128];
    WCHAR hint[256] = L"";
    if (st == SVC_NOT_INSTALLED) {
        wcscpy(w, L"服务状态：未安装");
        wcscpy(hint, L"需管理员权限安装。安装后服务将以 SYSTEM 权限自动校时。");
    } else if (st == SVC_RUNNING) {
        wcscpy(w, L"服务状态：运行中");
        wcscpy(hint, L"GUI 与服务同时运行会重复校时，建议退出 GUI。");
    } else if (st == SVC_STOPPED) {
        wcscpy(w, L"服务状态：已安装（已停止）");
        wcscpy(hint, L"可点击“启动服务”恢复自动校时。");
    } else if (st == SVC_START_PENDING) {
        wcscpy(w, L"服务状态：正在启动…");
    } else if (st == SVC_STOP_PENDING) {
        wcscpy(w, L"服务状态：正在停止…");
    } else {
        wcscpy(w, L"服务状态：未知");
        wcscpy(hint, L"无法查询服务控制管理器。");
    }
    SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_SVC_STATUS), w);
    if (hint[0]) SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_SVC_HINT), hint);
    else SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_SVC_HINT), L"");

    BOOL installed = (st != SVC_NOT_INSTALLED && st != SVC_UNKNOWN);
    BOOL running   = (st == SVC_RUNNING);
    BOOL stopped   = (st == SVC_STOPPED);

    /* 互斥的一对按钮：装/卸、启/停 只留一个。这里必须再叠一层"当前是不是
       服务页"的判断——refresh_service_status 由 1 秒定时器驱动，它一旦把
       SW_SHOW 打给页 1 的按钮，那些按钮就会跑到页 0 的状态组上面去，
       看起来像界面画错了。 */
    BOOL onSvcPage = (s_curPage == PAGE_SERVICE);
    ShowWindow(GetDlgItem(hwnd, IDC_BTN_SVC_INSTALL),   (onSvcPage && !installed) ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(hwnd, IDC_BTN_SVC_UNINSTALL), (onSvcPage && installed) ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(hwnd, IDC_BTN_SVC_START),     (onSvcPage && stopped)   ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(hwnd, IDC_BTN_SVC_STOP),      (onSvcPage && running)   ? SW_SHOW : SW_HIDE);

    // 开机自启动：服务已安装时置灰（服务自带自启动，无需 Run 键）
    HWND hAuto = GetDlgItem(hwnd, IDC_CHECK_AUTOSTART);
    if (hAuto) {
        EnableWindow(hAuto, !installed);
        if (installed) {
            // 置灰时给提示
            SetWindowTextW(hAuto, L"开机自启动（服务已接管）");
        } else {
            SetWindowTextW(hAuto, L"开机自启动");
            CheckDlgButton(hwnd, IDC_CHECK_AUTOSTART, autostart_cached() ? BST_CHECKED : BST_UNCHECKED);
        }
    }
}

// ---- 本机时钟服务 (W32Time NTP Server) ----
static void set_ntp_busy(HWND hwnd, BOOL busy) {
    InterlockedExchange(&s_ntpBusy, busy ? 1 : 0);
    EnableWindow(GetDlgItem(hwnd, IDC_BTN_NTP_ENABLE),  !busy);
    EnableWindow(GetDlgItem(hwnd, IDC_BTN_NTP_DISABLE), !busy);
    EnableWindow(GetDlgItem(hwnd, IDC_BTN_NTP_CHECK),   !busy);
}
static void refresh_ntp_status(HWND hwnd) {
    if (InterlockedCompareExchange(&s_ntpBusy, 0, 0)) return;
    ntp_state_t st = ntp_query_state();
    const char* nameA = ntp_state_name(st);
    WCHAR wName[64]; utf8_to_w(nameA, wName, 64);
    WCHAR w[128];
    _snwprintf(w, 128, L"本机时钟服务：%s", wName);
    SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NTP_STATUS), w);

    WCHAR hint[256] = L"";
    BOOL enabled = (st != NTP_DISABLED && st != NTP_UNKNOWN);
    if (st == NTP_DISABLED) wcscpy(hint, L"未开启，学生机无法从本机同步时间。");
    else if (st == NTP_ENABLED_RUNNING) wcscpy(hint, L"正常，本机正在通过 UDP 123 对外提供时间。");
    else if (st == NTP_ENABLED_STOPPED) wcscpy(hint, L"W32Time 服务未运行，点击“检测”重试或手动启动。");
    else if (st == NTP_ENABLED_FIREWALL_BLOCKED) wcscpy(hint, L"防火墙未放行 UDP 123，局域网可能无法访问。");
    else wcscpy(hint, L"");
    SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NTP_HINT), hint);

    BOOL onSvcPage2 = (s_curPage == PAGE_SERVICE);
    ShowWindow(GetDlgItem(hwnd, IDC_BTN_NTP_ENABLE),  (onSvcPage2 && !enabled) ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(hwnd, IDC_BTN_NTP_DISABLE), (onSvcPage2 && enabled)  ? SW_SHOW : SW_HIDE);
}
static DWORD WINAPI ntp_worker_thread(LPVOID param) {
    ntp_job_t* job = (ntp_job_t*)param;
    job->result = 0; job->err = 0; job->st = NTP_UNKNOWN;
    if (job->op == NTP_OP_ENABLE) {
        if (ntp_enable()) { job->result = 1; job->st = ntp_query_state(); }
        else job->err = GetLastError();
    } else if (job->op == NTP_OP_DISABLE) {
        if (ntp_disable()) { job->result = 1; job->st = ntp_query_state(); }
        else job->err = GetLastError();
    } else if (job->op == NTP_OP_CHECK) {
        job->st = ntp_query_state();
        job->result = 1;
    }
    PostMessageW(job->hwnd, WM_NTP_DONE, (WPARAM)job->op, (LPARAM)job);
    return 0;
}
static void ntp_launch(HWND hwnd, ntp_op_t op) {
    if (InterlockedCompareExchange(&s_ntpBusy, 1, 0) != 0) return;
    if (op == NTP_OP_CHECK) {
        ntp_job_t* job = (ntp_job_t*)calloc(1, sizeof(ntp_job_t));
        if (!job) { InterlockedExchange(&s_ntpBusy, 0); return; }
        job->hwnd = hwnd; job->op = op;
        set_ntp_busy(hwnd, TRUE);
        SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NTP_STATUS), L"本机时钟服务：检测中…");
        HANDLE th = CreateThread(NULL, 0, ntp_worker_thread, job, 0, NULL);
        if (!th) { free(job); set_ntp_busy(hwnd, FALSE); refresh_ntp_status(hwnd); }
        else CloseHandle(th);
        return;
    }
    // 开启/关闭：未提权时 ntp_enable/disable 内部会自行 runas 提权，无需在此分发
    ntp_job_t* job = (ntp_job_t*)calloc(1, sizeof(ntp_job_t));
    if (!job) { InterlockedExchange(&s_ntpBusy, 0); return; }
    job->hwnd = hwnd; job->op = op;
    set_ntp_busy(hwnd, TRUE);
    if (op == NTP_OP_ENABLE) SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NTP_STATUS), L"本机时钟服务：正在开启…");
    else SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NTP_STATUS), L"本机时钟服务：正在关闭…");
    HANDLE th = CreateThread(NULL, 0, ntp_worker_thread, job, 0, NULL);
    if (!th) { free(job); set_ntp_busy(hwnd, FALSE); refresh_ntp_status(hwnd); }
    else CloseHandle(th);
}
static void on_ntp_done(HWND hwnd, ntp_op_t op, ntp_job_t* job) {
    set_ntp_busy(hwnd, FALSE);
    DWORD err = job ? job->err : 0;
    BOOL ok = job ? (job->result != 0) : FALSE;
    ntp_state_t st = job ? job->st : NTP_UNKNOWN;
    if (job) free(job);
    if (op == NTP_OP_CHECK) {
        refresh_ntp_status(hwnd);
        return;
    }
    if (op == NTP_OP_ENABLE) {
        if (ok) show_info(L"本机时钟服务已开启。\n已放行防火墙 UDP 123，局域网内可通过本机 IP 同步时间。", L"成功");
        else {
            if (err == ERROR_SERVICE_DISABLED || err == 1058) show_err(L"开启失败：W32Time 服务被禁用。\n已尝试将其改为“自动”仍失败，请手动打开 services.msc 将 Windows Time 设为“自动”后重试。", L"错误");
            else if (err == ERROR_SERVICE_REQUEST_TIMEOUT || err == 1053) show_err(L"开启失败：W32Time 服务启动超时。\n请稍后点击“检测”重试，或手动在 services.msc 中启动 Windows Time。", L"错误");
            else if (err == ERROR_ACCESS_DENIED || err == 5) show_err(L"开启失败：需要管理员权限。\n请在 UAC 弹窗中点“是”，或右键以管理员身份运行。", L"错误");
            else if (err == 0) show_err(L"开启失败：未能完成配置。\n请确认已在 UAC 中允许提权，或右键以管理员身份运行后重试。", L"错误");
            else { WCHAR m[256]; _snwprintf(m,256,L"开启失败，错误码 %lu。\n请以管理员身份重试。", err); show_err(m, L"错误"); }
        }
    } else if (op == NTP_OP_DISABLE) {
        if (ok) show_info(L"本机时钟服务已关闭。", L"成功");
        else { WCHAR m[256]; _snwprintf(m,256,L"关闭失败，错误码 %lu。", err); show_err(m, L"错误"); }
    }
    (void)st;
    refresh_ntp_status(hwnd);
}

static DWORD WINAPI svc_worker_thread(LPVOID param) {
    svc_job_t* job = (svc_job_t*)param;
    job->result = 0; job->err = 0;
    switch (job->op) {
        case SVC_OP_INSTALL: {
            char exeA[MAX_PATH]=""; GetModuleFileNameA(NULL, exeA, sizeof(exeA));
            if (service_install(exeA, true)) {
                // 安装后尝试启动，失败不算安装失败
                service_start_svc();
                job->result = 1;
            } else {
                job->err = GetLastError();
            }
            break;
        }
        case SVC_OP_UNINSTALL: {
            svc_state_t st = service_query_state();
            if (st == SVC_RUNNING || st == SVC_START_PENDING) {
                service_stop_svc();
                for (int i=0;i<30;i++) { Sleep(200); if (service_query_state()==SVC_STOPPED) break; }
            }
            if (service_uninstall()) job->result = 1;
            else job->err = GetLastError();
            break;
        }
        case SVC_OP_START:
            if (service_start_svc()) job->result = 1;
            else job->err = GetLastError();
            break;
        case SVC_OP_STOP: {
            if (service_stop_svc()) {
                for (int i=0;i<15;i++) { Sleep(200); if (service_query_state()==SVC_STOPPED) break; }
                job->result = 1;
            } else job->err = GetLastError();
            break;
        }
    }
    PostMessageW(job->hwnd, WM_SVC_DONE, (WPARAM)job->op, (LPARAM)job);
    return 0;
}

static void svc_launch(HWND hwnd, svc_op_t op) {
    if (InterlockedCompareExchange(&s_svcBusy, 1, 0) != 0) return; // 已有操作进行中
    // 非提权下的安装/卸载/启停：直接用 runas 另起提权进程，不在本进程阻塞
    if (!service_is_elevated()) {
        InterlockedExchange(&s_svcBusy, 0);
        WCHAR exe[MAX_PATH]=L"";
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        const WCHAR* arg = L"";
        if (op == SVC_OP_INSTALL)   arg = L"--install-service";
        else if (op == SVC_OP_UNINSTALL) arg = L"--uninstall-service";
        else if (op == SVC_OP_START)     arg = L"--service-start";
        else if (op == SVC_OP_STOP)      arg = L"--service-stop";
        HINSTANCE r = ShellExecuteW(NULL, L"runas", exe, arg, NULL, SW_SHOWNORMAL);
        if ((INT_PTR)r <= 32 && (INT_PTR)r != 42) {
            show_err(L"需要管理员权限才能执行此操作。\n请右键以管理员身份运行本程序。", L"提示");
        } else if ((INT_PTR)r > 32) {
            // 提权子进程已启动，1.2s 后刷新状态
            // 注：这条路径拿不到操作结果，所以不碰 s_userStoppedSvc。
            // 没有关系：看门狗在非提权下本来就启不动服务（ACCESS_DENIED 静默跳过），
            // 不会和用户点的停止打架；提权 GUI 的操作全走工作线程，标记正常维护。
            SetTimer(hwnd, 99, 1200, NULL);
        }
        return;
    }
    // 已提权：后台线程执行，避免卡死界面
    svc_job_t* job = (svc_job_t*)calloc(1, sizeof(svc_job_t));
    if (!job) { InterlockedExchange(&s_svcBusy, 0); return; }
    job->hwnd = hwnd; job->op = op;
    set_svc_busy(hwnd, TRUE);
    // 临时把状态文案改为“正在…”
    if (op == SVC_OP_INSTALL)   SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_SVC_STATUS), L"服务状态：正在安装…");
    if (op == SVC_OP_UNINSTALL) SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_SVC_STATUS), L"服务状态：正在卸载…");
    if (op == SVC_OP_START)     SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_SVC_STATUS), L"服务状态：正在启动…");
    if (op == SVC_OP_STOP)      SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_SVC_STATUS), L"服务状态：正在停止…");
    HANDLE th = CreateThread(NULL, 0, svc_worker_thread, job, 0, NULL);
    if (!th) { free(job); set_svc_busy(hwnd, FALSE); refresh_service_status(hwnd); }
    else CloseHandle(th);
}

static void on_svc_done(HWND hwnd, svc_op_t op, svc_job_t* job) {
    set_svc_busy(hwnd, FALSE);
    DWORD err = job ? job->err : 0;
    BOOL ok = job ? (job->result != 0) : FALSE;
    if (job) free(job);

    if (op == SVC_OP_INSTALL) {
        if (ok) show_info(L"系统服务已安装并启动。\nGUI 可退出，服务将在后台以 SYSTEM 权限持续校时。", L"成功");
        else {
            if (err == ERROR_SERVICE_EXISTS || err == ERROR_ALREADY_EXISTS)
                show_info(L"服务已存在，已更新可执行路径。", L"提示");
            else if (err == ERROR_ACCESS_DENIED) show_err(L"安装失败：需要管理员权限。", L"错误");
            else { WCHAR m[256]; _snwprintf(m,256,L"安装失败，错误码 %lu。", err); show_err(m, L"错误"); }
        }
        if (ok) s_userStoppedSvc = FALSE;        /* 刚装上：看门狗恢复工作 */
    } else if (op == SVC_OP_UNINSTALL) {
        if (ok) show_info(L"系统服务已卸载。", L"成功");
        else {
            // 常见：服务仍被标记为删除（需重启或关闭服务管理器）
            if (err == ERROR_SERVICE_MARKED_FOR_DELETE)
                show_info(L"服务已标记为删除。\n请关闭“服务”管理器后刷新，或重启后生效。", L"提示");
            else { WCHAR m[256]; _snwprintf(m,256,L"卸载失败，错误码 %lu。\n若服务仍在运行，请先停止服务。", err); show_err(m, L"错误"); }
        }
    } else if (op == SVC_OP_START) {
        if (!ok) { WCHAR m[256]; _snwprintf(m,256,L"启动服务失败，错误码 %lu。", err); show_err(m, L"错误"); }
        else s_userStoppedSvc = FALSE;   /* 用户要它跑：看门狗恢复工作 */
    } else if (op == SVC_OP_STOP) {
        if (!ok) { WCHAR m[256]; _snwprintf(m,256,L"停止服务失败，错误码 %lu。", err); show_err(m, L"错误"); }
        else s_userStoppedSvc = TRUE;    /* 用户亲手停的：看门狗本会话内不再拉起 */
    }
    autostart_invalidate();
    refresh_service_status(hwnd);
}

static void do_svc_install_gui(HWND hwnd) { svc_launch(hwnd, SVC_OP_INSTALL); }
static void do_svc_uninstall_gui(HWND hwnd) {
    if (MessageBoxW(hwnd, L"确定要卸载系统服务 LANTimeSync 吗？\n卸载后将停止后台校时（GUI 仍可手动同步）。", L"确认卸载", MB_YESNO|MB_ICONQUESTION) != IDYES) return;
    svc_launch(hwnd, SVC_OP_UNINSTALL);
}
static void do_svc_start_gui(HWND hwnd) { svc_launch(hwnd, SVC_OP_START); }
static void do_svc_stop_gui(HWND hwnd)  { svc_launch(hwnd, SVC_OP_STOP); }

/* ---- 开机自启动（异步）---- */
static DWORD WINAPI startup_worker_thread(LPVOID param) {
    startup_job_t* job = (startup_job_t*)param;
    job->result = 0; job->err = 0;
    if (startup_set(job->enable)) job->result = 1;
    else job->err = GetLastError();
    PostMessageW(job->hwnd, WM_STARTUP_DONE, 0, (LPARAM)job);
    return 0;
}

static void startup_launch(HWND hwnd, bool enable) {
    if (InterlockedCompareExchange(&s_startupBusy, 1, 0) != 0) return;
    startup_job_t* job = (startup_job_t*)calloc(1, sizeof(startup_job_t));
    if (!job) { InterlockedExchange(&s_startupBusy, 0); return; }
    job->hwnd = hwnd; job->enable = enable;
    CheckDlgButton(hwnd, IDC_CHECK_AUTOSTART, enable ? BST_CHECKED : BST_UNCHECKED);
    HANDLE th = CreateThread(NULL, 0, startup_worker_thread, job, 0, NULL);
    if (!th) {
        free(job);
        InterlockedExchange(&s_startupBusy, 0);
        show_err(L"无法启动后台线程来设置开机自启动。", L"错误");
        return;
    }
    CloseHandle(th);
}

static void on_startup_done(HWND hwnd, startup_job_t* job) {
    InterlockedExchange(&s_startupBusy, 0);
    DWORD err = job ? job->err : 0;
    BOOL ok = job ? (job->result != 0) : FALSE;
    if (job) free(job);

    svc_state_t st = service_query_state();
    if (st != SVC_NOT_INSTALLED && st != SVC_UNKNOWN) {
        /* 服务已在运行时刷新会置灰复选框，这里同步一下 */
        CheckDlgButton(hwnd, IDC_CHECK_AUTOSTART, BST_UNCHECKED);
        show_info(L"系统服务已安装，无需再设置开机自启动。\n服务本身即为开机自启。", L"提示");
        autostart_invalidate();
        return;
    }
    if (!ok)
        show_err(L"设置开机自启动失败。\n可在 UAC 弹窗中点“是”授权，或右键以管理员身份运行本程序。", L"错误");
    autostart_invalidate();
}

/* ---- 状态刷新 ---- */
static void refresh_status(HWND hwnd){
    if (!s_state) return;
    LONGLONG off = s_state->last_offset_ms;
    LONGLONG rtt = s_state->last_rtt_ms;
    LONGLONG last = s_state->last_sync_sec;
    BOOL ok = s_state->last_success;
    /* last_error 由 worker 线程和本 UI 线程并发写，读也要在锁内做快照。
       锁内只拷 256 字节，没有 IO，不会拖累 1 秒轮询。 */
    char errSnap[256]; errSnap[0] = '\0';
    util_state_lock();
    memcpy(errSnap, s_state->last_error, sizeof(errSnap));
    util_state_unlock();
    const char* err = errSnap;

    WCHAR w[256];
    // 上次同步
    if (last==0) wcscpy(w, L"上次同步：从未");
    else {
        time_t t=(time_t)last; struct tm tmv; memset(&tmv,0,sizeof(tmv));
        WCHAR ts[64]= L"";
        /* localtime_s 失败时 tmv/ts 是未初始化的，直接 _snwprintf("%s")
           会读栈上垃圾。失败就退回"?"，别把未知时间当真显示。 */
        if (localtime_s(&tmv, &t) != 0 || wcsftime(ts,64,L"%Y-%m-%d %H:%M:%S", &tmv)==0)
            wcscpy(ts, L"?");
        _snwprintf(w,256,L"上次同步：%s  %s", ts, ok?L"成功":L"失败");
    }
    SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_LASTSYNC), w);

    _snwprintf(w,256,L"偏移：%lld ms", (long long)off); SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_OFFSET), w);
    _snwprintf(w,256,L"RTT：%lld ms", (long long)rtt); SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_RTT), w);
    // 下次同步估算：用 interval - elapsed
    if (s_cfg) {
        time_t now=time(NULL);
        LONGLONG elapsed = last? (LONGLONG)(now - (time_t)last) : 0;
        LONGLONG remain = (LONGLONG)s_cfg->interval_minutes*60 - elapsed;
        if (last==0) wcscpy(w, L"下次同步：--");
        else if (remain<=0) wcscpy(w, L"下次同步：即将");
        else {
            int mm=(int)(remain/60), ss=(int)(remain%60);
            _snwprintf(w,256,L"下次同步：%02d:%02d 后", mm, ss);
        }
        SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_NEXTSYNC), w);
    }

    if (err && err[0]) {
        WCHAR werr[256]; utf8_to_w(err, werr, 256);
        _snwprintf(w,256,L"状态：%s", werr); SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_STATUS), w);
    } else if (last==0) {
        SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_STATUS), L"状态：等待首次同步...");
    } else if (ok) {
        SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_STATUS), L"状态：正常");
    } else {
        SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_STATUS), L"状态：异常");
    }
}

// ---- 布局 ----
static HWND ui_place(HWND c, int x, int y) {
    if (!c) return c;
    if (s_buildPage != PAGE_FIXED)
        SetWindowPos(c, NULL, x + s_pageOX, y + s_pageOY, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (s_ctrlCount < (int)(sizeof(s_ctrls) / sizeof(s_ctrls[0]))) {
        s_ctrls[s_ctrlCount].h    = c;
        s_ctrls[s_ctrlCount].page = s_buildPage;
        s_ctrlCount++;
    }
    return c;
}

static void show_page(int idx) {
    if (idx < 0 || idx >= PAGE_COUNT) return;
    s_curPage = idx;
    for (int i = 0; i < s_ctrlCount; i++) {
        if (!s_ctrls[i].h || !IsWindow(s_ctrls[i].h)) continue;
        int p = s_ctrls[i].page;
        ShowWindow(s_ctrls[i].h, (p == idx || p == PAGE_FIXED) ? SW_SHOW : SW_HIDE);
    }
}

static HWND create_label(HWND parent, int id, const WCHAR* text, int x,int y,int w,int h){
    HWND c = CreateWindowW(L"STATIC", text, WS_CHILD|WS_VISIBLE, x,y,w,h, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_hFont, TRUE);
    return ui_place(c, x, y);
}
static HWND create_edit(HWND parent, int id, int x,int y,int w,int h){
    HWND c = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL, x,y,w,h, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_hFont, TRUE);
    return ui_place(c, x, y);
}
static HWND create_button(HWND parent, int id, const WCHAR* text, int x,int y,int w,int h, DWORD style){
    HWND c = CreateWindowW(L"BUTTON", text, WS_CHILD|WS_VISIBLE|style, x,y,w,h, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_hFont, TRUE);
    return ui_place(c, x, y);
}
static HWND create_check(HWND parent, int id, const WCHAR* text, int x,int y,int w,int h){
    return create_button(parent, id, text, x,y,w,h, BS_AUTOCHECKBOX);
}
static HWND create_group(HWND parent, int id, const WCHAR* text, int x,int y,int w,int h){
    HWND c = CreateWindowW(L"BUTTON", text, WS_CHILD|WS_VISIBLE|BS_GROUPBOX, x,y,w,h, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_hFont, TRUE);
    return ui_place(c, x, y);
}

static void build_ui(HWND hwnd){
    ensure_font(hwnd);

    /* 标签页本身：先建，用它的内容区算出页面原点 */
    s_hTab = CreateWindowExW(0, WC_TABCONTROLW, L"",
                             WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                             TAB_X, TAB_Y, TAB_W, TAB_H,
                             hwnd, (HMENU)(INT_PTR)IDC_TAB,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(s_hTab, WM_SETFONT, (WPARAM)s_hFont, TRUE);
    {
        static const WCHAR* titles[PAGE_COUNT] = {
            L"时间同步", L"系统服务", L"网络防护",
            L"安全", L"启动", L"水印", L"快捷"
        };
        for (int i = 0; i < PAGE_COUNT; i++) {
            TCITEMW it;
            ZeroMemory(&it, sizeof it);
            it.mask    = TCIF_TEXT;
            it.pszText = (LPWSTR)titles[i];
            TabCtrl_InsertItem(s_hTab, i, &it);
        }
        RECT rc;
        rc.left = TAB_X; rc.top = TAB_Y;
        rc.right = TAB_X + TAB_W; rc.bottom = TAB_Y + TAB_H;
        TabCtrl_AdjustRect(s_hTab, FALSE, &rc);   /* 得到"显存区"：去掉页签与边框 */
        s_pageOX = rc.left;
        s_pageOY = rc.top;
    }

    /* ================= 页 0：时间同步 ================= */
    s_buildPage = PAGE_SYNC;
    create_group(hwnd, IDC_GROUP_STATUS, L"状态", 0, 0, 596, 96);
    create_label(hwnd, IDC_LABEL_STATUS,  L"状态：--",  12, 20, 436, 16);
    create_label(hwnd, IDC_LABEL_LASTSYNC,L"上次同步：--", 12, 40, 280, 16);
    create_label(hwnd, IDC_LABEL_NEXTSYNC,L"下次同步：--", 300, 40, 280, 16);
    create_label(hwnd, IDC_LABEL_OFFSET,  L"偏移：--", 12, 60, 150, 16);
    create_label(hwnd, IDC_LABEL_RTT,     L"RTT：--",  170, 60, 150, 16);
    create_button(hwnd, IDC_BTN_SYNC_NOW, L"立即同步", 460, 56, 120, 26, BS_PUSHBUTTON);

    create_group(hwnd, IDC_GROUP_CONFIG, L"配置", 0, 104, 596, 150);
    int y = 122;
    create_label(hwnd, IDC_LABEL_SERVER, L"服务器地址", 12, y, 80, 16);
    create_edit(hwnd, IDC_EDIT_SERVER, 96, y-2, 260, 20);
    create_label(hwnd, IDC_LABEL_PORT, L"端口", 368, y, 36, 16);
    create_edit(hwnd, IDC_EDIT_PORT, 408, y-2, 70, 20);
    y += 24;
    create_label(hwnd, IDC_LABEL_INTERVAL, L"同步周期", 12, y, 70, 16);
    create_edit(hwnd, IDC_EDIT_INTERVAL, 88, y-2, 60, 20);
    create_label(hwnd, -1, L"分钟", 152, y, 36, 16);
    create_label(hwnd, IDC_LABEL_RETRY, L"重试", 198, y, 36, 16);
    create_edit(hwnd, IDC_EDIT_RETRY, 238, y-2, 50, 20);
    create_label(hwnd, -1, L"秒", 292, y, 24, 16);
    create_label(hwnd, IDC_LABEL_TIMEOUT, L"超时", 328, y, 36, 16);
    create_edit(hwnd, IDC_EDIT_TIMEOUT, 368, y-2, 60, 20);
    create_label(hwnd, -1, L"ms", 432, y, 30, 16);
    y += 24;
    create_label(hwnd, IDC_LABEL_MAXOFF, L"阈值 max", 12, y, 70, 16);
    create_edit(hwnd, IDC_EDIT_MAXOFF, 88, y-2, 60, 20);
    create_label(hwnd, -1, L"ms", 152, y, 30, 16);
    create_label(hwnd, IDC_LABEL_MINOFF, L"min", 188, y, 30, 16);
    create_edit(hwnd, IDC_EDIT_MINOFF, 222, y-2, 60, 20);
    create_label(hwnd, -1, L"ms", 286, y, 30, 16);
    create_check(hwnd, IDC_CHECK_FORCE, L"强制模式", 328, y, 90, 16);
    create_check(hwnd, IDC_CHECK_ALLOWLARGE, L"允许跨年校时", 428, y, 120, 16);
    y += 20;
    create_check(hwnd, IDC_CHECK_SYNCONSTART, L"启动即同步", 12, y, 110, 16);
    create_check(hwnd, IDC_CHECK_LOGENABLED, L"启用日志", 138, y, 90, 16);

    /* ================= 页 1：系统服务 ================= */
    s_buildPage = PAGE_SERVICE;
    create_group(hwnd, IDC_GROUP_SERVICE, L"系统服务", 0, 0, 596, 96);
    create_label(hwnd, IDC_LABEL_SVC_STATUS, L"服务状态：检测中…", 12, 20, 240, 16);
    create_label(hwnd, IDC_LABEL_SVC_HINT, L"", 12, 42, 420, 16);
    create_button(hwnd, IDC_BTN_SVC_INSTALL,   L"安装为系统服务", 440, 16, 144, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_SVC_UNINSTALL, L"卸载服务",       440, 16, 144, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_SVC_START,     L"启动服务",       440, 48, 68, 24, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_SVC_STOP,      L"停止服务",       516, 48, 68, 24, BS_PUSHBUTTON);

    /* 本机时钟服务 (W32Time NTP Server)
       坐标是页内坐标：组框在 y=104，里面的控件要再往下挪 104（原来那套
       绝对坐标里它们自带偏移，搬到页里必须显式加上，否则会画到上面
       那个"系统服务"组里去）。 */
    create_group(hwnd, IDC_GROUP_NTPSERVER, L"本机时钟服务", 0, 104, 596, 96);
    create_label(hwnd, IDC_LABEL_NTP_STATUS, L"本机时钟服务：检测中…", 12, 128, 260, 16);
    create_label(hwnd, IDC_LABEL_NTP_HINT, L"", 12, 150, 340, 16);
    create_button(hwnd, IDC_BTN_NTP_ENABLE,  L"开启时钟服务", 410, 124, 120, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_NTP_DISABLE, L"关闭时钟服务", 410, 124, 120, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_NTP_CHECK,   L"检测", 540, 124, 44, 26, BS_PUSHBUTTON);

    /* ================= 页 2：网络防护 ================= */
    s_buildPage = PAGE_NETLOCK;
    create_group(hwnd, IDC_GROUP_NETLOCK, L"网络防护（禁止打开网络设置）", 0, 0, 596, 300);
    create_check(hwnd, IDC_CHECK_NETLOCK, L"启用网络防护", 12, 22, 240, 18);
    create_check(hwnd, IDC_CHECK_NETLOCK_UI,
                 L"禁止启用/禁用网卡、禁止改网卡属性（写系统策略）", 30, 46, 420, 18);
    create_check(hwnd, IDC_CHECK_NETLOCK_HIDE,
                 L"同时隐藏「设置」里的网络页（Win10/11）", 30, 68, 420, 18);
    create_check(hwnd, IDC_CHECK_NETLOCK_REEN,
                 L"网卡被禁用后自动启用回来", 30, 90, 420, 18);
    create_check(hwnd, IDC_CHECK_NETLOCK_REST,
                 L"IP/掩码/网关/DNS 被改后按快照还原（会打断 DHCP 续租，默认关）", 30, 112, 540, 18);
    create_label(hwnd, IDC_LABEL_NETLOCK_STATUS, L"策略：读取中…", 12, 142, 560, 16);
    create_label(hwnd, IDC_LABEL_NETLOCK_STAT,   L"网卡：--", 12, 162, 560, 16);
    create_label(hwnd, IDC_LABEL_NETLOCK_LAST,   L"最近事件：（无）", 12, 182, 560, 16);
    create_label(hwnd, IDC_LABEL_NETLOCK_HINT,
                 L"勾选后立即写系统策略，需要管理员权限；装成系统服务后由服务常驻守护，关掉本界面也生效。",
                 12, 206, 570, 16);
    create_label(hwnd, -1,
                 L"原理性上限：安全模式、PE、另一个管理员账户都可以绕过；物理拔网线拦不住。",
                 12, 226, 570, 16);
    create_button(hwnd, IDC_BTN_NETLOCK_APPLY,   L"立即锁住", 12, 256, 110, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_NETLOCK_REMOVE,  L"解除锁定", 132, 256, 110, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_NETLOCK_REFRESH, L"刷新状态", 252, 256, 100, 26, BS_PUSHBUTTON);

    /* ================= 页 3：安全 ================= */
    s_buildPage = PAGE_SECURITY;
    create_group(hwnd, -1, L"密码保护", 0, 0, 596, 120);
    create_label(hwnd, IDC_LABEL_PWD_STATUS,
                 auth_is_set() ? L"密码保护：已启用" : L"密码保护：未设置", 12, 24, 300, 16);
    create_button(hwnd, IDC_BTN_SET_PWD,   L"设置密码", 12, 52, 110, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_CLEAR_PWD, L"清除密码", 132, 52, 110, 26, BS_PUSHBUTTON);
    create_label(hwnd, -1,
                 L"设置后，退出程序、打开主界面、修改配置都需要先输入密码。",
                 12, 88, 560, 16);

    /* ================= 页 4：启动 ================= */
    s_buildPage = PAGE_STARTUP;
    create_group(hwnd, -1, L"启动方式", 0, 0, 596, 120);
    create_check(hwnd, IDC_CHECK_AUTOSTART, L"开机自启动", 12, 24, 200, 18);
    create_label(hwnd, -1,
                 L"未安装系统服务时，用登录计划任务拉起托盘程序（会请求一次管理员权限）。",
                 12, 54, 560, 16);
    create_label(hwnd, -1,
                 L"已安装系统服务时，服务本身开机自启，这里的勾选会自动置灰。",
                 12, 76, 560, 16);

    /* ================= 页 5：水印 ================= */
    s_buildPage = PAGE_WATERMARK;
    create_group(hwnd, -1, L"桌面水印", 0, 0, 596, 210);
    create_check(hwnd, IDC_CHECK_WATERMARK, L"启用桌面水印", 12, 22, 200, 18);
    create_label(hwnd, IDC_LABEL_WM_TEXT, L"水印文字", 12, 50, 70, 16);
    create_edit(hwnd, IDC_EDIT_WM_TEXT, 88, 48, 300, 20);
    create_label(hwnd, -1, L"留空 = 本机机器名", 396, 50, 180, 16);
    create_label(hwnd, IDC_LABEL_WM_SIZE, L"字高", 12, 78, 70, 16);
    create_edit(hwnd, IDC_EDIT_WM_SIZE, 88, 76, 70, 20);
    create_label(hwnd, -1, L"像素，0 = 按分辨率自动", 166, 78, 200, 16);
    create_label(hwnd, IDC_LABEL_WM_OPACITY, L"不透明度", 12, 106, 70, 16);
    create_edit(hwnd, IDC_EDIT_WM_OPACITY, 88, 104, 70, 20);
    create_label(hwnd, -1, L"0-255，255 = 完全不透明", 166, 106, 220, 16);
    create_check(hwnd, IDC_CHECK_WM_ONTOP,
                 L"永远置顶（不勾＝贴桌面，只在桌面可见，不挡软件）", 12, 136, 460, 18);
    create_label(hwnd, -1, L"改完点下面的「应用并保存」立即生效。", 12, 168, 480, 16);

    /* ================= 页 6：快捷 ================= */
    s_buildPage = PAGE_TOOLS;
    create_group(hwnd, IDC_GROUP_ACTIONS, L"快捷", 0, 0, 596, 120);
    create_button(hwnd, IDC_BTN_VIEW_LOG, L"查看日志", 12, 24, 100, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_OPEN_DIR, L"打开程序目录", 122, 24, 120, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_EDIT_CONFIG, L"用记事本编辑配置", 252, 24, 150, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_LMS, L"机房设置", 412, 24, 100, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_ABOUT, L"关于", 522, 24, 74, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_MINIMIZE, L"最小化到托盘", 12, 62, 120, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_EXIT, L"退出程序", 142, 62, 100, 26, BS_PUSHBUTTON);
    create_label(hwnd, -1, L"退出前若设了密码保护，需要先验证密码。", 252, 68, 330, 16);

    /* ================= 底部固定条（任何页都显示） ================= */
    s_buildPage = PAGE_FIXED;
    create_button(hwnd, IDC_BTN_SAVE,   L"应用并保存", 12, 388, 110, 26, BS_PUSHBUTTON);
    create_button(hwnd, IDC_BTN_RELOAD, L"重载配置",   132, 388, 100, 26, BS_PUSHBUTTON);
    create_label(hwnd, -1, L"改动后点「应用并保存」才会落盘；关闭窗口只是收进托盘。",
                 244, 394, 380, 16);

    show_page(PAGE_SYNC);
}

// ---- 窗口过程 ----
static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp){
    /* 动态消息 ID 不能写进 case，在 switch 之前先判 */
    if (s_msgTaskbarCreated && msg == s_msgTaskbarCreated) {
        /* Explorer 重启/首次建好任务栏：旧图标已失效，必须重加 */
        LOG_INFO("TaskbarCreated received, re-adding tray icon");
        s_trayAdded = FALSE;
        if (!tray_add(hwnd))
            SetTimer(hwnd, TIMER_TRAY_RETRY, TRAY_RETRY_MS, NULL);
        /* 水印是顶层窗口（从未 SetParent），Explorer 重启不会销毁它，
           只是 Progman 句柄会换。这里重锚回桌面正上方即可；
           watermark_apply 内部也会识别失效宿主并重锚。 */
        if (s_cfg) watermark_apply(GetModuleHandleW(NULL), s_cfg);
        else watermark_reanchor();
        return 0;
    }
    if (s_msgShowWindow && msg == s_msgShowWindow) {
        /* 单实例唤起：第二个进程抢不到互斥体时发来此消息。
           与托盘双击同一口径：设了密码必须先验证，否则密码形同虚设。 */
        if (auth_is_set() && !auth_prompt_verify(hwnd)) return 0;
        window_bring_to_front(hwnd);
        return 0;
    }
    switch(msg){
        case WM_CREATE:
            build_ui(hwnd);
            ui_load_from_cfg(hwnd);
            /* 注册跨进程消息：必须在 UIPI 放行与托盘添加之前就绪 */
            if (!s_msgTaskbarCreated)
                s_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
            if (!s_msgShowWindow)
                s_msgShowWindow = RegisterWindowMessageW(L"LANTimeSync_ShowWindow");
            /* 高完整性（开机 HIGHEST 任务）下放行托盘回调与跨进程消息，
               否则 Explorer 的点击会被 UIPI 静默丢弃 */
            tray_allow_message(hwnd, WM_TRAYICON);
            tray_allow_message(hwnd, s_msgTaskbarCreated);
            tray_allow_message(hwnd, s_msgShowWindow);
            if (!tray_add(hwnd)) {
                /* 开机时 Explorer 尚未就绪是常态：挂重试定时器，
                   图标加上后在 TIMER 分支里自行停掉 */
                SetTimer(hwnd, TIMER_TRAY_RETRY, TRAY_RETRY_MS, NULL);
            }
            SetTimer(hwnd, TIMER_STATUS, 1000, NULL);
            /* 水印兜底自检：Win7 切 Aero/Basic 时分层表面会作废、Z 序会重排，
               窗口过程里的消息是主路径，这里防止漏消息导致水印永久消失。 */
            SetTimer(hwnd, TIMER_WM_CHECK, WM_CHECK_MS, NULL);
            refresh_status(hwnd);
            refresh_service_status(hwnd);
            refresh_ntp_status(hwnd);
            // 首次进入后台静默检测一次，避免 1s 轮询里拉起 netsh 卡顿
            ntp_launch(hwnd, NTP_OP_CHECK);
            return 0;
        case WM_NOTIFY: {
            /* 标签页切换：TabCtrl 把通知发给父窗口，这里按页显隐控件。
               不换成"每次销毁重建控件"是因为控件的输入内容（编辑框里正在
               敲的数字）不该因为翻一下页就丢。 */
            LPNMHDR nh = (LPNMHDR)lp;
            if (nh && nh->idFrom == IDC_TAB && nh->code == TCN_SELCHANGE) {
                int sel = TabCtrl_GetCurSel(s_hTab);
                if (sel >= 0 && sel < PAGE_COUNT) {
                    show_page(sel);
                    if (sel == PAGE_NETLOCK) refresh_netlock_status(hwnd);
                    /* 服务页的按钮是"装/卸、启/停 二选一"，由 refresh_* 决定
                       显示哪一个；切回来时要立刻刷新一次，否则会空白到下一次
                       定时器（最多 1 秒，但看起来像没反应）。 */
                    if (sel == PAGE_SERVICE) { refresh_service_status(hwnd); refresh_ntp_status(hwnd); }
                }
                return 0;
            }
            break;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (code==BN_CLICKED || code==0) {
                switch(id){
                    case IDC_BTN_SYNC_NOW: do_sync_now_gui(hwnd); break;
                    case IDC_BTN_SAVE: if (ui_save_to_cfg(hwnd)) { show_info(L"配置已保存。", L"成功"); ui_load_from_cfg(hwnd); refresh_service_status(hwnd); } break;
                    case IDC_BTN_RELOAD: {
                        config_t tmp; if (config_load(&tmp, s_cfgPath)) { util_state_lock(); *s_cfg=tmp; util_state_unlock(); ui_load_from_cfg(hwnd); refresh_service_status(hwnd); show_info(L"已重载配置。", L"提示"); } else show_err(L"重载失败。", L"错误");
                        break;
                    }
                    case IDC_BTN_VIEW_LOG: do_view_log_gui(); break;
                    case IDC_BTN_OPEN_DIR: do_open_dir_gui(); break;
                    case IDC_BTN_EDIT_CONFIG: do_edit_config_gui(); break;
                    case IDC_BTN_LMS: {
                        if (auth_is_set() && !auth_prompt_verify(hwnd)) break;
                        lms_studentcfg_open(hwnd, s_cfg, s_cfgPath);
                        break;
                    }
                    case IDC_BTN_ABOUT: do_about_gui(); break;
                    case IDC_BTN_MINIMIZE: ShowWindow(hwnd, SW_HIDE); break;
                    case IDC_BTN_SVC_INSTALL:   do_svc_install_gui(hwnd); break;
                    case IDC_BTN_SVC_UNINSTALL: do_svc_uninstall_gui(hwnd); break;
                    case IDC_BTN_SVC_START:     do_svc_start_gui(hwnd); break;
                    case IDC_BTN_SVC_STOP:      do_svc_stop_gui(hwnd); break;
                    case IDC_BTN_EXIT: {
                        if (auth_is_set() && !auth_prompt_verify(hwnd)) break;
                        // 真退出。worker 线程 task_run 的退出条件就是
                        // service_is_stopping()，而它同时也是 SCM 停止标志，
                        // 所以这里只需 service_set_stopping()，主线程随后
                        // DestroyWindow -> PostQuitMessage 结束消息循环，
                        // main.c 的 run_as_tray 会等 worker 收尾。
                        //
                        // 先告诉服务侧看门狗"这是用户自己要退的"：否则服务
                        // 会在几十秒后把托盘重新拉起来，用户点退出毫无效果，
                        // 只会以为开关坏了。任务管理器结束进程不经过这里，
                        // 所以被杀是可以被拉回的。
                        trayguard_note_user_quit();
                        service_set_stopping();
                        DestroyWindow(hwnd);
                        break;
                    }
                    case IDC_CHECK_LOGENABLED:
                        break;
                    case IDC_BTN_SET_PWD: {
                        if (!auth_is_set()) {
                            if (auth_prompt_set(hwnd))
                                SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_PWD_STATUS), L"密码保护：已启用");
                        } else {
                            if (!auth_prompt_verify(hwnd)) break;
                            if (auth_prompt_set(hwnd))
                                SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_PWD_STATUS), L"密码保护：已启用");
                        }
                        break;
                    }
                    case IDC_BTN_CLEAR_PWD: {
                        if (!auth_is_set()) { show_info(L"尚未设置密码。", L"提示"); break; }
                        if (!auth_prompt_verify(hwnd)) break;
                        if (MessageBoxW(hwnd, L"确定要清除密码保护吗？", L"确认", MB_YESNO|MB_ICONQUESTION)!=IDYES) break;
                        if (auth_clear()) SetWindowTextW(GetDlgItem(hwnd, IDC_LABEL_PWD_STATUS), L"密码保护：未设置");
                        else show_err(L"清除失败。", L"错误");
                        break;
                    }
                    case IDC_CHECK_AUTOSTART: {
                        BOOL checked = IsDlgButtonChecked(hwnd, IDC_CHECK_AUTOSTART)==BST_CHECKED;
                        // 服务已安装时不应允许通过 Run 键/计划任务自启，刷新会置灰，
                        // 此处防御性再拦一次。service_query_state 每次都要开关一次
                        // SCM，判两次会白付一份开销，这里只查一次。
                        svc_state_t st = service_query_state();
                        if (st != SVC_NOT_INSTALLED && st != SVC_UNKNOWN) {
                            CheckDlgButton(hwnd, IDC_CHECK_AUTOSTART, BST_UNCHECKED);
                            show_info(L"系统服务已安装，无需再设置开机自启动。\n服务本身即为开机自启。", L"提示");
                            break;
                        }
                        if (checked)
                            show_info(L"接下来会请求管理员权限，用于创建开机自启动计划任务。\n请在 UAC 弹窗中点“是”。", L"提示");
                        startup_launch(hwnd, checked ? true : false);
                        break;
                    }
                    case IDC_CHECK_WATERMARK: {
                        bool on = IsDlgButtonChecked(hwnd, IDC_CHECK_WATERMARK)==BST_CHECKED;
                        util_state_lock();
                        s_cfg->watermark_enabled = on;
                        util_state_unlock();
                        /* 即时生效：点完就能看到水印出现/消失，不用重启程序
                           去猜有没有生效。 */
                        watermark_apply(GetModuleHandleW(NULL), s_cfg);
                        /* 一并落盘，否则下次启动又回到原设置，用户会以为开关没记住 */
                        if (!config_save(s_cfg, s_cfgPath)) {
                            WCHAR msg[600];
                            WCHAR wpath[MAX_PATH * 2];
                            utf8_to_w(s_cfgPath, wpath, MAX_PATH * 2);
                            _snwprintf(msg, 600, L"水印已%s，但保存配置失败：\n%ls\n\n重启后会回到原设置。",
                                       on ? L"显示" : L"隐藏", wpath);
                            msg[599] = L'\0';
                            show_err(msg, L"保存失败");
                        } else {
                            LOG_INFO("desktop watermark %s via GUI", on ? "enabled" : "disabled");
                        }
                        break;
                    }
                    case IDC_BTN_NTP_ENABLE:  ntp_launch(hwnd, NTP_OP_ENABLE); break;
                    case IDC_BTN_NTP_DISABLE: {
                        if (MessageBoxW(hwnd, L"确定要关闭本机时钟服务吗？\n关闭后学生机将无法从本机同步时间。", L"确认", MB_YESNO|MB_ICONQUESTION)!=IDYES) break;
                        ntp_launch(hwnd, NTP_OP_DISABLE); break;
                    }
                    case IDC_BTN_NTP_CHECK:   ntp_launch(hwnd, NTP_OP_CHECK); break;

                    /* ---- 网络防护 ---- */
                    case IDC_CHECK_NETLOCK: {
                        bool on = IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK)==BST_CHECKED;
                        if (!netlock_store(hwnd)) {
                            /* 存不下去就说明这次开关没生效，把界面改回真实状态，
                               否则用户以为锁上了，重启后才发现是空的。 */
                            CheckDlgButton(hwnd, IDC_CHECK_NETLOCK, on ? BST_UNCHECKED : BST_CHECKED);
                            netlock_sync_enable_state(hwnd);
                            show_err(L"保存配置失败，网络防护未改动。", L"保存失败");
                            break;
                        }
                        netlock_sync_enable_state(hwnd);
                        if (on) {
                            /* 本进程先跑起守护（提权运行时立刻有效）；
                               写策略要管理员，交给提权子进程。 */
                            netguard_start(s_cfg, s_cfgPath);
                            if (IsDlgButtonChecked(hwnd, IDC_CHECK_NETLOCK_UI)==BST_CHECKED)
                                netlock_launch(hwnd, L"--netlock-apply");
                        } else {
                            /* 关掉必须"擦干净"：策略键留着，用户会找不到网络设置，
                               这是这类功能最容易出的售后事故。服务在跑就交给服务
                               （它 30 秒内自会清理，也不用弹 UAC）。 */
                            svc_state_t st = service_query_state();
                            if (st == SVC_RUNNING || st == SVC_START_PENDING)
                                LOG_INFO("netlock: disabled, service will remove policy");
                            else
                                netlock_launch(hwnd, L"--netlock-remove");
                        }
                        refresh_netlock_status(hwnd);
                        break;
                    }
                    case IDC_CHECK_NETLOCK_UI:
                    case IDC_CHECK_NETLOCK_HIDE:
                    case IDC_CHECK_NETLOCK_REEN:
                    case IDC_CHECK_NETLOCK_REST: {
                        netlock_store(hwnd);
                        refresh_netlock_status(hwnd);
                        break;
                        }
                    case IDC_BTN_NETLOCK_APPLY: {
                        netlock_store(hwnd);
                        netlock_launch(hwnd, L"--netlock-apply");
                        break;
                    }
                    case IDC_BTN_NETLOCK_REMOVE: {
                        if (MessageBoxW(hwnd, L"确定要解除网络防护吗？\n解除后学生可以自己禁用网卡、改网卡属性。",
                                        L"确认", MB_YESNO|MB_ICONQUESTION)!=IDYES) break;
                        netlock_store(hwnd);
                        netlock_launch(hwnd, L"--netlock-remove");
                        break;
                    }
                    case IDC_BTN_NETLOCK_REFRESH: refresh_netlock_status(hwnd); break;
                    default: break;
                }
            }
            return 0;
        }
        case WM_TIMER:
            if (wp==TIMER_STATUS) {
                /* 配置在程序外被改过（记事本/被篡改后恢复）：重填控件。
                   不这么做，界面还显示旧值——用户看不到自己改动的效果，
                   之后点"保存"还会把旧值写回去覆盖掉。 */
                if (cguard_take_ui_reload()) {
                    ui_load_from_cfg(hwnd);
                    autostart_invalidate();
                }
                refresh_status(hwnd); refresh_service_status(hwnd);
                /* 只有停在这一页时才去读注册表/设备状态：翻到别的页还每秒查
                   一遍策略是白花的开销（SetupDi 枚举 + RegOpenKey）。 */
                if (s_curPage == PAGE_NETLOCK) refresh_netlock_status(hwnd);
            }
            else if (wp==TIMER_TRAY_RETRY) {
                if (s_trayAdded) KillTimer(hwnd, TIMER_TRAY_RETRY);
                else if (tray_add(hwnd)) KillTimer(hwnd, TIMER_TRAY_RETRY);
                /* 仍失败则保持定时器，下轮继续；tray_add 内已记 warn。
                   开机时 Explorer 未就绪会导致水印暂时锚定失败（藏在最底），
                   在托盘重试的同时顺手重锚，桌面建好后自动回到桌面正上方。 */
                watermark_reanchor();
            }
            else if (wp==TIMER_WM_CHECK) watermark_check();
            else if (wp==TIMER_ONCE_RESULT) poll_once_result(hwnd);
            else if (wp==99) { KillTimer(hwnd, 99); refresh_service_status(hwnd); refresh_ntp_status(hwnd); }
            return 0;
        case WM_SVC_DONE: {
            svc_op_t op = (svc_op_t)wp;
            svc_job_t* job = (svc_job_t*)lp;
            on_svc_done(hwnd, op, job);
            return 0;
        }
        case WM_NTP_DONE: {
            ntp_op_t op = (ntp_op_t)wp;
            ntp_job_t* job = (ntp_job_t*)lp;
            on_ntp_done(hwnd, op, job);
            return 0;
        }
        case WM_LMS_NOTIFY:
            lms_ui_handle((lms_ui_msg_t*)lp);
            return 0;
        case WM_LMS_CFG_APPLIED:
            ui_load_from_cfg(hwnd);
            refresh_service_status(hwnd);
            return 0;
        case WM_LMS_UPDATE_APPLY:
            /* 学生端要重启换程序：走与托盘"退出"完全相同的收尾路径。
               先写退出标记，否则服务侧看门狗会在几十秒后把旧版本拉回来，
               正好和 updater 的替换打架。新进程启动时会清掉这个标记。 */
            trayguard_note_user_quit();
            service_set_stopping();
            DestroyWindow(hwnd);
            return 0;
        case WM_STARTUP_DONE: {
            startup_job_t* job = (startup_job_t*)lp;
            on_startup_done(hwnd, job);
            return 0;
        }
        case WM_TRAYICON:
            if (LOWORD(lp)==WM_RBUTTONUP || LOWORD(lp)==WM_CONTEXTMENU) tray_show_menu(hwnd);
            else if (LOWORD(lp)==WM_LBUTTONDBLCLK || LOWORD(lp)==WM_LBUTTONUP) {
                // 最小化状态下单击即视为唤起，避免用户误双击产生两次密码框
                static DWORD lastBring = 0;
                DWORD now = GetTickCount();
                if (now - lastBring < 600) break;
                lastBring = now;
                if (auth_is_set() && !auth_prompt_verify(hwnd)) break;
                window_bring_to_front(hwnd);
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((wp & 0xFFF0)==SC_MINIMIZE) { ShowWindow(hwnd, SW_HIDE); return 0; }
            break;
        case WM_CLOSE:
            // 关闭按钮 -> 隐藏到托盘，而不是退出
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, TIMER_STATUS);
            KillTimer(hwnd, TIMER_TRAY_RETRY);
            KillTimer(hwnd, TIMER_ONCE_RESULT);
            if (s_onceResult[0]) { DeleteFileW(s_onceResult); s_onceResult[0] = L'\0'; }
            tray_remove(hwnd);
            PostQuitMessage(0);
            return 0;
        case WM_ENDSESSION:
            // 系统关机时确保托盘图标移除
            tray_remove(hwnd);
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void window_bring_to_front(HWND hwnd){
    if (!hwnd) hwnd=s_hMain;
    if (!hwnd) return;
    if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOW);
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
}

HWND window_create(HINSTANCE hInst, config_t* cfg, task_state_t* state,
                   const char* cfgPath, const char* exeDir){
    s_cfg=cfg; s_state=state;
    if (cfgPath) strncpy(s_cfgPath, cfgPath, sizeof(s_cfgPath)-1);
    if (exeDir)  strncpy(s_exeDir,  exeDir,  sizeof(s_exeDir)-1);

    InitCommonControls();

    WNDCLASSW wc; memset(&wc,0,sizeof(wc));
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"LANTimeSyncMainWnd";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP));
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE+1);
    RegisterClassW(&wc);

    int W=640, H=424;
    RECT rc={0,0,W,H};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX & ~WS_THICKFRAME, FALSE);
    int winW = rc.right-rc.left, winH = rc.bottom-rc.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN)-winW)/2;
    int sy = (GetSystemMetrics(SM_CYSCREEN)-winH)/2;

    HWND hwnd = CreateWindowExW(0, L"LANTimeSyncMainWnd", L"LAN Time Sync",
                                WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX & ~WS_THICKFRAME,
                                sx, sy, winW, winH,
                                NULL, NULL, hInst, NULL);
    s_hMain = hwnd;
    return hwnd;
}

int window_message_loop(HWND hwnd){
    (void)hwnd;
    MSG msg;
    int r;
    while ((r = GetMessageW(&msg, NULL, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    /* GetMessageW 返回 -1 表示出错（如 hwnd 无效），此时 msg 内容未定义。
       过去直接 return msg.wParam 会读一个未初始化结构体，把垃圾退出码
       交给进程。出错按 1 返回，正常退出（WM_QUIT）才用 wParam。 */
    return (r == 0) ? (int)msg.wParam : 1;
}
