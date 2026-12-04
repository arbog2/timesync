#define UNICODE
#define _UNICODE

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "lms_notify.h"
#include "lms_agent.h"
#include "lms_rich.h"
#include <commctrl.h>
#include <richedit.h>
#include "lms_img.h"
#include "lms_net.h"
#include "util.h"

#define IDC_CARD_TITLE  3001
#define IDC_CARD_BODY   3002
#define IDC_CARD_FOOT   3003
#define IDC_CARD_BTN    3004
#define IDC_CK_TITLE    3011
#define IDC_CK_CLS      3012
#define IDC_CK_NAME     3013
#define IDC_CK_SID      3014
#define IDC_CK_HINT     3015
#define IDC_CK_BTN      3016

#define MSG_CARD_W      400
#define MSG_CARD_H      224
#define CK_CARD_W       440
#define CK_CARD_H       300

static HWND s_main;
static HINSTANCE s_hInst;
static config_t* s_cfg;

static HFONT s_fTitle;
static HFONT s_fBody;
static HFONT s_fBig;
static HBRUSH s_brWhite;
static HBRUSH s_brAccent;
static HBRUSH s_brDim;
static HPEN   s_penBorder;
static HPEN   s_penAccent;

static HWND s_layer;
static HWND s_card;
static int   s_cardH = MSG_CARD_H;
static unsigned s_msgId;
static unsigned s_msgSession;   /* 教师端会话号，与 id 一起唯一定位一条消息 */
static bool s_msgNeedAck;

static HWND s_ckLayer;
static HWND s_ckCard;
static bool s_ckActive;
static bool s_ckSubmitted;
static bool s_ckDone;
static DWORD s_ckDeadline;

static lms_ui_msg_t s_queue[8];
static int s_qn;
static lms_ui_msg_t s_current;
static bool s_hasCurrent;

/* 常驻消息卡片：和一次消息各占一个窗口，互不影响。
   一直显示到老师撤回（MSG_CLEAR），没有确认按钮、没有关闭按钮。 */
static HWND s_pin;
static bool s_pinActive;
static unsigned s_pinId;
static unsigned s_pinSession;
static int  s_pinH = MSG_CARD_H;   /* 常驻卡片按正文长度长高，位置要让位 */

static void u2w(const char* s, WCHAR* out, int cap) {
    out[0] = L'\0';
    if (!s || cap <= 0) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
    out[cap - 1] = L'\0';
}

