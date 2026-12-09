#define UNICODE
#define _UNICODE

#include <winsock2.h>
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lms_teachrich.h"
#include <richedit.h>
#include "lms_img.h"
#include "resource.h"
#include "util.h"

/* RichEdit 的窗口类：Vista 起系统自带 Msftedit.dll，提供 RICHEDIT50W
   （RichEdit 4.1）。富ed20.dll 的 RICHEDIT20W 只有 RTF 2.0，不支持
   颜色表和 Unicode 转义，所以不用它。 */
#define RICH_CLASS L"RICHEDIT50W"

static HMODULE s_richDll;
static bool    s_ready;
static HFONT   s_font;
static HFONT   s_fontBold;

/* 图片条内容 */
static lms_img_t s_imgs[LMS_MAX_MSG_IMG];
static int       s_imgN;
static HWND      s_bar;
static void    (*s_on_change)(void);   /* 内容变化 → 通知界面重排 */

/* ------------------------------------------------------------------ */
/* 初始化                                                              */
/* ------------------------------------------------------------------ */

static void ensure_font(void) {
    if (s_font) return;
    HDC dc = GetDC(NULL);
    int dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);
    s_font = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    s_fontBold = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
}

bool lms_teachrich_init(void) {
    if (s_ready) return true;
    ensure_font();
    s_richDll = LoadLibraryW(L"Msftedit.dll");
    if (!s_richDll) {
        LOG_WARN("lms-rich: Msftedit.dll not found, rich text disabled");
        return false;
    }
    s_ready = true;
    return true;
}

bool lms_teachrich_available(void) {
    return s_ready;
}

/* ------------------------------------------------------------------ */
/* 正文控件                                                            */
/* ------------------------------------------------------------------ */

static void rich_setup(HWND h) {
    SendMessageW(h, WM_SETFONT, (WPARAM)s_font, TRUE);
    SendMessageW(h, EM_SETBKGNDCOLOR, 0, (LPARAM)RGB(255, 255, 255));
    SendMessageW(h, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 6);
    /* 撤销步数：0 等于彻底禁用（Ctrl+Z 无效），给 100 步够老师改错别字。 */
    SendMessageW(h, EM_SETUNDOLIMIT, 100, 0);
    /* 禁止插入 OLE 对象：老师从 Word 里粘一段带图内容时，RichEdit 默认会
       塞进 OLE 对象，学生端加载就会去实例化 ActiveX。这里直接从源头堵。
       EM_SETOPTIONS 的 wParam 是运算方式：ECOOP_ORNOT 表示"清除 lParam 里的位"。 */
    /* RichEdit 默认不插入 OLE 对象（ECOOBJECT 没开），粘贴 Word 内容只会
       带进纯文本和 RTF 格式，这里不用再额外关。 */
}

HWND lms_teachrich_create_body(HWND parent, int id, int x, int y, int w, int h) {
    if (!lms_teachrich_init()) return NULL;
    HWND hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, RICH_CLASS, L"",
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL |
                                ES_MULTILINE | ES_WANTRETURN | ES_NOHIDESEL,
                                x, y, w, h, parent, (HMENU)(INT_PTR)id,
                                GetModuleHandleW(NULL), NULL);
    if (!hwnd) return NULL;
    rich_setup(hwnd);
    return hwnd;
}

/* ------------------------------------------------------------------ */
/* 格式工具条                                                          */
/* ------------------------------------------------------------------ */