static void ensure_objects(void) {
    if (s_brWhite) return;
    int dpi = GetDeviceCaps(GetDC(NULL), LOGPIXELSY);
    s_fTitle = CreateFontW(-MulDiv(12, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    s_fBody = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    s_fBig = CreateFontW(-MulDiv(17, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    s_brWhite  = CreateSolidBrush(RGB(255, 255, 255));
    s_brAccent = CreateSolidBrush(RGB(37, 99, 235));
    s_brDim    = CreateSolidBrush(RGB(15, 23, 42));
    s_penBorder = CreatePen(PS_SOLID, 1, RGB(209, 213, 219));
    s_penAccent = CreatePen(PS_SOLID, 4, RGB(37, 99, 235));
}

static void paint_card(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    FillRect(dc, &rc, s_brWhite);

    HPEN oldPen = (HPEN)SelectObject(dc, s_penBorder);
    HBRUSH oldBr = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, 0, 0, rc.right, rc.bottom);

    RECT accent = { 0, 0, rc.right, 4 };
    FillRect(dc, &accent, s_brAccent);

    SelectObject(dc, oldBr);
    SelectObject(dc, oldPen);
    EndPaint(hwnd, &ps);
}

/* ------------------------------------------------------------------ */
/* 遮罩层：捕获所有点击，让学生除了卡片上的按钮按不了别处               */
/* ------------------------------------------------------------------ */

static LRESULT CALLBACK LayerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, s_brDim);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {
            /* 500ms 重新置顶一次：别的程序也可能抢 topmost，
               不抢回来学生就能点到下面。置顶后再把卡片抬到最前。 */
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            HWND card = s_ckActive ? s_ckCard : s_card;
            if (card)
                SetWindowPos(card, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

            if (s_ckActive && !s_ckDone && GetTickCount() > s_ckDeadline) {
                /* 教师端崩溃/断线时的兜底：到点自动解锁，不能把学生永远锁在
                   签到页上。教师端恢复后会看到缺勤。 */
                LOG_WARN("lms-ui: checkin deadline reached, auto unlock");
                lms_ui_handle(NULL);
            }
        }
        return 0;
    case WM_CLOSE:
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_CLOSE) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_SYSKEYDOWN:
    case WM_KEYDOWN:
        return 0;   /* 吞掉 Alt+F4 / Esc / 回车 */
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ------------------------------------------------------------------ */
/* 消息卡片                                                            */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* 富文本正文与图片区                                                  */
/* ------------------------------------------------------------------ */

#define IDC_CARD_IMG   3005

static HMODULE s_richDll;

/* RichEdit 的窗口类：Vista 起的系统自带 Msftedit.dll。
   跟教师端用同一个类，RTF 才不会在两端跑出两种排版。 */
#define RICH_CLASS L"RICHEDIT50W"

static bool rich_ok(void) {
    if (s_richDll) return true;
    s_richDll = LoadLibraryW(L"Msftedit.dll");
    return s_richDll != NULL;
}

/* EM_STREAMIN 的输入回调：把 RTF 内容分段喂给控件。
   cookie 只有 32 位存不下指针，源缓冲放全局变量。
   回调是 4 个参数，pcb 必须回填本次读入的字节数——不填 RichEdit 认为读到
   0 字节，整段 RTF 进不去，卡片上就是空白。 */
static char*   s_rtfSrc;
static size_t  s_rtfSrcLen;
static size_t  s_rtfSrcOff;

static DWORD CALLBACK rtf_in_cb(DWORD_PTR cookie, BYTE* buf, LONG cb, LONG* pcb) {
    (void)cookie;
    *pcb = 0;
    if (!buf || cb <= 0 || !s_rtfSrc) return 0;
    size_t left = s_rtfSrcLen - s_rtfSrcOff;
    if (left == 0) return 0;           /* 读完了，pcb=0 表示流结束 */
    size_t n = (left < (size_t)cb) ? left : (size_t)cb;
    memcpy(buf, s_rtfSrc + s_rtfSrcOff, n);
    s_rtfSrcOff += n;
    *pcb = (LONG)n;
    return 0;                          /* 0 = NOERROR */
}

static HWND rich_body_create(HWND parent, int id, int x, int y, int w, int h) {
    if (!rich_ok()) return NULL;
    HWND r = CreateWindowExW(WS_EX_CLIENTEDGE, RICH_CLASS, L"",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE,
                             x, y, w, h, parent, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    if (!r) return NULL;
    SendMessageW(r, EM_SETBKGNDCOLOR, 0, (LPARAM)RGB(255, 255, 255));
    SendMessageW(r, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 4);
    /* RichEdit 默认不插入 OLE 对象（ECOOBJECT 没开），粘进来的 Word 内容
       只会变成纯文本和 RTF 格式，不用再额外关。 */
    SendMessageW(r, EM_SETUNDOLIMIT, 0, 0);
    return r;
}

static bool rich_load_rtf(HWND h, const char* rtf, int len) {
    if (!h || !rtf || len <= 0) return false;
    s_rtfSrc = (char*)rtf;
    s_rtfSrcLen = (size_t)len;
    s_rtfSrcOff = 0;

    EDITSTREAM es;
    ZeroMemory(&es, sizeof(es));
    es.dwCookie = 0;
    es.pfnCallback = rtf_in_cb;
    es.dwError = 0;
    SendMessageW(h, EM_STREAMIN, (WPARAM)(SF_RTF | SF_UNICODE), (LPARAM)&es);
    if (es.dwError)
        LOG_WARN("lms-ui: streamin failed, dwError=%lu, rtf=%d bytes",
                 (unsigned long)es.dwError, len);

    s_rtfSrc = NULL;
    s_rtfSrcLen = 0;
    s_rtfSrcOff = 0;
    return es.dwError == 0;
}

/* 图片区：每行 3 张，缩略图 88x64 */
#define IMG_COLS   3
#define IMG_TH_W   88
#define IMG_TH_H   64
#define IMG_GAP    6

static int rich_img_rows(const lms_rich_payload_t* p) {
    if (!p || p->img_n <= 0) return 0;
    return (p->img_n + IMG_COLS - 1) / IMG_COLS;
}

static int rich_img_height(const lms_rich_payload_t* p) {
    int rows = rich_img_rows(p);
    if (rows <= 0) return 0;
    return rows * (IMG_TH_H + IMG_GAP) + IMG_GAP;
}

/* 图片区控件：自绘缩略图 */
typedef struct {
    lms_rich_payload_t* pay;
} imgbar_ctx_t;

static LRESULT CALLBACK ImgBarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                    UINT_PTR id, DWORD_PTR ref) {
    if (msg == WM_PAINT) {
        imgbar_ctx_t* c = (imgbar_ctx_t*)ref;
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(RGB(248, 250, 252));
        FillRect(dc, &rc, br);
        DeleteObject(br);

        if (c && c->pay) {
            for (int i = 0; i < c->pay->img_n; i++) {
                int r = i / IMG_COLS, col = i % IMG_COLS;
                int x = IMG_GAP + col * (IMG_TH_W + IMG_GAP);
                int y = IMG_GAP + r * (IMG_TH_H + IMG_GAP);
                RECT cell = { x, y, x + IMG_TH_W, y + IMG_TH_H };
                HBRUSH w = CreateSolidBrush(RGB(255, 255, 255));
                FillRect(dc, &cell, w);
                DeleteObject(w);
                HPEN pen = CreatePen(PS_SOLID, 1, RGB(209, 213, 219));
                HGDIOBJ op = SelectObject(dc, pen);
                HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
                Rectangle(dc, cell.left, cell.top, cell.right, cell.bottom);
                SelectObject(dc, ob);
                SelectObject(dc, op);
                DeleteObject(pen);

                RECT inner = cell;
                InflateRect(&inner, -2, -2);
                lms_img_draw_thumb(dc, &c->pay->img[i], inner);
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefSubclassProc(hwnd, msg, wp, lp);
}

static HWND rich_img_create(HWND parent, int id, int x, int y, int w, int h,
                             lms_rich_payload_t* pay) {
    HWND s = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                             x, y, w, h, parent, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    if (!s) return NULL;
    imgbar_ctx_t* c = (imgbar_ctx_t*)malloc(sizeof(imgbar_ctx_t));
    if (!c) return s;
    c->pay = pay;
    SetWindowSubclass(s, ImgBarProc, 1, (DWORD_PTR)c);
    return s;
}

static void close_msg_card(void);

static void confirm_current(void) {
    if (s_hasCurrent && s_msgId) lms_agent_ack(s_msgId, s_msgSession);
    close_msg_card();
}

static LRESULT CALLBACK MsgCardProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT:
        paint_card(hwnd);
        return 0;
    case WM_CTLCOLORSTATIC:
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)s_brWhite;
    case WM_COMMAND:
        if (hwnd == s_card && LOWORD(wp) == IDC_CARD_BTN) { confirm_current(); return 0; }
        return 0;
    case WM_TIMER:
        /* 只有一次消息的卡片会设这个定时器；常驻卡片复用同一个窗口类，
           必须按句柄区分，否则误触发会把常驻卡片当成一次消息关掉。 */
        if (hwnd == s_card && wp == 1) { close_msg_card(); }
        return 0;
    case WM_CLOSE:
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_CLOSE) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_KEYDOWN:
        if (hwnd == s_card && wp == VK_RETURN) confirm_current();
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void show_next_msg(void);

static void close_msg_card(void) {
    if (s_card) { DestroyWindow(s_card); s_card = NULL; }
    if (s_layer) { DestroyWindow(s_layer); s_layer = NULL; }
    s_hasCurrent = false;
    s_msgId = 0;
    s_msgSession = 0;
    s_msgNeedAck = false;
    show_next_msg();
}

/* 一次消息卡片的纵向位置：有常驻卡片时往上让一格，别叠在一起。 */
static int msg_card_top(void) {
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int y = work.bottom - s_cardH - 16;
    if (s_pinActive) y -= s_pinH + 8;
    if (y < work.top) y = work.top;
    return y;
}

static void close_pin(void) {
    if (s_pin) { DestroyWindow(s_pin); s_pin = NULL; }
    s_pinActive = false;
    s_pinId = 0;
    s_pinSession = 0;
}

/* 常驻消息：右下角置顶，不铺遮罩、不抢焦点、不自动关闭。
   新的一条直接替换旧的——教室里同时只该有一条常驻通知。 */
static void show_pin(lms_ui_msg_t* m) {
    ensure_objects();
    close_pin();

    WCHAR wt[LMS_MAX_TITLE + 8], wb[LMS_MAX_BODY + 8];
    u2w(m->title[0] ? m->title : "教师消息", wt, (int)(sizeof(wt) / sizeof(wt[0])));
    u2w(m->body, wb, (int)(sizeof(wb) / sizeof(wb[0])));

    lms_rich_payload_t* pay = (lms_rich_payload_t*)m->rich;
    int imgH = rich_img_height(pay);

    /* 常驻消息要一直挂着，正文不能像一次消息那样被裁掉：
       先按可用宽度量出需要多高，再把卡片拉长（上限 400px）。
       富文本正文高度固定（多出来的在 RichEdit 里滚动），下面再接图片区。 */
    int bodyW = MSG_CARD_W - 40;
    int bodyH = 0;
    if (pay) {
        bodyH = 140;
    } else {
        HDC dc = GetDC(NULL);
        HGDIOBJ of = SelectObject(dc, s_fBody);
        RECT rc = { 0, 0, bodyW, 0 };
        DrawTextW(dc, wb, -1, &rc, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, of);
        ReleaseDC(NULL, dc);
        bodyH = rc.bottom - rc.top;
    }
    if (bodyH < 40) bodyH = 40;
    if (bodyH > 400) bodyH = 400;

    int cardH = 48 + bodyH + imgH + 44;      /* 标题区 + 正文 + 图片 + 页脚 */
    s_pinH = cardH;

    s_pinActive = true;
    s_pinId = m->id;
    s_pinSession = m->session;

    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.right - MSG_CARD_W - 16;
    int y = work.bottom - cardH - 16;
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;

    s_pin = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            L"LMSNotifyCard", L"", WS_POPUP,
                            x, y, MSG_CARD_W, cardH,
                            NULL, NULL, s_hInst, NULL);
    if (!s_pin) { s_pinActive = false; s_pinH = MSG_CARD_H; return; }

    HWND hTitle = CreateWindowExW(0, L"STATIC", wt,
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        20, 16, bodyW, 26, s_pin, (HMENU)(INT_PTR)IDC_CARD_TITLE, s_hInst, NULL);
    HWND hBody;
    if (pay) {
        hBody = rich_body_create(s_pin, IDC_CARD_BODY, 20, 48, bodyW, bodyH);
        if (hBody) {
            SendMessageW(hBody, WM_SETFONT, (WPARAM)s_fBody, TRUE);
            rich_load_rtf(hBody, pay->rtf, pay->rtf_len);
        }
    } else {
        hBody = CreateWindowExW(0, L"STATIC", wb,
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            20, 48, bodyW, bodyH, s_pin, (HMENU)(INT_PTR)IDC_CARD_BODY, s_hInst, NULL);
    }
    if (pay && imgH > 0)
        rich_img_create(s_pin, IDC_CARD_IMG, 20, 48 + bodyH + 4, bodyW, imgH, pay);
    HWND hFoot = CreateWindowExW(0, L"STATIC", L"来自教师机 · 常驻消息",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        20, cardH - 36, 300, 20, s_pin, (HMENU)(INT_PTR)IDC_CARD_FOOT, s_hInst, NULL);

    SendMessageW(hTitle, WM_SETFONT, (WPARAM)s_fTitle, TRUE);
    SendMessageW(hBody, WM_SETFONT, (WPARAM)s_fBody, TRUE);
    SendMessageW(hFoot, WM_SETFONT, (WPARAM)s_fBody, TRUE);

    ShowWindow(s_pin, SW_SHOWNOACTIVATE);
    SetWindowPos(s_pin, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    /* 一次消息正显示着就往上一格，别被常驻卡片盖住 */
    if (s_card) {
        RECT rc;
        GetWindowRect(s_card, &rc);
        int ny = msg_card_top();
        if (rc.top != ny)
            SetWindowPos(s_card, HWND_TOPMOST, rc.left, ny, 0, 0,
                         SWP_NOSIZE | SWP_NOACTIVATE);
    }
    LOG_INFO("lms-ui: pinned message %u/%u shown (%dx%d)",
             m->session, m->id, MSG_CARD_W, cardH);
}

static HWND create_layer(bool dim) {    int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (w <= 0) w = GetSystemMetrics(SM_CXSCREEN);
    if (h <= 0) h = GetSystemMetrics(SM_CYSCREEN);

    HWND hw = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
                              L"LMSBlockLayer", L"", WS_POPUP,
                              x, y, w, h, NULL, NULL, s_hInst, NULL);
    if (!hw) return NULL;
    SetLayeredWindowAttributes(hw, 0, dim ? 150 : 1, LWA_ALPHA);
    ShowWindow(hw, SW_SHOW);
    SetTimer(hw, 1, 500, NULL);
    return hw;
}

static void show_message(lms_ui_msg_t* m) {
    ensure_objects();
    s_current = *m;
    s_hasCurrent = true;
    s_msgId = m->id;
    s_msgSession = m->session;
    s_msgNeedAck = m->need_ack != 0;

    lms_rich_payload_t* pay = (lms_rich_payload_t*)m->rich;
    int imgH = rich_img_height(pay);
    int bodyH = pay ? 140 : 104;
    s_cardH = MSG_CARD_H + imgH;

    /* 只有"需要确认"的消息才铺全屏遮罩；普通通知不该挡住学生操作 */
    if (s_msgNeedAck) s_layer = create_layer(false);

    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.right - MSG_CARD_W - 16;
    int y = msg_card_top();
    if (x < work.left) x = work.left;

    s_card = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                             L"LMSNotifyCard", L"", WS_POPUP,
                             x, y, MSG_CARD_W, s_cardH,
                             NULL, NULL, s_hInst, NULL);
    if (!s_card) { close_msg_card(); return; }

    WCHAR wt[LMS_MAX_TITLE + 8], wb[LMS_MAX_BODY + 8], wf[128];
    u2w(s_current.title[0] ? s_current.title : "教师消息", wt, (int)(sizeof(wt) / sizeof(wt[0])));
    u2w(s_current.body, wb, (int)(sizeof(wb) / sizeof(wb[0])));

    SYSTEMTIME st;
    GetLocalTime(&st);
    _snwprintf(wf, 128, L"来自教师机 · %02d:%02d", st.wHour, st.wMinute);
    wf[127] = L'\0';

    HWND hTitle = CreateWindowExW(0, L"STATIC", wt,
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        20, 16, MSG_CARD_W - 40, 26, s_card, (HMENU)(INT_PTR)IDC_CARD_TITLE, s_hInst, NULL);
    HWND hBody;
    if (pay) {
        hBody = rich_body_create(s_card, IDC_CARD_BODY, 20, 48, MSG_CARD_W - 40, bodyH);
        if (hBody) {
            SendMessageW(hBody, WM_SETFONT, (WPARAM)s_fBody, TRUE);
            rich_load_rtf(hBody, pay->rtf, pay->rtf_len);
        }
    } else {
        hBody = CreateWindowExW(0, L"STATIC", wb,
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            20, 48, MSG_CARD_W - 40, bodyH, s_card, (HMENU)(INT_PTR)IDC_CARD_BODY, s_hInst, NULL);
    }
    if (pay && imgH > 0)
        rich_img_create(s_card, IDC_CARD_IMG, 20, 48 + bodyH + 4, MSG_CARD_W - 40, imgH, pay);
    HWND hFoot = CreateWindowExW(0, L"STATIC", wf,
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        20, s_cardH - 46, 240, 20, s_card, (HMENU)(INT_PTR)IDC_CARD_FOOT, s_hInst, NULL);

    SendMessageW(hTitle, WM_SETFONT, (WPARAM)s_fTitle, TRUE);
    SendMessageW(hBody, WM_SETFONT, (WPARAM)s_fBody, TRUE);
    SendMessageW(hFoot, WM_SETFONT, (WPARAM)s_fBody, TRUE);

    if (s_msgNeedAck) {
        HWND btn = CreateWindowExW(0, L"BUTTON", L"确  认",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            MSG_CARD_W - 116, s_cardH - 54, 96, 30,
            s_card, (HMENU)(INT_PTR)IDC_CARD_BTN, s_hInst, NULL);
        SendMessageW(btn, WM_SETFONT, (WPARAM)s_fBody, TRUE);
    } else {
        /* 普通通知不阻断，6 秒后自己消失 */
        SetTimer(s_card, 1, 6000, NULL);
    }

    ShowWindow(s_card, SW_SHOW);
    SetForegroundWindow(s_card);
    SetWindowPos(s_card, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void show_next_msg(void) {
    if (s_ckActive || s_hasCurrent || s_qn <= 0) return;
    lms_ui_msg_t m = s_queue[0];
    for (int i = 1; i < s_qn; i++) s_queue[i - 1] = s_queue[i];
    s_qn--;
    show_message(&m);
}

/* ------------------------------------------------------------------ */
/* 签到锁屏                                                            */
/* ------------------------------------------------------------------ */

static void close_checkin(void);

static LRESULT CALLBACK CkCardProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT:
        paint_card(hwnd);
        return 0;
    case WM_CTLCOLORSTATIC:
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)s_brWhite;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_CK_BTN) {
            if (s_ckSubmitted || s_ckDone) return 0;
            s_ckSubmitted = true;
            EnableWindow(GetDlgItem(hwnd, IDC_CK_BTN), FALSE);
            SetWindowTextW(GetDlgItem(hwnd, IDC_CK_BTN), L"提交中…");
            SetWindowTextW(GetDlgItem(hwnd, IDC_CK_HINT), L"正在等待老师确认…");
            lms_agent_checkin_req();
            SetTimer(hwnd, 1, 10000, NULL);
            return 0;
        }
        return 0;
    case WM_TIMER:
        if (wp == 1) {
            KillTimer(hwnd, 1);
            if (s_ckActive && !s_ckDone) {
                s_ckSubmitted = false;
                EnableWindow(GetDlgItem(hwnd, IDC_CK_BTN), TRUE);
                SetWindowTextW(GetDlgItem(hwnd, IDC_CK_BTN), L"重新签到");
                SetWindowTextW(GetDlgItem(hwnd, IDC_CK_HINT), L"老师端没有响应，请重试或联系老师");
            }
        } else if (wp == 2) {
            KillTimer(hwnd, 2);
            close_checkin();
        }
        return 0;
    case WM_CLOSE:
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_CLOSE) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_KEYDOWN:
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void close_checkin(void) {
    if (s_ckCard) { DestroyWindow(s_ckCard); s_ckCard = NULL; }
    if (s_ckLayer) { DestroyWindow(s_ckLayer); s_ckLayer = NULL; }
    s_ckActive = false;
    s_ckSubmitted = false;
    s_ckDone = false;
    s_ckDeadline = 0;
    show_next_msg();
}

static void start_checkin(lms_ui_msg_t* m) {
    ensure_objects();

    /* 签到优先于消息：正在显示的消息退回队列，签完再弹 */
    if (s_hasCurrent) {
        if (s_qn < 8) s_queue[s_qn++] = s_current;
        if (s_card) { DestroyWindow(s_card); s_card = NULL; }
        if (s_layer) { DestroyWindow(s_layer); s_layer = NULL; }
        s_hasCurrent = false;
    }
    if (s_card) { DestroyWindow(s_card); s_card = NULL; }
    if (s_layer) { DestroyWindow(s_layer); s_layer = NULL; }

    s_ckActive = true;
    s_ckSubmitted = false;
    s_ckDone = false;
    s_ckDeadline = GetTickCount() + (DWORD)(m->deadline_sec > 0 ? m->deadline_sec : 1200) * 1000;

    s_ckLayer = create_layer(true);

    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left + ((work.right - work.left) - CK_CARD_W) / 2;
    int y = work.top + ((work.bottom - work.top) - CK_CARD_H) / 2;

    s_ckCard = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                               L"LMSCheckinCard", L"", WS_POPUP,
                               x, y, CK_CARD_W, CK_CARD_H,
                               NULL, NULL, s_hInst, NULL);
    if (!s_ckCard) { close_checkin(); return; }

    WCHAR wcls[80], wname[80], wsid[80];
    u2w(m->cls, wcls, 80);
    u2w(m->name, wname, 80);
    u2w(m->sid, wsid, 80);

    HWND hT = CreateWindowExW(0, L"STATIC", L"课堂签到",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 22, 240, 32, s_ckCard, (HMENU)(INT_PTR)IDC_CK_TITLE, s_hInst, NULL);
    SendMessageW(hT, WM_SETFONT, (WPARAM)s_fBig, TRUE);

    WCHAR wtxt[256];
    _snwprintf(wtxt, 256, L"班级：%s", wcls);
    wtxt[255] = 0;
    HWND h1 = CreateWindowExW(0, L"STATIC", wtxt, WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 78, 380, 26, s_ckCard, (HMENU)(INT_PTR)IDC_CK_CLS, s_hInst, NULL);
    SendMessageW(h1, WM_SETFONT, (WPARAM)s_fTitle, TRUE);

    _snwprintf(wtxt, 256, L"姓名：%s", wname);
    wtxt[255] = 0;
    HWND h2 = CreateWindowExW(0, L"STATIC", wtxt, WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 112, 380, 26, s_ckCard, (HMENU)(INT_PTR)IDC_CK_NAME, s_hInst, NULL);
    SendMessageW(h2, WM_SETFONT, (WPARAM)s_fTitle, TRUE);

    _snwprintf(wtxt, 256, L"学号：%s", wsid);
    wtxt[255] = 0;
    HWND h3 = CreateWindowExW(0, L"STATIC", wtxt, WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 146, 380, 26, s_ckCard, (HMENU)(INT_PTR)IDC_CK_SID, s_hInst, NULL);
    SendMessageW(h3, WM_SETFONT, (WPARAM)s_fTitle, TRUE);

    HWND hHint = CreateWindowExW(0, L"STATIC", L"签到完成后才能继续操作",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 186, 380, 22, s_ckCard, (HMENU)(INT_PTR)IDC_CK_HINT, s_hInst, NULL);
    SendMessageW(hHint, WM_SETFONT, (WPARAM)s_fBody, TRUE);

    HWND btn = CreateWindowExW(0, L"BUTTON", L"签  到",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        28, 226, 160, 44, s_ckCard, (HMENU)(INT_PTR)IDC_CK_BTN, s_hInst, NULL);
    SendMessageW(btn, WM_SETFONT, (WPARAM)s_fTitle, TRUE);

    ShowWindow(s_ckCard, SW_SHOW);
    SetForegroundWindow(s_ckCard);
    SetWindowPos(s_ckCard, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

/* ------------------------------------------------------------------ */
/* 对外                                                                */
/* ------------------------------------------------------------------ */

void lms_ui_init(HWND main, config_t* cfg, HINSTANCE hInst) {
    s_main = main;
    s_cfg = cfg;
    s_hInst = hInst;
    ensure_objects();

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = LayerProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSBlockLayer";
    wc.hbrBackground = NULL;
    RegisterClassW(&wc);

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = MsgCardProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSNotifyCard";
    RegisterClassW(&wc);

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = CkCardProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSCheckinCard";
    RegisterClassW(&wc);

    /* 签到中重启：把锁屏卡片摆回来。
       教师端在学生重连后也会补发 CHECKIN_START，但那只覆盖"还没签到"的机器；
       本机按落盘状态先恢复一次，断网/教师端没来得及补发时也不至于能随便用机器。
       教师端补齐后会再发一条，start_checkin 会先关掉旧卡片，不会叠两层。 */
    {
        char rcls[32] = "", rname[32] = "", rsid[32] = "";
        int remain = 0;
        if (lms_agent_checkin_state(rcls, sizeof(rcls), rname, sizeof(rname),
                                    rsid, sizeof(rsid), &remain)) {
            lms_ui_msg_t m;
            ZeroMemory(&m, sizeof(m));
            m.kind = LMS_UI_CHECKIN_START;
            strncpy(m.cls, rcls, sizeof(m.cls) - 1);
            strncpy(m.name, rname, sizeof(m.name) - 1);
            strncpy(m.sid, rsid, sizeof(m.sid) - 1);
            m.deadline_sec = remain;
            start_checkin(&m);
            LOG_INFO("lms-ui: checkin card restored (%d s left)", remain);
        }
    }
}

void lms_ui_handle(lms_ui_msg_t* m) {
    if (!m) {
        /* 签到超时的内部调用 */
        if (s_ckActive) close_checkin();
        return;
    }

    switch (m->kind) {
    case LMS_UI_MSG:
        /* 重连补发会再送一遍同一条消息。卡片还挂着（或已排队）就不能再弹，
           否则网络抖一下学生屏上会多出一张一样的卡。 */
        if (s_hasCurrent && m->id && m->id == s_msgId &&
            (!m->session || m->session == s_msgSession))
            break;
        {
            bool dup = false;
            for (int i = 0; i < s_qn; i++)
                if (s_queue[i].id == m->id && s_queue[i].session == m->session) { dup = true; break; }
            if (dup) break;
        }

        if (s_ckActive || s_hasCurrent) {
            if (s_qn < 8) s_queue[s_qn++] = *m;
            else LOG_WARN("lms-ui: message queue full, dropping");
        } else {
            show_message(m);
        }
        break;

    case LMS_UI_MSG_PIN:
        /* 常驻消息不排队、不参与一次消息的队列：它要立刻显示 */
        show_pin(m);
        break;

    case LMS_UI_MSG_CLEAR: {
        unsigned id = (unsigned)lms_msg_get_int(m->data, "id", 0);
        /* 教师端会话号：老教师端不带，按 0 处理；带了就要求完全一致，
           否则教师端重启后同 id 的旧卡片会被新撤回误关。 */
        unsigned cs = (unsigned)lms_msg_get_int(m->data, "s", 0);
        bool hit = false;

        if (s_hasCurrent && id && id == s_msgId && (!cs || cs == s_msgSession)) {
            /* 先回执再关：close_msg_card 会清掉 id/session */
            lms_agent_ack_state(id, s_msgSession, "revoked");
            close_msg_card();
            hit = true;
        }
        /* 常驻卡片：老师撤回了就撤掉，同样先回执 */
        if (s_pinActive && id && id == s_pinId && (!cs || cs == s_pinSession)) {
            lms_agent_ack_state(id, s_pinSession, "revoked");
            close_pin();
            hit = true;
        }
        /* 还排在队列里没显示的同一条也要撤掉：否则签完到会再弹一张
           早就被收回的旧卡片。 */
        if (id) {
            int w = 0;
            for (int r = 0; r < s_qn; r++) {
                bool same = s_queue[r].kind == LMS_UI_MSG && s_queue[r].id == id &&
                            (!cs || s_queue[r].session == cs);
                if (same) {
                    lms_agent_ack_state(id, s_queue[r].session, "revoked");
                    hit = true;
                } else {
                    s_queue[w++] = s_queue[r];
                }
            }
            s_qn = w;
        }
        /* 屏上没有这条（早就自动关了 / 从来没收到）：也回一次执，
           教师端才知道"这台机器上确实不显示了"，不用等超时。 */
        if (id && !hit) lms_agent_ack_state(id, cs, "revoked");
        break;
    }

    case LMS_UI_CHECKIN_START:
        if (s_ckActive) close_checkin();
        start_checkin(m);
        break;

    case LMS_UI_CHECKIN_RESULT:
        if (s_ckActive) {
            if (m->ok) {
                s_ckDone = true;
                s_ckSubmitted = false;
                SetWindowTextW(GetDlgItem(s_ckCard, IDC_CK_BTN), L"已签到");
                EnableWindow(GetDlgItem(s_ckCard, IDC_CK_BTN), FALSE);
                SetWindowTextW(GetDlgItem(s_ckCard, IDC_CK_HINT), L"签到成功，正在解锁…");
                SetTimer(s_ckCard, 2, 1200, NULL);
            } else {
                s_ckSubmitted = false;
                EnableWindow(GetDlgItem(s_ckCard, IDC_CK_BTN), TRUE);
                SetWindowTextW(GetDlgItem(s_ckCard, IDC_CK_BTN), L"重新签到");
                WCHAR wmsg[256] = L"签到失败，请联系老师";
                if (m->body[0]) u2w(m->body, wmsg, 256);
                SetWindowTextW(GetDlgItem(s_ckCard, IDC_CK_HINT), wmsg);
            }
        }
        break;

    case LMS_UI_CHECKIN_STOP:
        if (s_ckActive) close_checkin();
        break;

    case LMS_UI_CFG_SET: {
        char err[256] = "";
        lms_agent_apply_cfg(m->data, err, sizeof(err));
        lms_agent_ack_result(LMS_T_CFG_ACK, err[0] == '\0', err);
        break;
    }

    case LMS_UI_GUARD_SET: {
        char err[256] = "";
        lms_agent_apply_guard(m->data, err, sizeof(err));
        lms_agent_ack_result(LMS_T_GUARD_ACK, err[0] == '\0', err);
        break;
    }

    default:
        break;
    }

    if (m->rich) {
        lms_rich_free((lms_rich_payload_t*)m->rich);
        m->rich = NULL;
    }
    free(m);
}

void lms_ui_shutdown(void) {
    close_pin();
    if (s_card) DestroyWindow(s_card);
    if (s_layer) DestroyWindow(s_layer);
    if (s_ckCard) DestroyWindow(s_ckCard);
    if (s_ckLayer) DestroyWindow(s_ckLayer);
    s_card = s_layer = s_ckCard = s_ckLayer = NULL;
    s_qn = 0;
    s_hasCurrent = false;
    s_ckActive = false;

    if (s_fTitle) DeleteObject(s_fTitle);
    if (s_fBody) DeleteObject(s_fBody);
    if (s_fBig) DeleteObject(s_fBig);
    if (s_brWhite) DeleteObject(s_brWhite);
    if (s_brAccent) DeleteObject(s_brAccent);
    if (s_brDim) DeleteObject(s_brDim);
    if (s_penBorder) DeleteObject(s_penBorder);
    if (s_penAccent) DeleteObject(s_penAccent);
    s_fTitle = s_fBody = s_fBig = NULL;
    s_brWhite = s_brAccent = s_brDim = NULL;
    s_penBorder = s_penAccent = NULL;
}