static HWND mk_tool(HWND parent, int id, const WCHAR* text, int x, int y, int w, int h) {
    HWND b = CreateWindowExW(0, L"BUTTON", text,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                             x, y, w, h, parent, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(b, WM_SETFONT, (WPARAM)s_fontBold, TRUE);
    return b;
}

void lms_teachrich_create_toolbar(HWND parent, int x, int y, int h) {
    ensure_font();
    int bw = 26, gap = 4;
    int cx = x;
    cx += mk_tool(parent, IDC_LMS_RICH_B,     L"B",     cx, y, bw, h) ? bw + gap : 0;
    cx += mk_tool(parent, IDC_LMS_RICH_I,     L"I",     cx, y, bw, h) ? bw + gap : 0;
    cx += mk_tool(parent, IDC_LMS_RICH_U,     L"U",     cx, y, bw, h) ? bw + gap : 0;
    cx += mk_tool(parent, IDC_LMS_RICH_BIG,   L"A+",    cx, y, bw, h) ? bw + gap : 0;
    cx += mk_tool(parent, IDC_LMS_RICH_SMALL, L"A-",    cx, y, bw, h) ? bw + gap : 0;
    cx += mk_tool(parent, IDC_LMS_RICH_COLOR, L"字色",  cx, y, 40, h) ? 40 + gap : 0;
    mk_tool(parent, IDC_LMS_RICH_BULLET, L"•", cx, y, bw, h);
}

/* 没有选区时，把整篇都当作用对象：先临时全选，改完再把选区还原。 */
static void with_selection(HWND h, void (*fn)(HWND, void*), void* arg) {
    DWORD s = 0, e = 0;
    SendMessageW(h, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    bool had = (e > s);
    if (!had) SendMessageW(h, EM_SETSEL, 0, -1);
    fn(h, arg);
    if (!had) SendMessageW(h, EM_SETSEL, s, e);
}

static void toggle_effect(HWND h, void* arg) {
    DWORD mask = *(DWORD*)arg;
    CHARFORMAT2 cf;
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    SendMessageW(h, EM_GETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    bool on = (cf.dwMask & mask) && (cf.dwEffects & mask);
    cf.dwMask = mask;
    cf.dwEffects = on ? 0 : mask;
    SendMessageW(h, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
}

/* CHARFORMAT2.yHeight 的单位是 twips（1 磅 = 20 twips），默认正文 9 磅 = 180。
   上限必须大于常用字号，否则 A+ 一加就被夹回去，表现为"变大不生效"。 */
static void change_size(HWND h, void* arg) {
    int delta = *(int*)arg;
    CHARFORMAT2 cf;
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    SendMessageW(h, EM_GETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    LONG hp = cf.yHeight;
    /* 选区里字号不一致时 dwMask 不带 CFM_SIZE，yHeight 不可信，
       按默认 9 磅起算，免得一路被拉到下限再也回不来。 */
    if (!(cf.dwMask & CFM_SIZE) || hp < 20) hp = 180;
    hp += delta;
    if (hp < 80) hp = 80;              /* 最小 4 磅 */
    if (hp > 1440) hp = 1440;          /* 最大 72 磅 */
    cf.dwMask = CFM_SIZE;
    cf.yHeight = hp;
    SendMessageW(h, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
}

static void pick_color(HWND h, void* arg) {
    (void)arg;
    CHOOSECOLORW cc;
    ZeroMemory(&cc, sizeof(cc));
    COLORREF cust[16];
    ZeroMemory(cust, sizeof(cust));
    cc.lStructSize = sizeof(cc);
    cc.hwndOwner = h;
    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    cc.lpCustColors = cust;
    cc.rgbResult = RGB(0, 0, 0);
    if (!ChooseColorW(&cc)) return;

    CHARFORMAT2 cf;
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    SendMessageW(h, EM_GETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    cf.dwMask = CFM_COLOR;
    /* 必须清掉 CFE_AUTOCOLOR：GETCHARFORMAT 拿回来的普通文字带这一位，
       而 RichEdit 规定"设了自动色就忽略 crTextColor"，结果就是选完颜色不变。 */
    cf.dwEffects &= ~CFE_AUTOCOLOR;
    cf.crTextColor = cc.rgbResult;
    SendMessageW(h, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
}

/* 项目符号：给选中行（或当前行）行首插一个 "• "。 */
static void insert_bullet(HWND h, void* arg) {
    (void)arg;
    DWORD s = 0, e = 0;
    SendMessageW(h, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    int line = (int)SendMessageW(h, EM_LINEFROMCHAR, (WPARAM)s, 0);
    int idx = (int)SendMessageW(h, EM_LINEINDEX, (WPARAM)line, 0);
    SendMessageW(h, EM_SETSEL, (WPARAM)idx, (LPARAM)idx);
    SendMessageW(h, EM_REPLACESEL, FALSE, (LPARAM)L"\u2022 ");
    SendMessageW(h, EM_SETSEL, s, e);
}

void lms_teachrich_on_command(HWND rich, int id) {
    if (!rich) return;
    /* 诊断用：老师点了哪个格式按钮。配合 export 后的 RTF dump 能定位
       "设了格式但发出去没有"到底断在哪一环。 */
    LOG_INFO("lms-rich: cmd id=%d", id);
    DWORD b = CFM_BOLD, i = CFM_ITALIC, u = CFM_UNDERLINE;
    int up = 20, down = -20;           /* 每次 1 磅 */
    switch (id) {
    case IDC_LMS_RICH_B:     with_selection(rich, toggle_effect, &b); break;
    case IDC_LMS_RICH_I:     with_selection(rich, toggle_effect, &i); break;
    case IDC_LMS_RICH_U:     with_selection(rich, toggle_effect, &u); break;
    case IDC_LMS_RICH_BIG:   with_selection(rich, change_size, &up); break;
    case IDC_LMS_RICH_SMALL: with_selection(rich, change_size, &down); break;
    case IDC_LMS_RICH_COLOR: with_selection(rich, pick_color, NULL); break;
    case IDC_LMS_RICH_BULLET:with_selection(rich, insert_bullet, NULL); break;
    default: return;
    }
    InvalidateRect(rich, NULL, FALSE);
}

/* ------------------------------------------------------------------ */
/* 图片条                                                              */
/* ------------------------------------------------------------------ */

#define BAR_THUMB_W  96
#define BAR_THUMB_H  64
#define BAR_PAD       6

static void bar_layout(int* rows, int* cols, int* cellW, int* cellH) {
    /* 此前是 GetClientRect(s_bar, &w)：把 16 字节 RECT 写进单个 int 栈变量，
       写穿相邻局部变量，且 w 恰好读到 left(=0) 导致永远单列。必须用 RECT。 */
    int w = 0;
    if (s_bar) { RECT rc; if (GetClientRect(s_bar, &rc)) w = rc.right - rc.left; }
    int c = (w - BAR_PAD * 2) / (BAR_THUMB_W + BAR_PAD);
    if (c < 1) c = 1;
    *cols = c;
    *rows = (s_imgN + c - 1) / c;
    *cellW = c * BAR_THUMB_W + (c + 1) * BAR_PAD;
    *cellH = (*rows) * (BAR_THUMB_H + BAR_PAD) + BAR_PAD;
}

/* 图片条高度随图片数变化：没有图片时不占地方。 */
int lms_teachrich_bar_height(void) {
    if (s_imgN <= 0) return 0;
    int rows, cols, cw, ch;
    bar_layout(&rows, &cols, &cw, &ch);
    return ch;
}

static void bar_refresh(void);

static LRESULT CALLBACK BarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(RGB(248, 250, 252));
        FillRect(dc, &rc, br);
        DeleteObject(br);

        int rows, cols, cw, ch;
        bar_layout(&rows, &cols, &cw, &ch);
        for (int i = 0; i < s_imgN; i++) {
            int r = i / cols, c = i % cols;
            int x = BAR_PAD + c * (BAR_THUMB_W + BAR_PAD);
            int y = BAR_PAD + r * (BAR_THUMB_H + BAR_PAD);
            RECT cell = { x, y, x + BAR_THUMB_W, y + BAR_THUMB_H };
            /* 底板 */
            HBRUSH b2 = CreateSolidBrush(RGB(255, 255, 255));
            FillRect(dc, &cell, b2);
            DeleteObject(b2);
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(209, 213, 219));
            HGDIOBJ op = SelectObject(dc, pen);
            HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, cell.left, cell.top, cell.right, cell.bottom);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(pen);

            RECT inner = cell;
            InflateRect(&inner, -2, -2);
            lms_img_draw_thumb(dc, &s_imgs[i], inner);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int x = (int)(short)LOWORD(lp), y = (int)(short)HIWORD(lp);
        int rows, cols, cw, ch;
        bar_layout(&rows, &cols, &cw, &ch);
        for (int i = 0; i < s_imgN; i++) {
            int r = i / cols, c = i % cols;
            int bx = BAR_PAD + c * (BAR_THUMB_W + BAR_PAD);
            int by = BAR_PAD + r * (BAR_THUMB_H + BAR_PAD);
            if (x >= bx && x < bx + BAR_THUMB_W && y >= by && y < by + BAR_THUMB_H) {
                lms_img_free(&s_imgs[i]);
                for (int k = i; k < s_imgN - 1; k++) s_imgs[k] = s_imgs[k + 1];
                s_imgN--;
                bar_refresh();
                return 0;
            }
        }
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

HWND lms_teachrich_create_bar(HWND parent, int id, int x, int y, int w, int h) {
    ensure_font();
    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = BarProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSRichBar";
    wc.hbrBackground = NULL;
    RegisterClassW(&wc);

    s_bar = CreateWindowExW(0, L"LMSRichBar", L"",
                            WS_CHILD | WS_VISIBLE,
                            x, y, w, h, parent, (HMENU)(INT_PTR)id,
                            GetModuleHandleW(NULL), NULL);
    return s_bar;
}

/* ------------------------------------------------------------------ */
/* 图片导入                                                            */
/* ------------------------------------------------------------------ */

static void bar_refresh(void) {
    if (s_bar) InvalidateRect(s_bar, NULL, FALSE);
    if (s_on_change) s_on_change();
}

void lms_teachrich_set_change_cb(void (*fn)(void)) {
    s_on_change = fn;
}

static int img_add(const lms_img_t* img) {
    if (s_imgN >= LMS_MAX_MSG_IMG) return -1;
    if (img->len > LMS_MAX_IMG_BYTES) return -2;
    s_imgs[s_imgN] = *img;
    s_imgs[s_imgN].png = (unsigned char*)malloc((size_t)img->len);
    if (!s_imgs[s_imgN].png) return -4;
    memcpy(s_imgs[s_imgN].png, img->png, (size_t)img->len);
    s_imgN++;
    bar_refresh();
    return 0;
}

/* 从剪贴板/文件导入图片。成功返回 0。 */
int lms_teachrich_import_clipboard(char* err, int errcap) {
    lms_img_t img;
    ZeroMemory(&img, sizeof(img));
    int rc = lms_img_from_clipboard(&img, err, errcap);
    if (rc != 0) return rc;
    rc = img_add(&img);
    lms_img_free(&img);
    if (rc == -1 && err && errcap > 0) strcpy(err, "最多附加 6 张图片");
    else if (rc == -2 && err && errcap > 0) strcpy(err, "图片太大");
    return rc;
}

int lms_teachrich_import_file(const char* path, char* err, int errcap) {
    lms_img_t img;
    ZeroMemory(&img, sizeof(img));
    int rc = lms_img_from_file(path, &img, err, errcap);
    if (rc != 0) return rc;
    rc = img_add(&img);
    lms_img_free(&img);
    if (rc == -1 && err && errcap > 0) strcpy(err, "最多附加 6 张图片");
    return rc;
}

int lms_teachrich_img_count(void) {
    return s_imgN;
}

int lms_teachrich_img_get(int idx, lms_img_t* out) {
    if (idx < 0 || idx >= s_imgN || !out) return -1;
    *out = s_imgs[idx];
    out->png = (unsigned char*)malloc((size_t)s_imgs[idx].len);
    if (!out->png) return -4;
    memcpy(out->png, s_imgs[idx].png, (size_t)s_imgs[idx].len);
    return 0;
}

void lms_teachrich_reset(void) {
    for (int i = 0; i < s_imgN; i++) lms_img_free(&s_imgs[i]);
    s_imgN = 0;
    bar_refresh();
}

/* ------------------------------------------------------------------ */
/* 粘贴 / 拖拽拦截                                                    */
/* ------------------------------------------------------------------ */

static bool has_text_clipboard(void) {
    return IsClipboardFormatAvailable(CF_UNICODETEXT) ||
           IsClipboardFormatAvailable(CF_TEXT);
}

/* 剪贴板里有文字就交回 RichEdit 自己粘（能保留从 Word 带来的格式），
   只有纯图片时才由本模块接管。返回 true 表示消息已消化，调用方不要再往下传。 */
static bool try_import_clip(void) {
    if (has_text_clipboard()) return false;
    LOG_INFO("lms-rich: paste intercepted, importing image from clipboard");
    char err[128] = "";
    int rc = lms_teachrich_import_clipboard(err, sizeof(err));
    if (rc == 0) return true;            /* 图片已进图片条，正文不动 */
    if (rc == -1) return false;          /* 剪贴板里没有图片，按原样处理 */
    if (err[0]) {
        /* err 是 UTF-8 窄串：转宽再弹（直接传宽 API 是字节流误读，编译告警 C4133） */
        WCHAR werr[256] = L"";
        MultiByteToWideChar(CP_UTF8, 0, err, -1, werr, 256);
        werr[255] = L'\0';
        MessageBoxW(NULL, werr, L"插入图片", MB_ICONWARNING);
    }
    return true;                         /* 已经报过错，别再往下传 */
}

typedef struct {
    HWND rich;
    HWND bar;
} rich_ctx_t;

static LRESULT CALLBACK RichSub(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                UINT_PTR id, DWORD_PTR ref) {
    switch (msg) {
    case WM_PASTE:
        /* 有文字时不能 return 0：那样就把粘贴吞掉了。break 交给 RichEdit。 */
        if (try_import_clip()) return 0;
        break;
    case WM_KEYDOWN:
        if (wp == 'V' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if (try_import_clip()) return 0;
            /* 有文字：显式转成 WM_PASTE，不依赖 RichEdit 对 Ctrl+V 的按键处理。
               重新进来时 has_text_clipboard 仍为真，会落到 DefSubclassProc，不会递归。 */
            SendMessageW(hwnd, WM_PASTE, 0, 0);
            return 0;
        }
        break;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
        char err[128] = "";
        for (UINT i = 0; i < n; i++) {
            WCHAR f[MAX_PATH];
            if (!DragQueryFileW(drop, i, f, MAX_PATH)) continue;
            char u8[MAX_PATH * 3];
            if (!WideCharToMultiByte(CP_UTF8, 0, f, -1, u8, sizeof(u8), NULL, NULL)) continue;
            lms_teachrich_import_file(u8, err, sizeof(err));
        }
        DragFinish(drop);
        return 0;
    }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void lms_teachrich_attach(HWND rich) {
    if (!rich) return;
    SetWindowSubclass(rich, RichSub, 1, 0);
    DragAcceptFiles(rich, TRUE);
}

/* ------------------------------------------------------------------ */
/* 导出 RTF                                                            */
/* ------------------------------------------------------------------ */

static char*  s_outBuf;
static size_t s_outLen;
static size_t s_outCap;

/* EDITSTREAMCALLBACK 是 4 个参数：最后一个 pcb 必须回填"这次实际读写了
   多少字节"，RichEdit 靠它推进流。少了它，导出内容不可靠；x86 下 __stdcall
   参数个数不符还会让 ret 的栈偏移，回调次数一多（带图）就崩。 */
static DWORD CALLBACK rtf_out_cb(DWORD_PTR cookie, BYTE* buf, LONG cb, LONG* pcb) {
    (void)cookie;
    *pcb = 0;
    if (!buf || cb <= 0) return 0;

    if (s_outLen + (size_t)cb + 1 > s_outCap) {
        size_t cap = s_outCap ? s_outCap : 4096;
        while (cap < s_outLen + (size_t)cb + 1) cap *= 2;
        char* p = (char*)realloc(s_outBuf, cap);
        if (!p) return 1;                  /* 非 0 = 出错，RichEdit 中止 */
        s_outBuf = p;
        s_outCap = cap;
    }
    memcpy(s_outBuf + s_outLen, buf, (size_t)cb);
    s_outLen += (size_t)cb;
    s_outBuf[s_outLen] = '\0';
    *pcb = cb;
    return 0;                              /* 0 = NOERROR */
}

int lms_teachrich_export(HWND rich, char** rtf, int* len, char* err, int errcap) {
    if (!rtf || !len) return -1;
    if (!rich) return -1;
    *rtf = NULL;
    *len = 0;
    if (!s_ready) return -1;

    s_outBuf = NULL;
    s_outLen = 0;
    s_outCap = 0;

    EDITSTREAM es;
    ZeroMemory(&es, sizeof(es));
    es.dwCookie = 0;
    es.pfnCallback = rtf_out_cb;
    es.dwError = 0;

    /* SF_RTF | SF_UNICODE：输出的是带 \uN? 转义的 RTF，不带 \ansicpg，
       学生端不受本机代码页影响。 */
    LRESULT ok = SendMessageW(rich, EM_STREAMOUT,
                               (WPARAM)(SF_RTF | SF_UNICODE), (LPARAM)&es);
    if (!ok || es.dwError)
        LOG_WARN("lms-rich: streamout ret=%ld dwErr=%lu",
                 (long)ok, (unsigned long)es.dwError);
    if (!s_outBuf || s_outLen == 0) {
        free(s_outBuf);
        s_outBuf = NULL;
        LOG_WARN("lms-rich: export empty (streamout produced nothing)");
        if (err && errcap > 0) strcpy(err, "正文为空");
        return -2;
    }
    LOG_INFO("lms-rich: export ok, %d bytes rtf", (int)s_outLen);
    {
        /* 诊断：把 RTF 头部打进日志，确认格式控制字（\b \fs \cf）在不在流里 */
        char dump[520];
        int dn = 0;
        for (size_t i = 0; i < s_outLen && dn < (int)sizeof(dump) - 1; i++) {
            char c = s_outBuf[i];
            dump[dn++] = (c == '\r' || c == '\n') ? ' ' : c;
        }
        dump[dn] = '\0';
        LOG_INFO("lms-rich: rtf head: %s", dump);
    }
    if (s_outLen > LMS_MAX_RTF) {
        free(s_outBuf);
        s_outBuf = NULL;
        if (err && errcap > 0) strcpy(err, "内容过长，请精简后再发");
        return -3;
    }
    *rtf = s_outBuf;
    *len = (int)s_outLen;
    return 0;
}
