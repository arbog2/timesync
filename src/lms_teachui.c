#define UNICODE
#define _UNICODE

#include <winsock2.h>
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "lms_teachui.h"
#include "lms_teacher.h"
#include "lms_update.h"
#include "version.h"
#include "lms_net.h"
#include "lms_proto.h"
#include "lms_roster.h"
#include "resource.h"
#include "util.h"
#include "ntpserver.h"

#define WM_LMS_TIMESRC_DONE (WM_APP + 120)

#define IDC_CFG_TIME      4001
#define IDC_CFG_WM        4002
#define IDC_CFG_NL        4003
#define IDC_CFG_GUARD     4004
#define IDC_CFG_SERVER    4005
#define IDC_CFG_PORT      4006
#define IDC_CFG_INTERVAL  4007
#define IDC_CFG_RETRY     4008
#define IDC_CFG_TIMEOUT   4009
#define IDC_CFG_MAXOFF    4010
#define IDC_CFG_MINOFF    4011
#define IDC_CFG_FORCE     4012
#define IDC_CFG_SYNCSTART 4013
#define IDC_CFG_LARGE     4014
#define IDC_CFG_WMEN      4015
#define IDC_CFG_WMTEXT    4016
#define IDC_CFG_WMSIZE    4017
#define IDC_CFG_WMOP      4018
#define IDC_CFG_NLEN      4019
#define IDC_CFG_NLUI      4020
#define IDC_CFG_NLRE      4021
#define IDC_CFG_GEN       4022
#define IDC_CFG_GINT      4023
#define IDC_CFG_KEEP      4024
#define IDC_CFG_BLOCK     4025
#define IDC_CFG_SEND_SEL  4030
#define IDC_CFG_SEND_ALL  4031
#define IDC_CFG_CLOSE     4032
#define IDC_CFG_STATUS    4033

#define IDC_LOC_STUDENT   4101
#define IDC_LOC_TEACHER   4102
#define IDC_LOC_HOST      4103
#define IDC_LOC_PORT      4104
#define IDC_LOC_TOKEN     4105
#define IDC_LOC_HB        4106
#define IDC_LOC_SAVE      4107
#define IDC_LOC_CANCEL    4108

/* ------------------------------------------------------------------ */
/* 视觉规范：扁平化，纯色，统一间距与字号                              */
/* ------------------------------------------------------------------ */

#define CLR_BG          RGB(0xF2, 0xF3, 0xF5)
#define CLR_SURFACE     RGB(0xFF, 0xFF, 0xFF)
#define CLR_SOFT        RGB(0xF7, 0xF8, 0xFA)
#define CLR_HOVER       RGB(0xF2, 0xF4, 0xF7)
#define CLR_PRESS       RGB(0xE9, 0xED, 0xF2)
#define CLR_BORDER      RGB(0xE5, 0xE6, 0xEB)
#define CLR_INPUT       RGB(0xD0, 0xD5, 0xDD)
#define CLR_TEXT        RGB(0x1D, 0x21, 0x29)
#define CLR_TEXT_2      RGB(0x4E, 0x59, 0x69)
#define CLR_TEXT_3      RGB(0x86, 0x90, 0x9C)
#define CLR_TEXT_OFF    RGB(0xA0, 0xA8, 0xB4)
#define CLR_PRIMARY     RGB(0x16, 0x77, 0xFF)
#define CLR_PRIMARY_H   RGB(0x40, 0x96, 0xFF)
#define CLR_PRIMARY_D   RGB(0x09, 0x58, 0xD9)
#define CLR_PRIMARY_BG  RGB(0xE8, 0xF1, 0xFF)
#define CLR_FOCUS       RGB(0xA9, 0xC9, 0xFF)
#define CLR_DANGER      RGB(0xF5, 0x3F, 0x3F)
#define CLR_DANGER_BG   RGB(0xFF, 0xF1, 0xF0)
#define CLR_DANGER_BD   RGB(0xFF, 0xD6, 0xD6)
#define CLR_SUCCESS     RGB(0x00, 0xB4, 0x2A)

enum { BTN_SECONDARY = 0, BTN_PRIMARY = 1, BTN_DANGER = 2 };

static const int k_attColW[10] = { 58, 110, 116, 66, 72, 88, 58, 50, 74, 62 };
static const int k_stuColW[5]  = { 140, 120, 120, 140, 100 };


static HWND s_hwnd;
static HWND s_list;
static HWND s_stat;
static int   s_msgGroup = -1;
static HWND s_msgStat;
static int   s_attGroup = -1;
static HWND s_attStat;
static HWND s_event;
static HWND s_cls;
static HWND s_deadline;

/* 三页签 */
static HWND s_nav;
static HWND s_pageAtt, s_pageStu, s_pageSys, s_pageUpd;
static HWND s_stuList, s_stuStat, s_stuFilter;
static lms_roster_row_t s_stu[LMS_MAX_ROSTER];
static int  s_stuN;
static char s_view_cls[32];      /* 在线列表当前只看哪个班；空 = 全部 */
static int  s_missCount;         /* 未到人数：>0 时统计行标红 */
static void attend_detail_open(void);
static void attend_export(void);
static HWND s_stuDlg;
static int  s_stuEditIdx = -1;
static lms_roster_row_t s_stuEdit;

static void students_load(void);
static void update_view_button(void);

static int   s_dpi = 96;
static HFONT s_font;          /* 9pt 正文 */
static HFONT s_fontBold;      /* 9pt 半粗 */
static HFONT s_fontTitle;     /* 10pt 卡片标题 */
static HFONT s_fontBig;       /* 11pt 页面/对话框标题 */
static HBRUSH s_bg;
static HBRUSH s_brSurface;
static HIMAGELIST s_rowHil;   /* 统一表格行高 */
static bool  s_visReady;
static void show_page(int idx);
static bool label_on_card(HWND h);
static void fit_list_columns(HWND list, const int* base, int n, int max_pct);
static LRESULT list_customdraw(LPARAM lp);
static LRESULT header_customdraw(LPARAM lp);

static config_t* s_cfg;
static char s_cfgPath[MAX_PATH];
static task_state_t* s_state;

static DWORD s_lastVer;
static HWND  s_cfgDlg;
static HWND  s_localDlg;
static bool  s_standalone;

/* ------------------------------------------------------------------ */
/* 编码 / 控件小工具                                                   */
/* ------------------------------------------------------------------ */

static void u2w(const char* s, WCHAR* out, int cap) {
    out[0] = L'\0';
    if (!s || cap <= 0) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
    out[cap - 1] = L'\0';
}

static void w2u(const WCHAR* w, char* out, int cap) {
    out[0] = '\0';
    if (!w || cap <= 0) return;
    int wl = (int)wcslen(w);
    int need = WideCharToMultiByte(CP_UTF8, 0, w, wl, NULL, 0, NULL, NULL);
    if (need <= 0) return;
    if (need < cap) {
        WideCharToMultiByte(CP_UTF8, 0, w, wl, out, cap, NULL, NULL);
        out[need] = '\0';
        return;
    }
    /* 空间不足：逐字符回退到放得下的最长前缀，保证切在完整字符边界。
       交给 -1 版本会整串失败并清空，标题/正文就静默变空（见 send_message）。 */
    for (int n = wl - 1; n > 0; n--) {
        int k = WideCharToMultiByte(CP_UTF8, 0, w, n, NULL, 0, NULL, NULL);
        if (k > 0 && k < cap) {
            WideCharToMultiByte(CP_UTF8, 0, w, n, out, cap, NULL, NULL);
            out[k] = '\0';
            return;
        }
    }
}

static void w2a_ansi(const WCHAR* w, char* out, int cap) {
    out[0] = '\0';
    if (!w || cap <= 0) return;
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}

/* ------------------------------------------------------------------ */
/* 扁平化绘制基础                                                      */
/* ------------------------------------------------------------------ */

static int S(int v) { return MulDiv(v, s_dpi, 96); }

static void fill_solid(HDC dc, const RECT* r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, r, (HBRUSH)GetStockObject(DC_BRUSH));
}

static void stroke_rect(HDC dc, int l, int t, int r, int b, COLORREF c) {
    RECT x;
    x.left = l; x.right = r;
    x.top = t; x.bottom = t + 1; fill_solid(dc, &x, c);
    x.top = b - 1; x.bottom = b; fill_solid(dc, &x, c);
    x.left = l; x.right = l + 1;
    x.top = t; x.bottom = b; fill_solid(dc, &x, c);
    x.left = r - 1; x.right = r; fill_solid(dc, &x, c);
}

static void round_rect_fill(HDC dc, const RECT* r, int radius,
                            COLORREF fill, COLORREF border) {
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, border);
    RoundRect(dc, r->left, r->top, r->right, r->bottom, radius, radius);
    SelectObject(dc, ob);
    SelectObject(dc, op);
}

static HFONT make_font(int pt, int weight) {
    return CreateFontW(-MulDiv(pt, s_dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
}

/* ------------------------------------------------------------------ */
/* 卡片：直接画在父窗口背景层，避免子窗口互相遮挡/裁切                  */
/* ------------------------------------------------------------------ */

#define MAX_CARDS 32

typedef struct {
    HWND owner;
    RECT rc;
    WCHAR title[64];
    bool used;
} ui_card_t;

static ui_card_t s_cards[MAX_CARDS];

static void card_reset(HWND owner) {
    for (int i = 0; i < MAX_CARDS; i++) {
        if (s_cards[i].used && s_cards[i].owner == owner) {
            s_cards[i].used = false;
            s_cards[i].owner = NULL;
        }
    }
}

static int card_add(HWND owner, const WCHAR* title, int x, int y, int w, int h) {
    /* 对话框反复打开会换 HWND：回收已经销毁的窗口占用的槽位。 */
    for (int i = 0; i < MAX_CARDS; i++) {
        if (s_cards[i].used && !IsWindow(s_cards[i].owner)) {
            s_cards[i].used = false;
            s_cards[i].owner = NULL;
        }
    }
    for (int i = 0; i < MAX_CARDS; i++) {
        if (s_cards[i].used) continue;
        s_cards[i].used = true;
        s_cards[i].owner = owner;
        s_cards[i].rc.left = S(x);
        s_cards[i].rc.top = S(y);
        s_cards[i].rc.right = S(x + w);
        s_cards[i].rc.bottom = S(y + h);
        s_cards[i].title[0] = L'\0';
        if (title) {
            wcsncpy(s_cards[i].title, title, 63);
            s_cards[i].title[63] = L'\0';
        }
        return i;
    }
    return -1;
}

/* 布局函数算出来的是设备像素，直接改矩形，不再二次缩放。 */
static void card_move_px(HWND owner, int idx, int l, int t, int r, int b) {
    if (idx < 0 || idx >= MAX_CARDS) return;
    if (!s_cards[idx].used || s_cards[idx].owner != owner) return;
    RECT old = s_cards[idx].rc;
    s_cards[idx].rc.left = l;
    s_cards[idx].rc.top = t;
    s_cards[idx].rc.right = r;
    s_cards[idx].rc.bottom = b;
    InvalidateRect(owner, &old, TRUE);
    InvalidateRect(owner, &s_cards[idx].rc, TRUE);
}

static void draw_one_card(HDC dc, const ui_card_t* c) {
    RECT card = c->rc;
    if (card.right <= card.left || card.bottom <= card.top) return;
    card.right -= 1;
    card.bottom -= 1;
    round_rect_fill(dc, &card, S(8), CLR_SURFACE, CLR_BORDER);

    if (c->title[0]) {
        RECT tr;
        tr.left = c->rc.left + S(16);
        tr.top = c->rc.top + S(11);
        tr.right = c->rc.right - S(16);
        tr.bottom = c->rc.top + S(35);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, CLR_TEXT);
        HGDIOBJ of = SelectObject(dc, s_fontTitle);
        DrawTextW(dc, c->title, -1, &tr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, of);
    }
}

static void paint_cards(HWND owner, HDC dc) {
    RECT rc;
    GetClientRect(owner, &rc);
    fill_solid(dc, &rc, CLR_BG);
    for (int i = 0; i < MAX_CARDS; i++) {
        if (s_cards[i].used && s_cards[i].owner == owner) draw_one_card(dc, &s_cards[i]);
    }
}

/* ------------------------------------------------------------------ */
/* 扁平复选框 / 单选框：保留 BM_SETCHECK / BM_GETCHECK 语义             */
/* ------------------------------------------------------------------ */

static void check_notify(HWND hwnd) {
    SendMessageW(GetParent(hwnd), WM_COMMAND,
                 MAKEWPARAM(GetDlgCtrlID(hwnd), BN_CLICKED), (LPARAM)hwnd);
}

static void check_set(HWND hwnd, bool on) {
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if (on && ((style & 0xF) == BS_AUTORADIOBUTTON)) {
        /* 同一父窗口的单选框互斥 */
        for (HWND s = GetWindow(GetParent(hwnd), GW_CHILD); s; s = GetWindow(s, GW_HWNDNEXT)) {
            if (s == hwnd) continue;
            WCHAR cls[32] = L"";
            GetClassNameW(s, cls, 32);
            if (wcscmp(cls, L"LMSFlatCheck") != 0) continue;
            if ((GetWindowLongPtrW(s, GWL_STYLE) & 0xF) != BS_AUTORADIOBUTTON) continue;
            SetWindowLongPtrW(s, 0, 0);
            InvalidateRect(s, NULL, FALSE);
        }
    }
    SetWindowLongPtrW(hwnd, 0, on ? 1 : 0);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void check_toggle(HWND hwnd) {
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    bool on = GetWindowLongPtrW(hwnd, 0) != 0;
    if ((style & 0xF) == BS_AUTORADIOBUTTON) check_set(hwnd, true);
    else check_set(hwnd, !on);
    check_notify(hwnd);
}

static LRESULT CALLBACK CheckProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        SetWindowLongPtrW(hwnd, 0, 0);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        fill_solid(dc, &rc, CLR_SURFACE);

        bool on = GetWindowLongPtrW(hwnd, 0) != 0;
        bool off = !IsWindowEnabled(hwnd);
        bool hot = GetPropW(hwnd, L"lmsHover") != NULL;
        bool radio = ((GetWindowLongPtrW(hwnd, GWL_STYLE) & 0xF) == BS_AUTORADIOBUTTON);

        int box = S(16);
        int bx = 0;
        int by = (rc.bottom - box) / 2;
        COLORREF bd = off ? CLR_BORDER : (on ? CLR_PRIMARY : (hot ? CLR_PRIMARY_H : CLR_INPUT));
        COLORREF fg = off ? CLR_TEXT_OFF : (on ? CLR_PRIMARY : CLR_SURFACE);

        HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
        HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, fg);
        SetDCPenColor(dc, bd);
        if (radio) {
            Ellipse(dc, bx, by, bx + box, by + box);
            if (on) {
                int d = S(6);
                RECT dot;
                dot.left = bx + (box - d) / 2;
                dot.top = by + (box - d) / 2;
                dot.right = dot.left + d;
                dot.bottom = dot.top + d;
                SetDCBrushColor(dc, CLR_SURFACE);
                SetDCPenColor(dc, CLR_SURFACE);
                Ellipse(dc, dot.left, dot.top, dot.right, dot.bottom);
            }
        } else {
            RoundRect(dc, bx, by, bx + box, by + box, S(4), S(4));
            if (on) {
                HPEN pen = CreatePen(PS_SOLID, S(2), CLR_SURFACE);
                HGDIOBJ op2 = SelectObject(dc, pen);
                MoveToEx(dc, bx + S(4), by + S(8), NULL);
                LineTo(dc, bx + S(7), by + S(11));
                LineTo(dc, bx + S(12), by + S(5));
                SelectObject(dc, op2);
                DeleteObject(pen);
            }
        }
        SelectObject(dc, ob);
        SelectObject(dc, op);

        WCHAR text[256] = L"";
        GetWindowTextW(hwnd, text, 256);
        RECT tr;
        tr.left = box + S(8);
        tr.top = 0;
        tr.right = rc.right;
        tr.bottom = rc.bottom;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, off ? CLR_TEXT_OFF : CLR_TEXT);
        HGDIOBJ of = SelectObject(dc, s_font);
        DrawTextW(dc, text, -1, &tr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, of);

        if (GetFocus() == hwnd) {
            RECT fr = rc;
            fr.right -= 1;
            fr.bottom -= 1;
            DrawFocusRect(dc, &fr);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN:
        if (!IsWindowEnabled(hwnd)) return 0;
        SetFocus(hwnd);
        SetCapture(hwnd);
        SetPropW(hwnd, L"lmsDown", (HANDLE)1);
        return 0;

    case WM_LBUTTONUP: {
        if (!IsWindowEnabled(hwnd)) return 0;
        bool down = GetPropW(hwnd, L"lmsDown") != NULL;
        RemovePropW(hwnd, L"lmsDown");
        ReleaseCapture();
        if (down) {
            RECT rc;
            POINT pt;
            GetClientRect(hwnd, &rc);
            pt.x = (short)LOWORD(lp);
            pt.y = (short)HIWORD(lp);
            if (PtInRect(&rc, pt)) check_toggle(hwnd);
        }
        return 0;
    }

    case WM_MOUSEMOVE:
        if (!GetPropW(hwnd, L"lmsHover")) {
            SetPropW(hwnd, L"lmsHover", (HANDLE)1);
            TRACKMOUSEEVENT tme;
            ZeroMemory(&tme, sizeof(tme));
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_MOUSELEAVE:
        RemovePropW(hwnd, L"lmsHover");
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_SPACE) {
            check_toggle(hwnd);
            return 0;
        }
        break;

    case WM_GETDLGCODE:
        return DLGC_BUTTON | DLGC_WANTCHARS;

    case BM_SETCHECK:
        check_set(hwnd, wp == BST_CHECKED);
        return 0;

    case BM_GETCHECK:
        return GetWindowLongPtrW(hwnd, 0) ? BST_CHECKED : BST_UNCHECKED;

    case BM_CLICK:
        check_toggle(hwnd);
        return 0;

    case WM_ENABLE:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(hwnd, NULL, FALSE);
        break;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* 扁平按钮：自绘 + 悬停态                                             */
/* ------------------------------------------------------------------ */

static int btn_kind(HWND h) {
    return (int)(INT_PTR)GetPropW(h, L"lmsKind");
}

static void draw_button(const DRAWITEMSTRUCT* d) {
    HDC dc = d->hDC;
    RECT rc = d->rcItem;
    bool dis = (d->itemState & ODS_DISABLED) != 0;
    bool press = (d->itemState & ODS_SELECTED) != 0;
    bool focus = (d->itemState & ODS_FOCUS) != 0;
    bool hot = GetPropW(d->hwndItem, L"lmsHover") != NULL;
    bool alert = GetPropW(d->hwndItem, L"lmsAlert") != NULL;
    int kind = btn_kind(d->hwndItem);

    COLORREF bg = CLR_SURFACE, bd = CLR_INPUT, fg = CLR_TEXT;
    if (dis) {
        bg = CLR_SOFT;
        bd = CLR_BORDER;
        fg = CLR_TEXT_OFF;
    } else if (kind == BTN_PRIMARY) {
        bg = press ? CLR_PRIMARY_D : (hot ? CLR_PRIMARY_H : CLR_PRIMARY);
        bd = bg;
        fg = CLR_SURFACE;
    } else if (kind == BTN_DANGER || alert) {
        bg = press ? CLR_DANGER_BG : (hot ? CLR_DANGER_BG : CLR_SURFACE);
        bd = CLR_DANGER_BD;
        fg = CLR_DANGER;
    } else {
        bg = press ? CLR_PRESS : (hot ? CLR_HOVER : CLR_SURFACE);
        bd = hot ? CLR_PRIMARY_H : CLR_INPUT;
        fg = CLR_TEXT;
    }

    fill_solid(dc, &rc, label_on_card(d->hwndItem) ? CLR_SURFACE : CLR_BG);
    RECT body = rc;
    body.right -= 1;
    body.bottom -= 1;
    round_rect_fill(dc, &body, S(8), bg, bd);

    if (focus && !dis) {
        RECT fr = body;
        InflateRect(&fr, -S(3), -S(3));
        stroke_rect(dc, fr.left, fr.top, fr.right, fr.bottom,
                    kind == BTN_PRIMARY ? CLR_PRIMARY_H : CLR_FOCUS);
    }

    WCHAR text[256] = L"";
    GetWindowTextW(d->hwndItem, text, 256);
    RECT tr = body;
    tr.left += S(8);
    tr.right -= S(8);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    HGDIOBJ of = SelectObject(dc, s_fontBold);
    DrawTextW(dc, text, -1, &tr,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, of);
}

static LRESULT CALLBACK BtnHoverSub(HWND h, UINT msg, WPARAM wp, LPARAM lp,
                                    UINT_PTR id, DWORD_PTR ref) {
    (void)id; (void)ref;
    if (msg == WM_MOUSEMOVE) {
        if (!GetPropW(h, L"lmsHover")) {
            SetPropW(h, L"lmsHover", (HANDLE)1);
            TRACKMOUSEEVENT tme;
            ZeroMemory(&tme, sizeof(tme));
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = h;
            TrackMouseEvent(&tme);
            InvalidateRect(h, NULL, FALSE);
        }
    } else if (msg == WM_MOUSELEAVE) {
        RemovePropW(h, L"lmsHover");
        InvalidateRect(h, NULL, FALSE);
    }
    return DefSubclassProc(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* 输入框 / 下拉框 / 表格的 1px 扁平描边                               */
/* ------------------------------------------------------------------ */

static void paint_nc_border(HWND hwnd, COLORREF clr) {
    RECT wr;
    GetWindowRect(hwnd, &wr);
    int w = wr.right - wr.left;
    int h = wr.bottom - wr.top;
    if (w <= 0 || h <= 0) return;
    HDC dc = GetWindowDC(hwnd);
    if (!dc) return;
    stroke_rect(dc, 0, 0, w, h, clr);
    ReleaseDC(hwnd, dc);
}

static COLORREF frame_color(HWND hwnd) {
    if (!IsWindowEnabled(hwnd)) return CLR_BORDER;
    return GetFocus() == hwnd ? CLR_PRIMARY : CLR_INPUT;
}

static LRESULT CALLBACK FlatFrameSub(HWND h, UINT msg, WPARAM wp, LPARAM lp,
                                     UINT_PTR id, DWORD_PTR ref) {
    (void)id; (void)ref;
    switch (msg) {
    case WM_NCPAINT: {
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        paint_nc_border(h, frame_color(h));
        return r;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)wp;
        SetBkColor(dc, CLR_SURFACE);
        SetTextColor(dc, CLR_TEXT);
        return (LRESULT)s_brSurface;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE: {
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        RedrawWindow(h, NULL, NULL, RDW_FRAME | RDW_INVALIDATE);
        return r;
    }
    default:
        return DefSubclassProc(h, msg, wp, lp);
    }
}

/* Edit 在关闭视觉样式后把边框画在客户区最外圈：先让控件自绘，
   再补 1px 边框，既统一颜色又不裁掉文字。 */
static LRESULT CALLBACK FlatEditSub(HWND h, UINT msg, WPARAM wp, LPARAM lp,
                                    UINT_PTR id, DWORD_PTR ref) {
    (void)id; (void)ref;
    switch (msg) {
    case WM_PAINT: {
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        RECT rc;
        GetClientRect(h, &rc);
        if (rc.right > 1 && rc.bottom > 1) {
            HDC dc = GetDC(h);
            if (dc) {
                stroke_rect(dc, 0, 0, rc.right, rc.bottom, frame_color(h));
                ReleaseDC(h, dc);
            }
        }
        return r;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE: {
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        InvalidateRect(h, NULL, FALSE);
        return r;
    }
    default:
        return DefSubclassProc(h, msg, wp, lp);
    }
}

/* 组合框的边框可能画在客户区，客户区和 NC 都补一遍，保证 1px 浅灰。 */
static LRESULT CALLBACK FlatComboSub(HWND h, UINT msg, WPARAM wp, LPARAM lp,
                                     UINT_PTR id, DWORD_PTR ref) {
    (void)id; (void)ref;
    switch (msg) {
    case WM_PAINT: {
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        RECT rc;
        GetClientRect(h, &rc);
        if (rc.right > 1 && rc.bottom > 1) {
            HDC dc = GetDC(h);
            if (dc) {
                stroke_rect(dc, 0, 0, rc.right, rc.bottom, frame_color(h));
                ReleaseDC(h, dc);
            }
        }
        return r;
    }
    case WM_NCPAINT: {
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        paint_nc_border(h, frame_color(h));
        return r;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE: {
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        InvalidateRect(h, NULL, FALSE);
        RedrawWindow(h, NULL, NULL, RDW_FRAME | RDW_INVALIDATE);
        return r;
    }
    default:
        return DefSubclassProc(h, msg, wp, lp);
    }
}

/* ------------------------------------------------------------------ */
/* 顶部页签：自绘，选中项主色 + 下划线                                  */
/* ------------------------------------------------------------------ */

#define LMS_TABS 4
static const WCHAR* k_tabNames[LMS_TABS] =
    { L"上课管理", L"学生管理", L"批量更新", L"系统设置" };
static int s_navSel;
static int s_navHover = -1;

static LRESULT CALLBACK NavProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        fill_solid(dc, &rc, CLR_SURFACE);

        int itemW = S(112);
        int left = S(20);
        int bottom = rc.bottom - 1;
        for (int i = 0; i < LMS_TABS; i++) {
            RECT it;
            it.left = left + i * itemW;
            it.top = 0;
            it.right = it.left + itemW;
            it.bottom = bottom;
            if (i == s_navHover && i != s_navSel)
                fill_solid(dc, &it, CLR_SOFT);
            if (i == s_navSel) {
                RECT bar;
                bar.left = it.left + S(20);
                bar.right = it.right - S(20);
                bar.top = rc.bottom - S(2);
                bar.bottom = rc.bottom;
                fill_solid(dc, &bar, CLR_PRIMARY);
            }
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, i == s_navSel ? CLR_PRIMARY : CLR_TEXT_2);
            HGDIOBJ of = SelectObject(dc, i == s_navSel ? s_fontBold : s_font);
            DrawTextW(dc, k_tabNames[i], -1, &it,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, of);
        }
        {
            RECT ln;
            ln.left = 0;
            ln.right = rc.right;
            ln.top = rc.bottom - 1;
            ln.bottom = rc.bottom;
            fill_solid(dc, &ln, CLR_BORDER);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lp);
        int idx = (x - S(20)) / S(112);
        if (x < S(20) || idx < 0 || idx >= LMS_TABS) idx = -1;
        if (idx != s_navHover) {
            s_navHover = idx;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        if (!GetPropW(hwnd, L"lmsHover")) {
            SetPropW(hwnd, L"lmsHover", (HANDLE)1);
            TRACKMOUSEEVENT tme;
            ZeroMemory(&tme, sizeof(tme));
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        RemovePropW(hwnd, L"lmsHover");
        s_navHover = -1;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp);
        int idx = (x - S(20)) / S(112);
        if (x >= S(20) && idx >= 0 && idx < LMS_TABS) {
            s_navSel = idx;
            show_page(idx);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_LEFT && s_navSel > 0) {
            s_navSel--;
            show_page(s_navSel);
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (wp == VK_RIGHT && s_navSel < LMS_TABS - 1) {
            s_navSel++;
            show_page(s_navSel);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ------------------------------------------------------------------ */
/* 初始化与控件工厂                                                    */
/* ------------------------------------------------------------------ */

static void ensure_font(void) {
    if (s_visReady) return;

    HDC dc = GetDC(NULL);
    s_dpi = dc ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
    if (s_dpi <= 0) s_dpi = 96;
    if (dc) ReleaseDC(NULL, dc);

    s_font = make_font(9, FW_NORMAL);
    s_fontBold = make_font(9, FW_SEMIBOLD);
    s_fontTitle = make_font(10, FW_SEMIBOLD);
    s_fontBig = make_font(11, FW_SEMIBOLD);
    s_bg = CreateSolidBrush(CLR_BG);
    s_brSurface = CreateSolidBrush(CLR_SURFACE);
    s_rowHil = ImageList_Create(1, S(30), ILC_COLOR32, 1, 1);

    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = CheckProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSFlatCheck";
    wc.cbWndExtra = sizeof(LONG_PTR);
    RegisterClassW(&wc);

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = NavProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSNav";
    RegisterClassW(&wc);

    s_visReady = true;
}

static HWND mk_label_ex(HWND p, int id, const WCHAR* t, int x, int y, int w, int h,
                        int level) {
    HWND c = CreateWindowExW(0, L"STATIC", t, WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
                             S(x), S(y), S(w), S(h), p, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    SetPropW(c, L"lmsLvl", (HANDLE)(INT_PTR)level);
    return c;
}

static HWND mk_label(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    return mk_label_ex(p, id, t, x, y, w, h, 2);
}

static HWND mk_edit(HWND p, int id, int x, int y, int w, int h, DWORD style) {
    DWORD extra = (style & ES_MULTILINE) ? 0 : ES_AUTOHSCROLL;
    HWND c = CreateWindowExW(0, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | extra | style,
                             S(x), S(y), S(w), S(h), p, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    SendMessageW(c, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(S(8), S(8)));
    SetWindowSubclass(c, FlatEditSub, 1, 0);
    return c;
}

static HWND mk_button_kind(HWND p, int id, const WCHAR* t, int x, int y, int w, int h,
                           int kind) {
    HWND c = CreateWindowExW(0, L"BUTTON", t,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                             S(x), S(y), S(w), S(h), p, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_fontBold, TRUE);
    SetPropW(c, L"lmsKind", (HANDLE)(INT_PTR)kind);
    SetWindowSubclass(c, BtnHoverSub, 1, 0);
    return c;
}

static HWND mk_button(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    return mk_button_kind(p, id, t, x, y, w, h, BTN_SECONDARY);
}

static HWND mk_check(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, L"LMSFlatCheck", t,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                             S(x), S(y), S(w), S(h), p, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    return c;
}

static HWND mk_radio(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, L"LMSFlatCheck", t,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON,
                             S(x), S(y), S(w), S(h), p, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    return c;
}

static int mk_group(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    (void)id;
    return card_add(p, t, x, y, w, h);
}

/* uxtheme 动态加载：不额外改构建脚本里的 lib 列表 */
typedef HRESULT (WINAPI *PFN_SETWINDOWTHEME)(HWND, LPCWSTR, LPCWSTR);

static void set_window_theme(HWND h, const WCHAR* cls, const WCHAR* sub) {
    static PFN_SETWINDOWTHEME fn;
    static bool tried;
    if (!tried) {
        HMODULE m = LoadLibraryW(L"uxtheme.dll");
        if (m) fn = (PFN_SETWINDOWTHEME)GetProcAddress(m, "SetWindowTheme");
        tried = true;
    }
    if (fn) fn(h, cls, sub);
}

static HWND mk_combo(HWND p, int id, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, L"COMBOBOX", L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER |
                             CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL,
                             S(x), S(y), S(w), S(h), p, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    SendMessageW(c, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)S(24));
    SendMessageW(c, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)S(22));

    LONG_PTR ex = GetWindowLongPtrW(c, GWL_EXSTYLE);
    if (ex & WS_EX_CLIENTEDGE) {
        SetWindowLongPtrW(c, GWL_EXSTYLE, ex & ~WS_EX_CLIENTEDGE);
        SetWindowPos(c, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    SetWindowSubclass(c, FlatComboSub, 1, 0);
    return c;
}

static void style_list(HWND list) {
    ListView_SetExtendedListViewStyle(list,
        LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    ListView_SetBkColor(list, CLR_SURFACE);
    ListView_SetTextBkColor(list, CLR_SURFACE);
    ListView_SetTextColor(list, CLR_TEXT);
    if (s_rowHil) ListView_SetImageList(list, s_rowHil, LVSIL_SMALL);
    HWND hdr = ListView_GetHeader(list);
    if (hdr) {
        SendMessageW(hdr, WM_SETFONT, (WPARAM)s_fontBold, TRUE);
        /* 关掉表头主题，避免悬停/焦点时出现系统蓝底 */
        set_window_theme(hdr, L"", L"");
    }
    SetWindowSubclass(list, FlatFrameSub, 1, 0);
}

/* 宽屏时把多余宽度按比例分给各列，避免右侧大片空白 */
static void fit_list_columns(HWND list, const int* base, int n, int max_pct) {
    if (!list || n <= 0) return;
    RECT rc;
    GetClientRect(list, &rc);
    int sum = 0;
    for (int i = 0; i < n; i++) sum += S(base[i]);

    SCROLLINFO si;
    ZeroMemory(&si, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE;
    int reserve = 0;
    if (GetScrollInfo(list, SB_VERT, &si) && si.nPage > 0 &&
        si.nMax >= (int)si.nPage)
        reserve = GetSystemMetrics(SM_CXVSCROLL);

    int avail = rc.right - reserve - S(2);
    int extra = avail - sum;

    if (extra <= 0 || sum <= 0) {
        for (int i = 0; i < n; i++) ListView_SetColumnWidth(list, i, S(base[i]));
        return;
    }

    for (int i = 0; i < n; i++) {
        int w = S(base[i]) + extra * base[i] / sum;
        int cap = S(base[i]) + S(base[i] * max_pct / 100);
        if (w > cap) w = cap;
        if (w < S(40)) w = S(40);
        ListView_SetColumnWidth(list, i, w);
    }
}

static bool label_on_card(HWND h) {
    HWND p = GetParent(h);
    if (!p) return false;
    RECT r;
    if (!GetWindowRect(h, &r)) return false;
    POINT pt;
    pt.x = (r.left + r.right) / 2;
    pt.y = (r.top + r.bottom) / 2;
    ScreenToClient(p, &pt);
    for (int i = 0; i < MAX_CARDS; i++) {
        if (!s_cards[i].used || s_cards[i].owner != p) continue;
        if (PtInRect(&s_cards[i].rc, pt)) return true;
    }
    return false;
}

static LRESULT static_color(HDC dc, HWND h) {
    int lvl = (int)(INT_PTR)GetPropW(h, L"lmsLvl");
    COLORREF bg = label_on_card(h) ? CLR_SURFACE : CLR_BG;
    SetBkColor(dc, bg);
    SetBkMode(dc, OPAQUE);
    SetTextColor(dc, lvl == 1 ? CLR_TEXT : (lvl == 3 ? CLR_TEXT_3 : CLR_TEXT_2));
    return (LRESULT)(bg == CLR_SURFACE ? s_brSurface : s_bg);
}

static void draw_combo_item(const DRAWITEMSTRUCT* d) {
    HDC dc = d->hDC;
    RECT rc = d->rcItem;
    bool field = (d->itemID == (UINT)-1);
    bool sel = (d->itemState & ODS_SELECTED) != 0;
    fill_solid(dc, &rc, sel ? CLR_PRIMARY_BG : CLR_SURFACE);

    WCHAR text[256] = L"";
    int idx = field ? (int)SendMessageW(d->hwndItem, CB_GETCURSEL, 0, 0)
                    : (int)d->itemID;
    if (idx >= 0)
        SendMessageW(d->hwndItem, CB_GETLBTEXT, idx, (LPARAM)text);

    RECT tr = rc;
    tr.left += field ? S(10) : S(8);
    tr.right -= S(4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, sel ? CLR_PRIMARY : CLR_TEXT);
    HGDIOBJ of = SelectObject(dc, s_font);
    DrawTextW(dc, text, -1, &tr,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, of);
}

static bool draw_ownerdraw(const DRAWITEMSTRUCT* d) {
    if (!d) return false;
    if (d->CtlType == ODT_BUTTON) {
        draw_button(d);
        return true;
    }
    if (d->CtlType == ODT_COMBOBOX) {
        draw_combo_item(d);
        return true;
    }
    return false;
}

/* 控件现在挂在三个页签子窗口上，GetDlgItem(主窗口, id) 找不到。
   统一走这里：先按给定父窗口找，找不到再到三个页面里找。 */
static HWND ctl_of(HWND p, int id) {
    if (!p) return NULL;
    HWND h = GetDlgItem(p, id);
    if (h) return h;
    if (p != s_hwnd) return NULL;
    HWND pages[LMS_TABS] = { s_pageAtt, s_pageStu, s_pageUpd, s_pageSys };
    for (int i = 0; i < LMS_TABS; i++) {
        if (!pages[i]) continue;
        h = GetDlgItem(pages[i], id);
        if (h) return h;
    }
    return NULL;
}

static bool checked(HWND p, int id) {
    HWND c = ctl_of(p, id);
    return c && SendMessageW(c, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

static int get_int(HWND p, int id, int def) {
    WCHAR w[64] = L"";
    HWND c = ctl_of(p, id);
    if (!c) return def;
    GetWindowTextW(c, w, 64);
    if (!w[0]) return def;
    return _wtoi(w);
}

static void get_text_utf8(HWND p, int id, char* out, int cap) {
    static WCHAR w[4096];
    w[0] = 0;
    HWND c = ctl_of(p, id);
    if (c) GetWindowTextW(c, w, 4096);
    w2u(w, out, cap);
}

/* ------------------------------------------------------------------ */
/* 列表                                                                */
/* ------------------------------------------------------------------ */

static void add_row(const char* c[10]) {
    WCHAR w[10][256];
    for (int i = 0; i < 10; i++) u2w(c[i] ? c[i] : "", w[i], 256);

    LVITEMW it;
    ZeroMemory(&it, sizeof(it));
    it.mask = LVIF_TEXT;
    it.iItem = ListView_GetItemCount(s_list);
    it.pszText = w[0];
    int idx = ListView_InsertItem(s_list, &it);
    for (int i = 1; i < 10; i++)
        ListView_SetItemText(s_list, idx, i, w[i]);
}

static void list_text(int item, int col, char* out, int cap) {
    WCHAR w[512] = L"";
    ListView_GetItemText(s_list, item, col, w, 512);
    w2u(w, out, cap);
}

static void collect_selected(char ips[][46], int cap) {
    for (int i = 0; i < cap; i++) ips[i][0] = '\0';
    int n = 0;
    int item = -1;
    while (n < cap && (item = ListView_GetNextItem(s_list, item, LVNI_SELECTED)) != -1) {
        char ip[64] = "";
        list_text(item, 2, ip, sizeof(ip));
        if (ip[0]) {
            strncpy(ips[n], ip, 45);
            ips[n][45] = '\0';
            n++;
        }
    }
    if (n < cap) ips[n][0] = '\0';
}

static int peer_find(lms_peer_info_t* peers, int np, const char* sid, const char* ip) {
    for (int i = 0; i < np; i++) {
        if (sid[0] && strcmp(peers[i].sid, sid) == 0) return i;
        if (ip[0] && strcmp(peers[i].ip, ip) == 0) return i;
    }
    return -1;
}

/* r 非空时按名单行的身份显示（班级/姓名/学号取自名单），状态仍用 peer 的。
   同一个 IP 出现在两个班时，这样切到哪个班就显示哪个班的学生，
   不会把 1 班的姓名顶到 2 班的列表里。 */
static void peer_row_ex(const lms_peer_info_t* p, const lms_roster_row_t* r) {
    char sbuf[16], cbuf[16], mbuf[16], obuf[32], hbuf[32];
    strcpy(sbuf, p->online ? "在线" : "离线");
    if (p->checkin == LMS_CK_DONE) strcpy(cbuf, "已签");
    else if (p->checkin == LMS_CK_ABSENT) strcpy(cbuf, "缺勤");
    else if (p->checkin == LMS_CK_NOROSTER) strcpy(cbuf, "无名单");
    else strcpy(cbuf, p->checkin_sent ? "未签" : "-");

    if (p->msg_state == LMS_MS_CONFIRMED) strcpy(mbuf, "✓");
    else if (p->msg_state == LMS_MS_SENT) strcpy(mbuf, "…");
    else if (p->msg_state == LMS_MS_REVOKED) strcpy(mbuf, "撤");
    else if (p->msg_state == LMS_MS_REVOKE_PENDING) strcpy(mbuf, "撤…");
    else if (p->msg_state == LMS_MS_REVOKE_TIMEOUT) strcpy(mbuf, "撤?");
    else strcpy(mbuf, "");

    if (p->online) {
        _snprintf(obuf, sizeof(obuf), "%lld ms", p->offset_ms);
        DWORD age = (GetTickCount() - p->last_rx) / 1000;
        _snprintf(hbuf, sizeof(hbuf), "%lus 前", (unsigned long)age);
    } else {
        strcpy(obuf, "-");
        strcpy(hbuf, "-");
    }

    const char* cls  = r ? r->cls  : p->cls;
    const char* name = r ? r->name : p->name;
    const char* sid  = r ? r->sid  : p->sid;
    const char* ip   = p->ip[0] ? p->ip : (r ? r->ip : "");

    const char* cols[10] = {
        sbuf, p->host, ip, cls, name, sid,
        cbuf, mbuf, obuf, hbuf
    };
    add_row(cols);
}

static void peer_row(const lms_peer_info_t* p) {
    peer_row_ex(p, NULL);
}

/* 名单上有、但这次没连上来的机器 */
static void roster_row(const lms_roster_row_t* r, bool attend_on) {
    const char* cols[10] = {
        "未上线", r->seat, r->ip, r->cls, r->name, r->sid,
        attend_on ? "未签" : "-", "", "-", "-"
    };
    add_row(cols);
}

static void refresh_list(void) {
    if (!s_list) return;

    char selIps[256][46];
    collect_selected(selIps, 256);

    SendMessageW(s_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(s_list);

    lms_peer_info_t peers[LMS_MAX_PEERS];
    int np = lms_teacher_snapshot(peers, LMS_MAX_PEERS);
    bool used[LMS_MAX_PEERS];
    memset(used, 0, sizeof(used));

    char acls[32] = "";
    if (lms_teacher_attend_active()) lms_teacher_attend_class(acls, sizeof(acls));

    if (s_view_cls[0]) {
        /* 按班级看时以名单为骨架：本班每台机器都列出来，
           没开机的显示"未上线"，而不是让列表空着让人以为出错了。 */
        lms_roster_row_t* rr = (lms_roster_row_t*)calloc(LMS_MAX_ROSTER, sizeof(*rr));
        int nr = rr ? lms_teacher_roster_snapshot(rr, LMS_MAX_ROSTER) : 0;
        bool attend_here = acls[0] && strcmp(acls, s_view_cls) == 0;

        for (int i = 0; i < nr; i++) {
            if (strcmp(rr[i].cls, s_view_cls) != 0) continue;
            int pi = peer_find(peers, np, rr[i].sid, rr[i].ip);
            /* 只有确实归属本班的连接才算在线：同一个 IP 挂在两个班时，
               机器只会匹配到其中一个班，另一个班如实显示未上线。 */
            if (pi >= 0 && !used[pi] && strcmp(peers[pi].cls, s_view_cls) == 0) {
                peer_row_ex(&peers[pi], &rr[i]);
                used[pi] = true;
            } else {
                roster_row(&rr[i], attend_here);
            }
        }
        free(rr);

        /* 名单外、但确实连上来的机器不混进班级视图：它们没有班级归属，
           挂在每个班后面会让人觉得"根本没切成功"。数量在状态栏提示。 */
    } else {
        for (int i = 0; i < np; i++) peer_row(&peers[i]);

        /* 签到进行中：把本班名单里还没连上的机器也列出来，否则老师看不到
           "谁没来"，只能看到"谁在线"。 */
        if (acls[0]) {
            lms_roster_row_t* rr = (lms_roster_row_t*)calloc(LMS_MAX_ROSTER, sizeof(*rr));
            int nr = rr ? lms_teacher_roster_snapshot(rr, LMS_MAX_ROSTER) : 0;
            for (int i = 0; i < nr; i++) {
                if (strcmp(rr[i].cls, acls) != 0) continue;
                if (peer_find(peers, np, rr[i].sid, rr[i].ip) >= 0) continue;
                roster_row(&rr[i], true);
            }
            free(rr);
        }
    }

    /* 恢复选中 */
    int count = ListView_GetItemCount(s_list);
    for (int i = 0; i < count; i++) {
        char ip[64] = "";
        list_text(i, 2, ip, sizeof(ip));
        for (int k = 0; k < 256 && selIps[k][0]; k++) {
            if (strcmp(ip, selIps[k]) == 0) {
                ListView_SetItemState(s_list, i, LVIS_SELECTED, LVIS_SELECTED);
                break;
            }
        }
    }

    SendMessageW(s_list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(s_list, NULL, TRUE);
    fit_list_columns(s_list, k_attColW, 10, 100);
}

/* ------------------------------------------------------------------ */
/* 班级下拉 / 统计                                                     */
/* ------------------------------------------------------------------ */

static void refresh_classes(void) {
    if (!s_cls) return;
    WCHAR cur[64] = L"";
    /* 已经有"正在上课的班"就以它为准，否则沿用下拉框当前显示的 */
    if (s_view_cls[0]) u2w(s_view_cls, cur, 64);
    else GetWindowTextW(s_cls, cur, 64);

    char classes[128][32];
    int n = lms_teacher_classes(classes, 128);

    SendMessageW(s_cls, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < n; i++) {
        WCHAR w[64];
        u2w(classes[i], w, 64);
        SendMessageW(s_cls, CB_ADDSTRING, 0, (LPARAM)w);
    }
    {
        int idx = (int)SendMessageW(s_cls, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)cur);
        if (idx >= 0) SendMessageW(s_cls, CB_SETCURSEL, idx, 0);
        else if (n > 0) SendMessageW(s_cls, CB_SETCURSEL, 0, 0);
    }

    /* 名单换了以后，正在查看的班级可能已经不存在 */
    if (s_view_cls[0]) {
        bool found = false;
        for (int i = 0; i < n; i++)
            if (strcmp(classes[i], s_view_cls) == 0) found = true;
        if (!found) {
            /* 名单里已经没有这个班：视图和教师端状态都要一起退回去 */
            s_view_cls[0] = '\0';
            lms_teacher_set_class("", NULL);
        }
    }
    update_view_button();
}

/* 消息区状态行 + 撤回按钮可用性。由每秒刷新和发送/撤回之后调用。 */
static void refresh_msg_stat(void) {
    HWND btn = ctl_of(s_hwnd, IDC_LMS_BTN_RECALL);
    lms_msg_info_t mi;

    if (!lms_teacher_last_msg(&mi)) {
        SetWindowTextW(s_msgStat, L"未发送消息");
        if (btn) EnableWindow(btn, FALSE);
        return;
    }

    WCHAR w[256];
    switch (mi.state) {
    case LMS_REC_REVOKING:
        _snwprintf(w, 256, L"撤回中… 已回执 %d/%d", mi.done, mi.total);
        break;
    case LMS_REC_REVOKED:
        if (mi.timeout > 0)
            _snwprintf(w, 256, L"已撤回 %d/%d 台 · %d 台未回执",
                       mi.done, mi.total, mi.timeout);
        else
            _snwprintf(w, 256, L"已撤回 %d/%d 台", mi.done, mi.total);
        break;
    case LMS_REC_EXPIRED:
        _snwprintf(w, 256, L"最近一条已超过 10 分钟，不可撤回");
        break;
    case LMS_REC_CLOSED:
        _snwprintf(w, 256, L"%d 台已全部确认，卡片已关闭", mi.total);
        break;
    default:
        _snwprintf(w, 256, L"已发 %d 台 · 确认 %d · 待 %d · 可撤回",
                   mi.total, mi.acked, mi.waiting);
        break;
    }
    w[255] = 0;
    SetWindowTextW(s_msgStat, w);
    if (btn) EnableWindow(btn, mi.state == LMS_REC_LIVE ? TRUE : FALSE);
}

static void update_stats(void) {
    const char* view = s_view_cls;
    int online = view[0] ? lms_teacher_online_class_count(view)
                         : lms_teacher_online_count();
    int roster = view[0] ? lms_teacher_roster_class_count(view)
                         : lms_teacher_roster_count();

    char acls[32] = "";
    lms_teacher_attend_class(acls, sizeof(acls));

    int total = 0, signed_n = 0, pending = 0, absent = 0;
    total = lms_teacher_attend_rows(NULL, 0, &signed_n, &pending, &absent);
    int miss = pending + absent;

    /* 签到数字只在"看的就是签到的班"时才有意义 */
    bool attend_visible = total > 0 && (!view[0] || strcmp(view, acls) == 0);

    /* 名单里没有、但确实在线的机器数量：换班后它们会被过滤掉，
       不提示的话老师会以为"人明明在，列表怎么是空的" */
    int unbound = 0;
    if (view[0]) {
        lms_peer_info_t ps[LMS_MAX_PEERS];
        int np = lms_teacher_snapshot(ps, LMS_MAX_PEERS);
        for (int i = 0; i < np; i++)
            if (ps[i].online && !ps[i].cls[0]) unbound++;
    }

    WCHAR w[256];
    if (view[0]) {
        WCHAR wv[64] = L"";
        u2w(view, wv, 64);
        if (attend_visible)
            _snwprintf(w, 256, L"%ls · 在线 %d 台 · 名单 %d 人 · 已签到 %d · 未到 %d%s",
                       wv, online, roster, signed_n, miss,
                       unbound > 0 ? L" · 另有机器不在本班名单" : L"");
        else
            _snwprintf(w, 256, L"%ls · 在线 %d 台 · 名单 %d 人%s",
                       wv, online, roster,
                       unbound > 0 ? L" · 另有机器不在本班名单" : L"");
    } else if (attend_visible) {
        _snwprintf(w, 256, L"在线 %d 台 · 名单 %d 人 · 已签到 %d · 未到 %d",
                   online, roster, signed_n, miss);
    } else {
        _snwprintf(w, 256, L"在线 %d 台 · 名单 %d 人", online, roster);
    }
    w[255] = 0;
    SetWindowTextW(s_stat, w);

    int cfg_total = 0, cfg_ok = 0, cfg_fail = 0, g_total = 0, g_ok = 0, g_fail = 0;
    lms_teacher_result(&cfg_total, &cfg_ok, &cfg_fail, &g_total, &g_ok, &g_fail);
    /* 消息状态优先：撤回/发送是老师刚做的动作，反馈不能被配置统计挤掉。
       没有发送记录时才让配置统计占用这一行。 */
    lms_msg_info_t mi;
    if (lms_teacher_last_msg(&mi)) {
        refresh_msg_stat();
    } else if (cfg_total > 0 || g_total > 0) {
        WCHAR wm[256];
        _snwprintf(wm, 256, L"配置：%d/%d 已确认，失败 %d　守护：%d/%d 已确认，失败 %d",
                   cfg_ok, cfg_total, cfg_fail, g_ok, g_total, g_fail);
        wm[255] = 0;
        SetWindowTextW(s_msgStat, wm);
    }

    s_missCount = miss;
    if (total > 0) {
        WCHAR wa[256];
        _snwprintf(wa, 256, L"本班：%d 人 · 已签到 %d · 未到 %d（未签到 %d / 缺席 %d）· 在线 %d",
                   total, signed_n, miss, pending, absent, online);
        wa[255] = 0;
        SetWindowTextW(s_attStat, wa);
    } else {
        SetWindowTextW(s_attStat, L"尚未开始签到");
    }

    /* 未到人数直接写在按钮上，>0 时整颗按钮转为警示样式 */
    HWND btn = ctl_of(s_hwnd, IDC_LMS_BTN_ATT_MISS);
    if (btn) {
        WCHAR wb[64];
        _snwprintf(wb, 64, L"未到 %d 人", miss);
        wb[63] = 0;
        SetWindowTextW(btn, wb);
        EnableWindow(btn, total > 0);
        bool alert = (total > 0 && miss > 0);
        if (alert) SetPropW(btn, L"lmsAlert", (HANDLE)1);
        else RemovePropW(btn, L"lmsAlert");
        InvalidateRect(btn, NULL, FALSE);
    }

    WCHAR we[512];
    u2w(lms_teacher_last_event(), we, 512);
    SetWindowTextW(s_event, we);
}

/* 按钮永远是「切换班级」，不随状态变成「显示全部」：
   这个按钮的语义就是"现在这个班上课"，不承担取消筛选的职责。 */
static void update_view_button(void) {
    HWND b = ctl_of(s_hwnd, IDC_LMS_BTN_CLASS_SWITCH);
    if (b) SetWindowTextW(b, L"切换班级");
}

static void class_switch_view(void) {
    if (!s_cls) return;

    WCHAR w[64] = L"";
    int idx = (int)SendMessageW(s_cls, CB_GETCURSEL, 0, 0);
    if (idx >= 0) SendMessageW(s_cls, CB_GETLBTEXT, idx, (LPARAM)w);
    char cls[32] = "";
    w2u(w, cls, sizeof(cls));

    if (!cls[0]) {
        MessageBoxW(s_hwnd, L"请先在班级下拉框里选择一个班级。",
                    L"切换班级", MB_ICONINFORMATION);
        return;
    }

    /* 告诉教师端"现在这个班在上课"。机房里同一批机器被多个班轮流用，
       名单里同一个 IP 每班各有一行；切过去后在线机器的姓名/班级按新班
       名单重新对应，列表、统计、签到全部只针对这个班。 */
    bool stopped = false;
    lms_teacher_set_class(cls, &stopped);

    strncpy(s_view_cls, cls, sizeof(s_view_cls) - 1);
    s_view_cls[sizeof(s_view_cls) - 1] = '\0';

    if (stopped)
        MessageBoxW(s_hwnd,
            L"切换班级时，上一班的签到已自动结束并记为缺勤。",
            L"已结束上一班签到", MB_ICONINFORMATION);

    update_view_button();
    s_lastVer = 0xFFFFFFFF;
    refresh_list();
    update_stats();
}

/* ------------------------------------------------------------------ */
/* 远程配置对话框                                                      */
/* ------------------------------------------------------------------ */

static int parse_lines(HWND dlg, int id, char out[][512], int max) {
    static WCHAR w[16384];
    w[0] = 0;
    GetDlgItemTextW(dlg, id, w, 16384);

    int n = 0;
    WCHAR* p = w;
    while (*p && n < max) {
        WCHAR* e = p;
        while (*e && *e != L'\r' && *e != L'\n') e++;
        WCHAR save = *e;
        *e = 0;
        while (*p == L' ' || *p == L'\t') p++;
        if (*p) {
            w2u(p, out[n], 512);
            n++;
        }
        if (!save) break;
        p = e + 1;
        while (*p == L'\r' || *p == L'\n') p++;
    }
    return n;
}

static void cfg_send(bool all) {
    if (!s_cfgDlg) return;
    bool time = checked(s_cfgDlg, IDC_CFG_TIME);
    bool wm = checked(s_cfgDlg, IDC_CFG_WM);
    bool nl = checked(s_cfgDlg, IDC_CFG_NL);
    bool gd = checked(s_cfgDlg, IDC_CFG_GUARD);
    if (!time && !wm && !nl && !gd) {
        MessageBoxW(s_cfgDlg, L"至少勾选一组要下发的参数。", L"提示", MB_ICONINFORMATION);
        return;
    }

    char ips[256][46];
    int nip = 0;
    if (!all) {
        collect_selected(ips, 256);
        for (nip = 0; nip < 256 && ips[nip][0]; nip++) {}
        if (nip == 0) {
            MessageBoxW(s_cfgDlg, L"请先在学生列表里选中目标（可多选）。", L"提示", MB_ICONINFORMATION);
            return;
        }
    }
    const char* ipp[256];
    for (int i = 0; i < nip; i++) ipp[i] = ips[i];

    int sent = 0;

    if (time || wm || nl) {
        lms_msg_t m;
        lms_msg_init(&m, LMS_T_CFG_SET);

        if (time) {
            char srv[128] = "";
            get_text_utf8(s_cfgDlg, IDC_CFG_SERVER, srv, sizeof(srv));
            lms_msg_add(&m, "server.address", srv);
            lms_msg_add_int(&m, "server.port", get_int(s_cfgDlg, IDC_CFG_PORT, 123));
            lms_msg_add_int(&m, "sync.interval_minutes", get_int(s_cfgDlg, IDC_CFG_INTERVAL, 60));
            lms_msg_add_int(&m, "sync.retry_seconds", get_int(s_cfgDlg, IDC_CFG_RETRY, 10));
            lms_msg_add_int(&m, "sync.timeout_ms", get_int(s_cfgDlg, IDC_CFG_TIMEOUT, 3000));
            lms_msg_add_int(&m, "sync.max_offset_ms", get_int(s_cfgDlg, IDC_CFG_MAXOFF, 5000));
            lms_msg_add_int(&m, "sync.min_offset_ms", get_int(s_cfgDlg, IDC_CFG_MINOFF, 200));
            lms_msg_add(&m, "sync.force_enabled", "true");
            lms_msg_add(&m, "sync.force_flag", checked(s_cfgDlg, IDC_CFG_FORCE) ? "true" : "false");
            lms_msg_add(&m, "sync.sync_on_start", checked(s_cfgDlg, IDC_CFG_SYNCSTART) ? "true" : "false");
            lms_msg_add(&m, "sync.allow_large_offset", checked(s_cfgDlg, IDC_CFG_LARGE) ? "true" : "false");
        }
        if (wm) {
            char txt[256] = "";
            get_text_utf8(s_cfgDlg, IDC_CFG_WMTEXT, txt, sizeof(txt));
            lms_msg_add(&m, "watermark.enabled", checked(s_cfgDlg, IDC_CFG_WMEN) ? "true" : "false");
            lms_msg_add(&m, "watermark.text", txt);
            lms_msg_add_int(&m, "watermark.size", get_int(s_cfgDlg, IDC_CFG_WMSIZE, 0));
            lms_msg_add_int(&m, "watermark.opacity", get_int(s_cfgDlg, IDC_CFG_WMOP, 210));
        }
        if (nl) {
            lms_msg_add(&m, "netlock.enabled", checked(s_cfgDlg, IDC_CFG_NLEN) ? "true" : "false");
            lms_msg_add(&m, "netlock.block_ui", checked(s_cfgDlg, IDC_CFG_NLUI) ? "true" : "false");
            lms_msg_add(&m, "netlock.reenable_adapter", checked(s_cfgDlg, IDC_CFG_NLRE) ? "true" : "false");
        }

        sent += lms_teacher_send_cfg(ipp, nip, all, m.b.p);
        lms_msg_free(&m);
    }

    if (gd) {
        lms_msg_t g;
        lms_msg_init(&g, LMS_T_GUARD_SET);
        lms_msg_add(&g, "guard.enabled", checked(s_cfgDlg, IDC_CFG_GEN) ? "true" : "false");
        lms_msg_add_int(&g, "guard.interval_ms", get_int(s_cfgDlg, IDC_CFG_GINT, 1500));

        static char keep[16][512];
        static char block[32][512];
        int nk = parse_lines(s_cfgDlg, IDC_CFG_KEEP, keep, 16);
        int nb = parse_lines(s_cfgDlg, IDC_CFG_BLOCK, block, 32);
        lms_msg_add_int(&g, "nkeep", nk);
        for (int i = 0; i < nk; i++) {
            char key[24];
            _snprintf(key, sizeof(key), "keep.%d", i);
            key[sizeof(key) - 1] = '\0';
            lms_msg_add(&g, key, keep[i]);
        }
        lms_msg_add_int(&g, "nblock", nb);
        for (int i = 0; i < nb; i++) {
            char key[24];
            _snprintf(key, sizeof(key), "block.%d", i);
            key[sizeof(key) - 1] = '\0';
            lms_msg_add(&g, key, block[i]);
        }
        sent += lms_teacher_send_guard(ipp, nip, all, g.b.p);
        lms_msg_free(&g);
    }

    WCHAR st[256];
    _snwprintf(st, 256, L"已下发到 %d 台，等待学生端确认…", sent);
    st[255] = 0;
    SetWindowTextW(GetDlgItem(s_cfgDlg, IDC_CFG_STATUS), st);
    LOG_INFO("lms-ui: remote config sent to %d target(s), all=%d", sent, all ? 1 : 0);
}

static LRESULT CALLBACK CfgDlgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint_cards(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CREATE: {
        card_reset(hwnd);
        mk_group(hwnd, 0, L"下发内容", 16, 12, 620, 44);
        mk_check(hwnd, IDC_CFG_TIME,  L"时间参数", 104, 24, 110, 22);
        mk_check(hwnd, IDC_CFG_WM,    L"桌面水印", 224, 24, 110, 22);
        mk_check(hwnd, IDC_CFG_NL,    L"网络防护", 344, 24, 110, 22);
        mk_check(hwnd, IDC_CFG_GUARD, L"进程守护", 464, 24, 110, 22);

        mk_group(hwnd, 0, L"时间参数", 16, 68, 620, 158);
        mk_label(hwnd, 0, L"服务器地址", 32, 105, 68, 20);
        mk_edit(hwnd, IDC_CFG_SERVER, 104, 102, 180, 28, 0);
        mk_label(hwnd, 0, L"端口", 300, 105, 32, 20);
        mk_edit(hwnd, IDC_CFG_PORT, 336, 102, 60, 28, ES_NUMBER);

        mk_label(hwnd, 0, L"同步周期", 32, 139, 56, 20);
        mk_edit(hwnd, IDC_CFG_INTERVAL, 92, 136, 52, 28, ES_NUMBER);
        mk_label(hwnd, 0, L"分钟", 150, 139, 28, 20);
        mk_label(hwnd, 0, L"重试", 188, 139, 28, 20);
        mk_edit(hwnd, IDC_CFG_RETRY, 220, 136, 46, 28, ES_NUMBER);
        mk_label(hwnd, 0, L"秒", 272, 139, 16, 20);
        mk_label(hwnd, 0, L"超时", 300, 139, 28, 20);
        mk_edit(hwnd, IDC_CFG_TIMEOUT, 332, 136, 52, 28, ES_NUMBER);
        mk_label(hwnd, 0, L"ms", 390, 139, 20, 20);

        mk_label(hwnd, 0, L"阈值", 32, 171, 28, 20);
        mk_label(hwnd, 0, L"max", 62, 171, 28, 20);
        mk_edit(hwnd, IDC_CFG_MAXOFF, 94, 168, 52, 28, ES_NUMBER);
        mk_label(hwnd, 0, L"ms", 152, 171, 20, 20);
        mk_label(hwnd, 0, L"min", 184, 171, 24, 20);
        mk_edit(hwnd, IDC_CFG_MINOFF, 212, 168, 52, 28, ES_NUMBER);
        mk_label(hwnd, 0, L"ms", 270, 171, 20, 20);

        mk_check(hwnd, IDC_CFG_FORCE,     L"激进模式",     32, 200, 96, 22);
        mk_check(hwnd, IDC_CFG_SYNCSTART, L"启动即同步",   140, 200, 112, 22);
        mk_check(hwnd, IDC_CFG_LARGE,     L"允许跨年校时", 264, 200, 132, 22);

        mk_group(hwnd, 0, L"桌面水印", 16, 238, 620, 96);
        mk_check(hwnd, IDC_CFG_WMEN, L"启用", 32, 270, 64, 22);
        mk_label(hwnd, 0, L"文字", 100, 273, 32, 20);
        mk_edit(hwnd, IDC_CFG_WMTEXT, 136, 270, 240, 28, 0);
        mk_label(hwnd, 0, L"字高", 32, 307, 28, 20);
        mk_edit(hwnd, IDC_CFG_WMSIZE, 64, 304, 52, 28, ES_NUMBER);
        mk_label(hwnd, 0, L"不透明度", 128, 307, 56, 20);
        mk_edit(hwnd, IDC_CFG_WMOP, 188, 304, 52, 28, ES_NUMBER);

        mk_group(hwnd, 0, L"网络防护", 16, 346, 620, 64);
        mk_check(hwnd, IDC_CFG_NLEN, L"启用", 32, 380, 64, 22);
        mk_check(hwnd, IDC_CFG_NLUI, L"锁住网卡面板", 120, 380, 124, 22);
        mk_check(hwnd, IDC_CFG_NLRE, L"网卡被禁自动恢复", 264, 380, 160, 22);

        mk_group(hwnd, 0, L"进程守护", 16, 422, 620, 154);
        mk_check(hwnd, IDC_CFG_GEN, L"启用守护", 32, 458, 96, 22);
        mk_label(hwnd, 0, L"扫描周期", 136, 461, 60, 20);
        mk_edit(hwnd, IDC_CFG_GINT, 200, 458, 56, 28, ES_NUMBER);
        mk_label(hwnd, 0, L"ms", 262, 461, 20, 20);
        mk_label(hwnd, 0, L"保活（每行一个全路径）", 32, 491, 220, 20);
        mk_edit(hwnd, IDC_CFG_KEEP, 32, 510, 280, 56,
                ES_MULTILINE | ES_WANTRETURN | WS_VSCROLL);
        mk_label(hwnd, 0, L"禁止（每行一个 exe 名）", 328, 491, 220, 20);
        mk_edit(hwnd, IDC_CFG_BLOCK, 328, 510, 280, 56,
                ES_MULTILINE | ES_WANTRETURN | WS_VSCROLL);

        mk_button_kind(hwnd, IDC_CFG_SEND_SEL, L"下发给选中", 32, 588, 120, 32, BTN_PRIMARY);
        mk_button(hwnd, IDC_CFG_SEND_ALL, L"下发给全部", 164, 588, 120, 32);
        mk_button(hwnd, IDC_CFG_CLOSE, L"关闭", 544, 588, 92, 32);
        mk_label_ex(hwnd, IDC_CFG_STATUS, L"未下发", 32, 626, 604, 18, 3);

        SetTimer(hwnd, 1, 1000, NULL);
        return 0;
    }
    case WM_TIMER: {
        int ct = 0, co = 0, cf = 0, gt = 0, go = 0, gf = 0;
        lms_teacher_result(&ct, &co, &cf, &gt, &go, &gf);
        if (ct > 0 || gt > 0) {
            WCHAR w[256];
            _snwprintf(w, 256, L"配置确认 %d/%d（失败 %d）　守护确认 %d/%d（失败 %d）",
                       co, ct, cf, go, gt, gf);
            w[255] = 0;
            SetWindowTextW(GetDlgItem(hwnd, IDC_CFG_STATUS), w);
        }
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_CFG_SEND_SEL: cfg_send(false); return 0;
        case IDC_CFG_SEND_ALL: cfg_send(true); return 0;
        case IDC_CFG_CLOSE: DestroyWindow(hwnd); return 0;
        default: break;
        }
        return 0;
    case WM_DRAWITEM:
        if (draw_ownerdraw((const DRAWITEMSTRUCT*)lp)) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_CTLCOLORSTATIC:
        return static_color((HDC)wp, (HWND)lp);
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        card_reset(hwnd);
        KillTimer(hwnd, 1);
        s_cfgDlg = NULL;
        if (s_hwnd) {
            EnableWindow(s_hwnd, TRUE);
            SetForegroundWindow(s_hwnd);
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void cfg_dialog_open(void) {
    if (s_cfgDlg) {
        SetForegroundWindow(s_cfgDlg);
        return;
    }
    if (!s_hwnd) return;

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = CfgDlgProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSRemoteCfg";
    wc.hbrBackground = s_bg;
    RegisterClassW(&wc);

    RECT pr;
    GetWindowRect(s_hwnd, &pr);
    int w = S(660), h = S(700);
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;

    EnableWindow(s_hwnd, FALSE);
    s_cfgDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LMSRemoteCfg", L"远程配置下发",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                               x, y, w, h, s_hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (!s_cfgDlg) {
        EnableWindow(s_hwnd, TRUE);
        return;
    }

    char ip[46] = "";
    lms_teacher_local_ip(ip, sizeof(ip));

    SetDlgItemTextW(s_cfgDlg, IDC_CFG_SERVER, L"");
    if (ip[0]) {
        WCHAR wip[64];
        u2w(ip, wip, 64);
        SetDlgItemTextW(s_cfgDlg, IDC_CFG_SERVER, wip);
    }
    SetDlgItemInt(s_cfgDlg, IDC_CFG_PORT, 123, FALSE);
    SetDlgItemInt(s_cfgDlg, IDC_CFG_INTERVAL, 60, FALSE);
    SetDlgItemInt(s_cfgDlg, IDC_CFG_RETRY, 10, FALSE);
    SetDlgItemInt(s_cfgDlg, IDC_CFG_TIMEOUT, 3000, FALSE);
    SetDlgItemInt(s_cfgDlg, IDC_CFG_MAXOFF, 5000, FALSE);
    SetDlgItemInt(s_cfgDlg, IDC_CFG_MINOFF, 200, FALSE);
    CheckDlgButton(s_cfgDlg, IDC_CFG_TIME, BST_CHECKED);
    CheckDlgButton(s_cfgDlg, IDC_CFG_FORCE, BST_CHECKED);
    CheckDlgButton(s_cfgDlg, IDC_CFG_SYNCSTART, BST_CHECKED);
    CheckDlgButton(s_cfgDlg, IDC_CFG_LARGE, BST_CHECKED);
    CheckDlgButton(s_cfgDlg, IDC_CFG_WMEN, BST_CHECKED);
    SetDlgItemInt(s_cfgDlg, IDC_CFG_WMSIZE, 0, FALSE);
    SetDlgItemInt(s_cfgDlg, IDC_CFG_WMOP, 210, FALSE);
    CheckDlgButton(s_cfgDlg, IDC_CFG_GUARD, BST_CHECKED);
    CheckDlgButton(s_cfgDlg, IDC_CFG_GEN, BST_CHECKED);
    SetDlgItemInt(s_cfgDlg, IDC_CFG_GINT, 1500, FALSE);

    ShowWindow(s_cfgDlg, SW_SHOW);
    SetForegroundWindow(s_cfgDlg);
}

/* ------------------------------------------------------------------ */
/* 本机设置                                                            */
/* ------------------------------------------------------------------ */

static void local_save(HWND hwnd) {
    int role = s_standalone ? ROLE_TEACHER
                            : (checked(hwnd, IDC_LOC_TEACHER) ? ROLE_TEACHER : ROLE_STUDENT);
    char host[128] = "", token[64] = "";
    if (!s_standalone) get_text_utf8(hwnd, IDC_LOC_HOST, host, sizeof(host));
    get_text_utf8(hwnd, IDC_LOC_TOKEN, token, sizeof(token));
    int port = get_int(hwnd, IDC_LOC_PORT, 8900);
    int hb = get_int(hwnd, IDC_LOC_HB, 10);

    if (port < 1 || port > 65535) {
        MessageBoxW(hwnd, L"端口必须在 1-65535 之间。", L"提示", MB_ICONWARNING);
        return;
    }
    if (!s_standalone && role == ROLE_STUDENT && !host[0]) {
        MessageBoxW(hwnd, L"学生端必须填教师机地址。", L"提示", MB_ICONWARNING);
        return;
    }

    util_state_lock();
    s_cfg->role = (app_role_t)role;
    if (!s_standalone) {
        strncpy(s_cfg->link.host, host, sizeof(s_cfg->link.host) - 1);
        s_cfg->link.host[sizeof(s_cfg->link.host) - 1] = '\0';
    }
    s_cfg->link.port = port;
    strncpy(s_cfg->link.token, token, sizeof(s_cfg->link.token) - 1);
    s_cfg->link.token[sizeof(s_cfg->link.token) - 1] = '\0';
    s_cfg->link.hb_sec = hb > 0 ? hb : 10;
    util_state_unlock();

    if (!config_save(s_cfg, s_cfgPath)) {
        MessageBoxW(hwnd, L"保存配置失败。", L"错误", MB_ICONERROR);
        return;
    }
    MessageBoxW(hwnd, s_standalone
                ? L"已保存。端口/密钥重启 teacher.exe 后生效。"
                : L"已保存。教师机地址重启程序后生效。", L"提示", MB_ICONINFORMATION);
    DestroyWindow(hwnd);
}

static LRESULT CALLBACK LocalDlgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint_cards(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CREATE: {
        card_reset(hwnd);
        int card = -1;
        if (!s_standalone) {
            card = mk_group(hwnd, 0, L"本机角色", 16, 12, 488, 220);
            mk_radio(hwnd, IDC_LOC_STUDENT, L"学生端（连接教师机）", 32, 46, 180, 22);
            mk_radio(hwnd, IDC_LOC_TEACHER, L"教师端（监听学生）", 216, 46, 180, 22);

            mk_label(hwnd, 0, L"教师机地址", 32, 87, 68, 20);
            mk_edit(hwnd, IDC_LOC_HOST, 100, 84, 260, 28, 0);
            mk_label(hwnd, 0, L"监听端口", 32, 123, 68, 20);
            mk_edit(hwnd, IDC_LOC_PORT, 100, 120, 80, 28, ES_NUMBER);
            mk_label(hwnd, 0, L"心跳(秒)", 200, 123, 56, 20);
            mk_edit(hwnd, IDC_LOC_HB, 256, 120, 56, 28, ES_NUMBER);
            mk_label(hwnd, 0, L"共享密钥", 32, 159, 68, 20);
            mk_edit(hwnd, IDC_LOC_TOKEN, 100, 156, 260, 28, ES_PASSWORD);

            mk_label_ex(hwnd, 0, L"教师端只监听端口，学生端只连出；密钥留空表示不校验。",
                        32, 248, 450, 20, 3);
            mk_label_ex(hwnd, 0, L"改完需要重启程序（角色/端口在建连时读取）。",
                        32, 272, 450, 20, 3);
        } else {
            card = mk_group(hwnd, 0, L"监听设置", 16, 12, 488, 160);
            mk_label_ex(hwnd, 0, L"教师端独立程序：只监听学生，不连接别人。",
                        32, 46, 440, 20, 3);

            mk_label(hwnd, 0, L"监听端口", 32, 83, 68, 20);
            mk_edit(hwnd, IDC_LOC_PORT, 100, 80, 80, 28, ES_NUMBER);
            mk_label(hwnd, 0, L"心跳(秒)", 200, 83, 56, 20);
            mk_edit(hwnd, IDC_LOC_HB, 256, 80, 56, 28, ES_NUMBER);
            mk_label(hwnd, 0, L"共享密钥", 32, 119, 68, 20);
            mk_edit(hwnd, IDC_LOC_TOKEN, 100, 116, 260, 28, ES_PASSWORD);

            mk_label_ex(hwnd, 0, L"密钥要和学生端一致；端口被占用时改这里再重启。",
                        32, 188, 450, 20, 3);
            mk_label_ex(hwnd, 0, L"改完需要重启 teacher.exe 才会重新监听。",
                        32, 212, 450, 20, 3);
        }

        int by = s_standalone ? 242 : 300;
        mk_button_kind(hwnd, IDC_LOC_SAVE, L"保存", 316, by, 88, 32, BTN_PRIMARY);
        mk_button(hwnd, IDC_LOC_CANCEL, L"取消", 412, by, 88, 32);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_LOC_SAVE: local_save(hwnd); return 0;
        case IDC_LOC_CANCEL: DestroyWindow(hwnd); return 0;
        default: break;
        }
        return 0;
    case WM_DRAWITEM:
        if (draw_ownerdraw((const DRAWITEMSTRUCT*)lp)) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_CTLCOLORSTATIC:
        return static_color((HDC)wp, (HWND)lp);
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        card_reset(hwnd);
        s_localDlg = NULL;
        if (s_hwnd) {
            EnableWindow(s_hwnd, TRUE);
            SetForegroundWindow(s_hwnd);
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void local_dialog_open(void) {
    if (s_localDlg) { SetForegroundWindow(s_localDlg); return; }
    if (!s_hwnd) return;

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = LocalDlgProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSLocalCfg";
    wc.hbrBackground = s_bg;
    RegisterClassW(&wc);

    RECT pr;
    GetWindowRect(s_hwnd, &pr);
    int w = S(520), h = s_standalone ? S(320) : S(380);
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;

    EnableWindow(s_hwnd, FALSE);
    s_localDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LMSLocalCfg", L"本机设置",
                                 WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                                 x, y, w, h, s_hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (!s_localDlg) { EnableWindow(s_hwnd, TRUE); return; }

    if (!s_standalone) {
        CheckDlgButton(s_localDlg, s_cfg->role == ROLE_TEACHER ? IDC_LOC_TEACHER : IDC_LOC_STUDENT,
                       BST_CHECKED);
        WCHAR wh[128];
        u2w(s_cfg->link.host, wh, 128);
        SetDlgItemTextW(s_localDlg, IDC_LOC_HOST, wh);
    }
    SetDlgItemInt(s_localDlg, IDC_LOC_PORT, s_cfg->link.port, FALSE);
    WCHAR wt[64];
    u2w(s_cfg->link.token, wt, 64);
    SetDlgItemTextW(s_localDlg, IDC_LOC_TOKEN, wt);
    SetDlgItemInt(s_localDlg, IDC_LOC_HB, s_cfg->link.hb_sec, FALSE);

    ShowWindow(s_localDlg, SW_SHOW);
    SetForegroundWindow(s_localDlg);
}

/* ------------------------------------------------------------------ */
/* 一键时间源                                                          */
/* ------------------------------------------------------------------ */

static DWORD WINAPI timesrc_thread(LPVOID p) {
    (void)p;
    bool enabled = ntp_enable();

    char ip[46] = "";
    lms_teacher_local_ip(ip, sizeof(ip));

    int sent = 0;
    if (ip[0]) {
        lms_msg_t m;
        lms_msg_init(&m, LMS_T_CFG_SET);
        lms_msg_add(&m, "server.address", ip);
        lms_msg_add_int(&m, "server.port", 123);
        lms_msg_add(&m, "sync.force_enabled", "true");
        lms_msg_add(&m, "sync.sync_on_start", "true");
        sent = lms_teacher_send_cfg(NULL, 0, true, m.b.p);
        lms_msg_free(&m);
    }
    PostMessage(s_hwnd, WM_LMS_TIMESRC_DONE, enabled ? 1 : 0, (LPARAM)sent);
    return 0;
}

/* ------------------------------------------------------------------ */
/* 名单 / 签到                                                         */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* 导入方式：追加 / 清空后导入                                          */
/* ------------------------------------------------------------------ */

#define IMP_APPEND  0
#define IMP_REPLACE 1

static int   s_impMode = -1;        /* -1 未决，0 追加，1 替换，2 取消 */
static HWND  s_impDlg;
static WCHAR s_impInfo[168] = L"";

static LRESULT CALLBACK ImpModeProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        ensure_font();
        HWND t = mk_label_ex(hwnd, 0, L"这份名单要怎么处理？", 24, 22, 400, 24, 1);
        SendMessageW(t, WM_SETFONT, (WPARAM)s_fontBig, TRUE);
        mk_label_ex(hwnd, 0, s_impInfo, 24, 54, 400, 20, 3);
        mk_button_kind(hwnd, IDC_IMP_APPEND,  L"追加到现有名单", 24, 100, 168, 36, BTN_PRIMARY);
        mk_button_kind(hwnd, IDC_IMP_REPLACE, L"清空后导入",     216, 100, 120, 36, BTN_DANGER);
        mk_button(hwnd, IDC_IMP_CANCEL,  L"取消",           348, 100, 88, 36);
        return 0;
    }

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_IMP_APPEND:  s_impMode = IMP_APPEND;  DestroyWindow(hwnd); return 0;
        case IDC_IMP_REPLACE: s_impMode = IMP_REPLACE; DestroyWindow(hwnd); return 0;
        case IDC_IMP_CANCEL:  s_impMode = 2;           DestroyWindow(hwnd); return 0;
        }
        break;

    case WM_DRAWITEM:
        if (draw_ownerdraw((const DRAWITEMSTRUCT*)lp)) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_CTLCOLORSTATIC:
        return static_color((HDC)wp, (HWND)lp);

    case WM_CLOSE:
        s_impMode = 2;
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        s_impDlg = NULL;
        EnableWindow(s_hwnd, TRUE);
        SetForegroundWindow(s_hwnd);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* 返回 IMP_APPEND / IMP_REPLACE，取消返回 -1。
   用局部消息循环等结果：调用点拿到答案再继续选文件/解析，
   不会出现"先解析完再问"的两段式流程。 */
static int import_mode_prompt(const WCHAR* title) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = ImpModeProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = s_bg;
        wc.lpszClassName = L"LMSImpMode";
        RegisterClassW(&wc);
        registered = true;
    }

    _snwprintf(s_impInfo, 168, L"当前名单 %d 人。", lms_teacher_roster_count());
    s_impInfo[167] = L'\0';
    s_impMode = -1;

    RECT pr;
    GetWindowRect(s_hwnd, &pr);
    int w = S(460), h = S(210);
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;

    s_impDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LMSImpMode",
        title ? title : L"导入名单",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        x, y, w, h, s_hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (!s_impDlg) return -1;

    ShowWindow(s_impDlg, SW_SHOW);
    EnableWindow(s_hwnd, FALSE);
    SetForegroundWindow(s_impDlg);

    while (s_impMode < 0) {
        MSG m;
        if (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) { PostQuitMessage((int)m.wParam); break; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        } else {
            WaitMessage();
        }
    }

    if (IsWindow(s_impDlg)) DestroyWindow(s_impDlg);
    if (s_impMode == IMP_APPEND)  return IMP_APPEND;
    if (s_impMode == IMP_REPLACE) return IMP_REPLACE;
    return -1;
}

/* 导入成功/失败的统一收尾：刷新下拉框、列表和统计。 */
static void roster_applied(bool ok, const char* err, bool append, int added, int skipped) {
    if (!ok) {
        WCHAR werr[512];
        u2w(err ? err : "", werr, 512);
        MessageBoxW(s_hwnd, werr, L"导入失败", MB_ICONWARNING);
        return;
    }
    refresh_classes();
    students_load();
    s_lastVer = 0xFFFFFFFF;
    update_stats();

    WCHAR msg[256];
    if (append)
        _snwprintf(msg, 256, L"已追加 %d 人（跳过 %d 条重复），当前共 %d 人。",
                   added, skipped, lms_teacher_roster_count());
    else
        _snwprintf(msg, 256, L"名单已导入：%d 人。", lms_teacher_roster_count());
    msg[255] = 0;
    MessageBoxW(s_hwnd, msg, append ? L"追加成功" : L"导入成功", MB_ICONINFORMATION);
}

static void roster_import(void) {
    int mode = import_mode_prompt(L"导入名单");
    if (mode < 0) return;

    WCHAR file[MAX_PATH] = L"";
    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = s_hwnd;
    ofn.lpstrFilter = L"名单文件 (*.xlsx;*.csv;*.txt)\0*.xlsx;*.csv;*.txt\0"
                     L"Excel 工作簿 (*.xlsx)\0*.xlsx\0CSV 文本 (*.csv;*.txt)\0*.csv;*.txt\0"
                     L"所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = L"导入学生名单（班级,学号,姓名,IP,机号）";
    ofn.lpstrDefExt = L"xlsx";
    if (!GetOpenFileNameW(&ofn)) return;

    char apath[MAX_PATH * 2] = "";
    w2a_ansi(file, apath, sizeof(apath));

    int added = 0, skipped = 0;
    char err[256] = "";
    bool ok = lms_teacher_roster_load_mode(apath, mode == IMP_APPEND,
                                           &added, &skipped, err, sizeof(err));
    roster_applied(ok, err, mode == IMP_APPEND, added, skipped);
}

/* 从 Excel/WPS 粘贴：选中区域 Ctrl+C，点这里。走的就是 TSV 解析，
   和 CSV 导入等价，导入后同样落一份 roster.csv。 */
static void roster_paste(void) {
    int mode = import_mode_prompt(L"粘贴名单");
    if (mode < 0) return;

    int added = 0, skipped = 0;
    char err[256] = "";
    bool ok = lms_teacher_roster_paste_mode(mode == IMP_APPEND,
                                            &added, &skipped, err, sizeof(err));
    roster_applied(ok, err, mode == IMP_APPEND, added, skipped);
}

static void attend_start(void) {
    WCHAR wcls[64] = L"";
    int idx = (int)SendMessageW(s_cls, CB_GETCURSEL, 0, 0);
    if (idx >= 0) SendMessageW(s_cls, CB_GETLBTEXT, idx, (LPARAM)wcls);
    char cls[64] = "";
    w2u(wcls, cls, sizeof(cls));
    int mins = get_int(s_hwnd, IDC_LMS_DEADLINE, 20);
    if (mins < 1) mins = 1;
    if (mins > 180) mins = 180;

    char err[256] = "";
    int total = 0;
    if (lms_teacher_attend_start(cls, mins * 60, &total, err, sizeof(err))) {
        /* 签到开始后列表自动切到本班，老师不用再点一次 */
        strncpy(s_view_cls, cls, sizeof(s_view_cls) - 1);
        s_view_cls[sizeof(s_view_cls) - 1] = '\0';
        update_view_button();
        refresh_list();
        update_stats();

        s_lastVer = 0xFFFFFFFF;
        WCHAR w[256];
        /* wcls 已经是宽字符班级名。用 %hs 会把 UTF-8 当 ANSI 解释，中文变乱码 */
        _snwprintf(w, 256, L"已开启 %ls 签到，名单 %d 人，超时 %d 分钟。", wcls, total, mins);
        w[255] = 0;
        MessageBoxW(s_hwnd, w, L"签到已开启", MB_ICONINFORMATION);
    } else {
        WCHAR we[512];
        u2w(err, we, 512);
        MessageBoxW(s_hwnd, we, L"无法开始签到", MB_ICONWARNING);
    }
}

static void attend_export(void) {
    char acls[32] = "";
    lms_teacher_attend_class(acls, sizeof(acls));
    if (!acls[0]) {
        WCHAR wc[64] = L"";
        int idx = (int)SendMessageW(s_cls, CB_GETCURSEL, 0, 0);
        if (idx >= 0) SendMessageW(s_cls, CB_GETLBTEXT, idx, (LPARAM)wc);
        w2u(wc, acls, sizeof(acls));
    }
    if (!acls[0]) {
        MessageBoxW(s_hwnd, L"请先选择班级或开始签到。", L"提示", MB_ICONINFORMATION);
        return;
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    WCHAR file[MAX_PATH];
    WCHAR wcls[64] = L"";
    u2w(acls, wcls, 64);
    _snwprintf(file, MAX_PATH, L"签到-%ls-%04d%02d%02d.csv",
               wcls, st.wYear, st.wMonth, st.wDay);
    file[MAX_PATH - 1] = 0;
    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = s_hwnd;
    ofn.lpstrFilter = L"CSV (*.csv)\0*.csv\0所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = L"导出签到结果";
    ofn.lpstrDefExt = L"csv";
    if (!GetSaveFileNameW(&ofn)) return;

    char apath[MAX_PATH * 2] = "";
    w2a_ansi(file, apath, sizeof(apath));
    char err[256] = "";
    if (lms_teacher_export(apath, acls, err, sizeof(err))) {
        MessageBoxW(s_hwnd, L"已导出。", L"完成", MB_ICONINFORMATION);
    } else {
        WCHAR we[512];
        u2w(err, we, 512);
        MessageBoxW(s_hwnd, we, L"导出失败", MB_ICONWARNING);
    }
}

/* ------------------------------------------------------------------ */
/* 签到明细：未到（未签到 + 缺席）与已签到分栏                            */
/* ------------------------------------------------------------------ */

static HWND  s_detail;
static HWND  s_dTitle, s_dMissLbl, s_dDoneLbl;
static HWND  s_dMissList, s_dDoneList;
static int    s_dMissCard = -1, s_dDoneCard = -1;
static DWORD s_detailVer;
static lms_attend_row_t s_dRows[LMS_MAX_ROSTER];

static void detail_fill(void) {
    if (!s_detail) return;

    int sg = 0, pd = 0, ab = 0;
    int n = lms_teacher_attend_rows(s_dRows, LMS_MAX_ROSTER, &sg, &pd, &ab);

    char cls[32] = "";
    lms_teacher_attend_class(cls, sizeof(cls));
    WCHAR wcls[64] = L"";
    u2w(cls, wcls, 64);

    WCHAR w[192];
    if (cls[0])
        _snwprintf(w, 192, L"%ls · 签到明细（总 %d 人）", wcls, n);
    else
        _snwprintf(w, 192, L"签到明细（尚未开始签到）");
    w[191] = 0;
    SetWindowTextW(s_dTitle, w);

    _snwprintf(w, 192, L"未到 %d 人（未签到 %d / 缺席 %d）", pd + ab, pd, ab);
    w[191] = 0;
    SetWindowTextW(s_dMissLbl, w);

    _snwprintf(w, 192, L"已签到 %d 人", sg);
    w[191] = 0;
    SetWindowTextW(s_dDoneLbl, w);

    SendMessageW(s_dMissList, WM_SETREDRAW, FALSE, 0);
    SendMessageW(s_dDoneList, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(s_dMissList);
    ListView_DeleteAllItems(s_dDoneList);

    for (int i = 0; i < n; i++) {
        lms_attend_row_t* r = &s_dRows[i];
        bool done = (r->state == LMS_CK_DONE);
        HWND list = done ? s_dDoneList : s_dMissList;

        WCHAR wn[64] = L"", ws[64] = L"", wm[64] = L"", wx[32] = L"";
        u2w(r->name, wn, 64);
        u2w(r->sid, ws, 64);
        u2w(r->seat, wm, 64);

        const WCHAR* st;
        if (done) st = L"已签到";
        else if (r->state == LMS_CK_ABSENT) st = L"缺席";
        else st = r->online ? L"未签到" : L"未到（未上线）";

        if (done) {
            if (r->at[0]) u2w(r->at, wx, 32); else wcscpy(wx, L"-");
        }

        LVITEMW it;
        ZeroMemory(&it, sizeof(it));
        it.mask = LVIF_TEXT;
        it.iItem = ListView_GetItemCount(list);
        it.pszText = wn;
        int row = ListView_InsertItem(list, &it);
        ListView_SetItemText(list, row, 1, ws);
        ListView_SetItemText(list, row, 2, wm);
        ListView_SetItemText(list, row, 3, (LPWSTR)(done ? wx : st));
    }

    SendMessageW(s_dMissList, WM_SETREDRAW, TRUE, 0);
    SendMessageW(s_dDoneList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(s_dMissList, NULL, TRUE);
    InvalidateRect(s_dDoneList, NULL, TRUE);
}

static void detail_copy_miss(void) {
    static WCHAR buf[32768];
    int o = _snwprintf(buf, 32768, L"姓名\t学号\t机号\t状态\r\n");
    if (o < 0) o = 0;

    int n = ListView_GetItemCount(s_dMissList);
    for (int i = 0; i < n && o < 32000; i++) {
        WCHAR a[64] = L"", b[64] = L"", c[64] = L"", d[64] = L"";
        ListView_GetItemText(s_dMissList, i, 0, a, 64);
        ListView_GetItemText(s_dMissList, i, 1, b, 64);
        ListView_GetItemText(s_dMissList, i, 2, c, 64);
        ListView_GetItemText(s_dMissList, i, 3, d, 64);
        int k = _snwprintf(buf + o, (size_t)(32768 - o), L"%s\t%s\t%s\t%s\r\n", a, b, c, d);
        if (k < 0) break;
        o += k;
    }
    if (o > 32767) o = 32767;
    buf[o] = 0;

    if (!OpenClipboard(s_detail)) return;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, ((size_t)o + 1) * sizeof(WCHAR));
    if (h) {
        void* p = GlobalLock(h);
        if (p) {
            memcpy(p, buf, ((size_t)o + 1) * sizeof(WCHAR));
            GlobalUnlock(h);
            SetClipboardData(CF_UNICODETEXT, h);
        } else {
            GlobalFree(h);
        }
    }
    CloseClipboard();
}

static void layout_detail(HWND hwnd) {
    if (!hwnd) return;
    RECT rc;
    GetClientRect(hwnd, &rc);
    int W = rc.right, H = rc.bottom;
    int m = S(16);
    int top = S(56);
    int footer = S(52);
    int cardH = H - top - m - footer;
    if (cardH < S(180)) cardH = S(180);
    int cardW = (W - m * 3) / 2;
    int leftX = m;
    int rightX = m + cardW + m;

    MoveWindow(s_dTitle, S(20), S(16), W - S(40), S(26), TRUE);
    card_move_px(hwnd, s_dMissCard, leftX, top, leftX + cardW, top + cardH);
    card_move_px(hwnd, s_dDoneCard, rightX, top, rightX + cardW, top + cardH);

    MoveWindow(s_dMissLbl, leftX + S(16), top + S(12), cardW - S(32), S(22), TRUE);
    MoveWindow(s_dMissList, leftX + S(16), top + S(42), cardW - S(32), cardH - S(58), TRUE);
    MoveWindow(s_dDoneLbl, rightX + S(16), top + S(12), cardW - S(32), S(22), TRUE);
    MoveWindow(s_dDoneList, rightX + S(16), top + S(42), cardW - S(32), cardH - S(58), TRUE);

    int by = H - m - S(34);
    MoveWindow(GetDlgItem(hwnd, IDC_ATT_D_COPY), m, by, S(150), S(34), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_ATT_D_EXPORT), m + S(162), by, S(110), S(34), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_ATT_D_CLOSE), W - m - S(96), by, S(96), S(34), TRUE);
}

static LRESULT CALLBACK DetailProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint_cards(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CREATE: {
        card_reset(hwnd);
        ensure_font();
        s_dTitle = mk_label_ex(hwnd, IDC_ATT_D_TITLE, L"签到明细", 20, 16, 700, 26, 1);
        SendMessageW(s_dTitle, WM_SETFONT, (WPARAM)s_fontBig, TRUE);

        s_dMissCard = mk_group(hwnd, 0, L"", 16, 56, 380, 400);
        s_dDoneCard = mk_group(hwnd, 0, L"", 412, 56, 380, 400);

        s_dMissLbl = mk_label_ex(hwnd, IDC_ATT_D_MISS_LBL, L"未到 0 人", 32, 68, 340, 22, 1);
        SendMessageW(s_dMissLbl, WM_SETFONT, (WPARAM)s_fontTitle, TRUE);

        s_dMissList = CreateWindowExW(0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SINGLESEL,
            32, 98, 350, 340, hwnd, (HMENU)(INT_PTR)IDC_ATT_D_MISS_LIST,
            GetModuleHandleW(NULL), NULL);
        SendMessageW(s_dMissList, WM_SETFONT, (WPARAM)s_font, TRUE);
        style_list(s_dMissList);

        s_dDoneLbl = mk_label_ex(hwnd, IDC_ATT_D_DONE_LBL, L"已签到 0 人", 428, 68, 340, 22, 1);
        SendMessageW(s_dDoneLbl, WM_SETFONT, (WPARAM)s_fontTitle, TRUE);

        s_dDoneList = CreateWindowExW(0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SINGLESEL,
            428, 98, 350, 340, hwnd, (HMENU)(INT_PTR)IDC_ATT_D_DONE_LIST,
            GetModuleHandleW(NULL), NULL);
        SendMessageW(s_dDoneList, WM_SETFONT, (WPARAM)s_font, TRUE);
        style_list(s_dDoneList);

        struct { const WCHAR* t; int w; } cols[] = {
            { L"姓名", 82 }, { L"学号", 88 }, { L"机号", 70 }, { L"状态", 96 }
        };
        for (int c = 0; c < 4; c++) {
            LVCOLUMNW col;
            ZeroMemory(&col, sizeof(col));
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.pszText = (LPWSTR)cols[c].t;
            col.cx = S(cols[c].w);
            col.iSubItem = c;
            ListView_InsertColumn(s_dMissList, c, &col);
        }
        for (int c = 0; c < 3; c++) {
            LVCOLUMNW col;
            ZeroMemory(&col, sizeof(col));
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.pszText = (LPWSTR)cols[c].t;
            col.cx = S(cols[c].w);
            col.iSubItem = c;
            ListView_InsertColumn(s_dDoneList, c, &col);
        }
        {
            LVCOLUMNW col;
            ZeroMemory(&col, sizeof(col));
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.pszText = (LPWSTR)L"签到时间";
            col.cx = S(96);
            col.iSubItem = 3;
            ListView_InsertColumn(s_dDoneList, 3, &col);
        }

        mk_button_kind(hwnd, IDC_ATT_D_COPY,   L"复制未到名单", 16, 460, 150, 34, BTN_PRIMARY);
        mk_button(hwnd, IDC_ATT_D_EXPORT, L"导出 CSV",     180, 460, 110, 34);
        mk_button(hwnd, IDC_ATT_D_CLOSE,  L"关闭",         654, 460, 96, 34);

        layout_detail(hwnd);
        return 0;
    }

    case WM_SIZE:
        layout_detail(hwnd);
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_ATT_D_COPY:   detail_copy_miss(); return 0;
        case IDC_ATT_D_EXPORT: DestroyWindow(hwnd); attend_export(); return 0;
        case IDC_ATT_D_CLOSE:  DestroyWindow(hwnd); return 0;
        }
        break;

    case WM_DRAWITEM:
        if (draw_ownerdraw((const DRAWITEMSTRUCT*)lp)) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_NOTIFY:
        if (((LPNMHDR)lp)->code == NM_CUSTOMDRAW) {
            HWND h = ((LPNMHDR)lp)->hwndFrom;
            if (h == s_dMissList || h == s_dDoneList) return list_customdraw(lp);
            if (h == ListView_GetHeader(s_dMissList) ||
                h == ListView_GetHeader(s_dDoneList)) return header_customdraw(lp);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_TIMER:
        if (wp == 1) {
            DWORD v = lms_teacher_version();
            if (v != s_detailVer) {
                s_detailVer = v;
                detail_fill();
            }
        }
        return 0;

    case WM_CTLCOLORSTATIC: {
        LRESULT br = static_color((HDC)wp, (HWND)lp);
        if ((HWND)lp == s_dMissLbl) SetTextColor((HDC)wp, CLR_DANGER);
        else if ((HWND)lp == s_dDoneLbl) SetTextColor((HDC)wp, CLR_SUCCESS);
        return br;
    }

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        card_reset(hwnd);
        KillTimer(hwnd, 1);
        s_detail = NULL;
        s_dTitle = s_dMissLbl = s_dDoneLbl = NULL;
        s_dMissList = s_dDoneList = NULL;
        s_dMissCard = s_dDoneCard = -1;
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void attend_detail_open(void) {
    if (s_detail) {
        ShowWindow(s_detail, SW_SHOW);
        SetForegroundWindow(s_detail);
        return;
    }

    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = DetailProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = s_bg;
        wc.lpszClassName = L"LMSAttendDetail";
        RegisterClassW(&wc);
        registered = true;
    }

    RECT pr;
    GetWindowRect(s_hwnd, &pr);
    int w = S(820), h = S(600);
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;

    s_detail = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LMSAttendDetail", L"签到明细",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                               x, y, w, h, s_hwnd, NULL,
                               GetModuleHandleW(NULL), NULL);
    if (!s_detail) return;

    ShowWindow(s_detail, SW_SHOW);
    SetForegroundWindow(s_detail);

    s_detailVer = 0xFFFFFFFF;
    detail_fill();
    SetTimer(s_detail, 1, 1000, NULL);
}

/* ------------------------------------------------------------------ */
/* 消息发送                                                            */
/* ------------------------------------------------------------------ */

static void send_message(bool all) {
    char title[LMS_MAX_TITLE] = "", body[LMS_MAX_BODY] = "";
    get_text_utf8(s_hwnd, IDC_LMS_MSG_TITLE, title, sizeof(title));
    get_text_utf8(s_hwnd, IDC_LMS_MSG_BODY, body, sizeof(body));
    if (!title[0]) strcpy(title, "教师消息");
    if (!body[0]) {
        MessageBoxW(s_hwnd, L"消息内容不能为空。", L"提示", MB_ICONINFORMATION);
        return;
    }

    char ips[256][46];
    int nip = 0;
    if (!all) {
        collect_selected(ips, 256);
        for (nip = 0; nip < 256 && ips[nip][0]; nip++) {}
        if (nip == 0) {
            MessageBoxW(s_hwnd, L"请先在列表里选中学生（可多选）。", L"提示", MB_ICONINFORMATION);
            return;
        }
    }

    const char* ipp[256];
    for (int i = 0; i < nip; i++) ipp[i] = ips[i];

    bool ack = checked(s_hwnd, IDC_LMS_MSG_ACK);
    int n = lms_teacher_send_msg(ipp, nip, all, title, body, ack);
    if (n <= 0) {
        MessageBoxW(s_hwnd, L"没有在线学生收到这条消息，请检查目标是否在线。",
                    L"提示", MB_ICONINFORMATION);
        return;
    }
    refresh_msg_stat();
}

/* 撤回最近一条消息：学生端收到 MSG_CLEAR 后按 id+session 关掉卡片。 */
static void recall_message(void) {
    lms_msg_info_t mi;
    if (!lms_teacher_last_msg(&mi)) {
        MessageBoxW(s_hwnd, L"没有可撤回的消息。", L"提示", MB_ICONINFORMATION);
        return;
    }
    if (mi.state == LMS_REC_EXPIRED) {
        MessageBoxW(s_hwnd, L"最近一条消息已超过 10 分钟，不能撤回了。",
                    L"提示", MB_ICONINFORMATION);
        return;
    }
    if (mi.state == LMS_REC_CLOSED) {
        MessageBoxW(s_hwnd, L"学生都已经点过确认，卡片已经关闭，不需要撤回。",
                    L"提示", MB_ICONINFORMATION);
        return;
    }
    if (mi.state == LMS_REC_REVOKING) {
        MessageBoxW(s_hwnd, L"这条消息正在撤回中，请等结果。",
                    L"提示", MB_ICONINFORMATION);
        return;
    }

    /* 撤回会让正在等确认的学生立刻能继续操作，属于不可逆动作，先确认 */
    /* mi.title 是 UTF-8：用 %hs 会被当成 ANSI 逐字节解释，中文变乱码（同 2185 行） */
    WCHAR wt[LMS_MAX_TITLE];
    u2w(mi.title[0] ? mi.title : "最近一条消息", wt, LMS_MAX_TITLE);
    WCHAR q[LMS_MAX_TITLE + 64];
    _snwprintf(q, LMS_MAX_TITLE + 64, L"撤回「%ls」？\n\n已经弹出的学生端弹窗会立刻关闭。", wt);
    q[LMS_MAX_TITLE + 63] = 0;
    if (MessageBoxW(s_hwnd, q, L"确认撤回", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;

    int n = lms_teacher_recall_last();
    if (n < 0) {
        MessageBoxW(s_hwnd, L"撤回失败：没有可撤回的记录。", L"提示", MB_ICONWARNING);
        return;
    }
    refresh_msg_stat();
}

/* ------------------------------------------------------------------ */
/* 主窗口                                                              */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* 页签容器：三个子页面各自持有控件                                    */
/* ------------------------------------------------------------------ */

static LRESULT CALLBACK PageProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    /* 子页面里的按钮/列表通知要转给主窗口统一处理 */
    case WM_COMMAND:
    case WM_NOTIFY:
    case WM_DRAWITEM:
        return SendMessageW(GetParent(hwnd), msg, wp, lp);
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint_cards(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        LRESULT br = static_color((HDC)wp, (HWND)lp);
        if ((HWND)lp == s_attStat && s_missCount > 0)
            SetTextColor((HDC)wp, CLR_DANGER);
        return br;
    }
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static HWND mk_page(HWND parent, int id) {
    return CreateWindowExW(0, L"LMSPage", L"", WS_CHILD | WS_CLIPCHILDREN,
                           0, 0, 100, 100, parent, (HMENU)(INT_PTR)id,
                           GetModuleHandleW(NULL), NULL);
}

static void layout_pages(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int navH = S(56);
    if (navH < S(44)) navH = S(44);
    MoveWindow(s_nav, 0, 0, rc.right, navH, TRUE);

    int w = rc.right;
    int h = rc.bottom - navH;
    if (w < S(200)) w = S(200);
    if (h < S(120)) h = S(120);

    HWND pages[LMS_TABS] = { s_pageAtt, s_pageStu, s_pageUpd, s_pageSys };
    for (int i = 0; i < LMS_TABS; i++) {
        if (pages[i]) MoveWindow(pages[i], 0, navH, w, h, TRUE);
    }
}

static void show_page(int idx) {
    HWND pages[LMS_TABS] = { s_pageAtt, s_pageStu, s_pageUpd, s_pageSys };
    for (int i = 0; i < LMS_TABS; i++) {
        if (!pages[i]) continue;
        ShowWindow(pages[i], i == idx ? SW_SHOW : SW_HIDE);
        if (i == idx) InvalidateRect(pages[i], NULL, TRUE);
    }
    s_navSel = idx;
    if (s_nav) InvalidateRect(s_nav, NULL, FALSE);
    if (idx == 1) students_load();
}

/* ------------------------------------------------------------------ */
/* 页一：上课管理                                                      */
/* ------------------------------------------------------------------ */

static void layout_att(void) {
    if (!s_pageAtt) return;
    RECT rc;
    GetClientRect(s_pageAtt, &rc);
    int W = rc.right, H = rc.bottom;
    int m = S(16), gap = S(16);
    int rowH = S(30);
    int listTop = m + rowH + gap;
    int bottomH = S(196);
    int bottomY = H - m - bottomH;
    int midH = bottomY - gap - listTop;
    if (midH < S(200)) midH = S(200);

    int msgW = S(320);
    int msgX = W - m - msgW;
    int listW = msgX - gap - m;
    if (listW < S(240)) listW = S(240);

    HWND btn = GetDlgItem(s_pageAtt, IDC_LMS_BTN_REFRESH);
    if (btn) MoveWindow(btn, m, m, S(88), rowH, TRUE);
    MoveWindow(s_stat, m + S(88) + S(12), m + S(4), W - (m + S(88) + S(12)) - m, S(22), TRUE);

    MoveWindow(s_list, m, listTop, listW, midH, TRUE);
    fit_list_columns(s_list, k_attColW, 10, 100);
    card_move_px(s_pageAtt, s_msgGroup, msgX, listTop, msgX + msgW, listTop + midH);

    int cx = msgX + S(16), cw = msgW - S(32);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_TITLE_LBL), cx, listTop + S(44), S(36), S(20), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_TITLE), cx + S(40), listTop + S(40), cw - S(40), S(28), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_BODY_LBL), cx, listTop + S(80), S(36), S(20), TRUE);

    int ackY = listTop + midH - S(84);
    int bodyTop = listTop + S(100);
    int bodyH = ackY - S(12) - bodyTop;
    if (bodyH < S(60)) bodyH = S(60);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_BODY), cx, bodyTop, cw, bodyH, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_ACK), cx, ackY, cw, S(22), TRUE);

    /* 三个按钮等分：发给选中 / 全体广播 / 撤回。
       窗口尺寸变化时这里会重排，新增按钮必须一并排进来，否则会停在
       build_att 写死的坐标上、和另两个错位。 */
    int btnY = listTop + midH - S(54);
    int bgap = S(8);
    int bw = (cw - bgap * 2) / 3;
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_SEND_SEL), cx, btnY, bw, S(32), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_SEND_ALL), cx + bw + bgap, btnY, bw, S(32), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_RECALL),
               cx + (bw + bgap) * 2, btnY, bw, S(32), TRUE);
    MoveWindow(s_msgStat, cx, listTop + midH - S(20), cw, S(16), TRUE);

    card_move_px(s_pageAtt, s_attGroup, m, bottomY, W - m, bottomY + bottomH);
    int ax = m + S(16);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_CLS_LBL), ax, bottomY + S(50), S(32), S(20), TRUE);
    MoveWindow(s_cls, ax + S(36), bottomY + S(45), S(150), S(200), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_CLASS_SWITCH), ax + S(194), bottomY + S(45), S(96), S(30), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_DEADLINE_LBL), ax + S(306), bottomY + S(50), S(32), S(20), TRUE);
    MoveWindow(s_deadline, ax + S(342), bottomY + S(45), S(56), S(30), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MIN_LBL), ax + S(404), bottomY + S(50), S(28), S(20), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_ATT_MISS),
               W - m - S(16) - S(120), bottomY + S(45), S(120), S(30), TRUE);

    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_ATT_START), ax, bottomY + S(92), S(112), S(32), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_ATT_STOP), ax + S(124), bottomY + S(92), S(112), S(32), TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_EXPORT), ax + S(248), bottomY + S(92), S(112), S(32), TRUE);
    MoveWindow(s_attStat, ax, bottomY + S(136), W - m * 2 - S(32), S(20), TRUE);
    MoveWindow(s_event, ax, bottomY + S(160), W - m * 2 - S(32), S(18), TRUE);
}

static void build_att(HWND page) {
    card_reset(page);
    mk_button(page, IDC_LMS_BTN_REFRESH, L"刷新", 16, 16, 88, 30);
    s_stat = mk_label_ex(page, IDC_LMS_STAT, L"正在加载…", 116, 20, 400, 22, 1);

    s_list = CreateWindowExW(0, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SHOWSELALWAYS,
        16, 62, 700, 380, page, (HMENU)(INT_PTR)IDC_LMS_LIST, GetModuleHandleW(NULL), NULL);
    SendMessageW(s_list, WM_SETFONT, (WPARAM)s_font, TRUE);
    style_list(s_list);

    const WCHAR* cn[10] = { L"状态", L"机器名", L"IP", L"班级", L"姓名",
                            L"学号", L"签到", L"消息", L"偏差", L"心跳" };
    for (int i = 0; i < 10; i++) {
        LVCOLUMNW c;
        ZeroMemory(&c, sizeof(c));
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        c.pszText = (LPWSTR)cn[i];
        c.cx = S(k_attColW[i]);
        c.iSubItem = i;
        ListView_InsertColumn(s_list, i, &c);
    }

    s_msgGroup = mk_group(page, 0, L"消息推送", 800, 62, 320, 380);
    mk_label(page, IDC_LMS_MSG_TITLE_LBL, L"标题", 816, 106, 36, 20);
    HWND hTitle = mk_edit(page, IDC_LMS_MSG_TITLE, 856, 102, 248, 28, 0);
    mk_label(page, IDC_LMS_MSG_BODY_LBL, L"正文", 816, 142, 36, 20);
    HWND hBody = mk_edit(page, IDC_LMS_MSG_BODY, 816, 162, 288, 200,
                         ES_MULTILINE | ES_WANTRETURN | WS_VSCROLL);
    /* 缓冲区是按字节算的（LMS_MAX_TITLE=96 / LMS_MAX_BODY=1800），输入框限制
       按字符算。不设限的话，超长中文会让 w2u 转换失败：标题静默变"教师消息"，
       正文弹"内容不能为空"，用户完全看不出是长度问题。30/590 个汉字正好落在
       缓冲区容量内，留出余量。 */
    SendMessageW(hTitle, EM_SETLIMITTEXT, 30, 0);
    SendMessageW(hBody, EM_SETLIMITTEXT, 590, 0);
    HWND ack = mk_check(page, IDC_LMS_MSG_ACK, L"需要学生点「确认」才放行", 816, 380, 288, 22);
    SendMessageW(ack, BM_SETCHECK, BST_CHECKED, 0);
    /* 三个按钮等宽一行：撤回只作用于最近一条发送，位置放在发送旁边，
       避免老师发错后还要去别处找。 */
    mk_button_kind(page, IDC_LMS_BTN_SEND_SEL, L"发给选中", 816, 410, 92, 32, BTN_PRIMARY);
    mk_button(page, IDC_LMS_BTN_SEND_ALL, L"全体广播", 916, 410, 92, 32);
    mk_button(page, IDC_LMS_BTN_RECALL, L"撤回", 1016, 410, 92, 32);
    s_msgStat = mk_label_ex(page, IDC_LMS_MSG_STAT, L"未发送消息", 816, 446, 288, 16, 3);

    s_attGroup = mk_group(page, 0, L"课堂签到", 16, 508, 1040, 196);
    mk_label(page, IDC_LMS_CLS_LBL, L"班级", 32, 558, 32, 20);
    s_cls = mk_combo(page, IDC_LMS_CLS, 68, 553, 150, 200);
    mk_button(page, IDC_LMS_BTN_CLASS_SWITCH, L"切换班级", 226, 553, 96, 30);
    mk_label(page, IDC_LMS_DEADLINE_LBL, L"截止", 338, 558, 32, 20);
    s_deadline = mk_edit(page, IDC_LMS_DEADLINE, 374, 553, 56, 30, ES_NUMBER);
    SetDlgItemInt(page, IDC_LMS_DEADLINE, 20, FALSE);
    mk_label(page, IDC_LMS_MIN_LBL, L"分钟", 436, 558, 28, 20);

    mk_button_kind(page, IDC_LMS_BTN_ATT_START, L"开始签到", 32, 600, 112, 32, BTN_PRIMARY);
    mk_button_kind(page, IDC_LMS_BTN_ATT_STOP, L"结束签到", 156, 600, 112, 32, BTN_DANGER);
    mk_button(page, IDC_LMS_BTN_EXPORT, L"导出结果", 280, 600, 112, 32);
    s_attStat = mk_label_ex(page, IDC_LMS_ATT_STAT, L"尚未开始签到", 32, 644, 760, 20, 1);
    mk_button(page, IDC_LMS_BTN_ATT_MISS, L"未到 0 人", 808, 553, 120, 30);
    s_event = mk_label_ex(page, IDC_LMS_EVENT, L"", 32, 668, 1000, 18, 3);

}

/* ------------------------------------------------------------------ */
/* 页二：学生管理                                                      */
/* ------------------------------------------------------------------ */

static void layout_stu(void) {
    if (!s_pageStu) return;
    RECT rc;
    GetClientRect(s_pageStu, &rc);
    int W = rc.right, H = rc.bottom;
    int m = S(16), gap = S(16);
    int rowH = S(30);

    int contentW = W - m * 2;
    int maxW = S(1100);
    if (contentW > maxW) contentW = maxW;
    int x = (W - contentW) / 2;

    int tableTop = m + rowH + S(8) + rowH + gap;
    int tableH = H - tableTop - S(40);
    if (tableH < S(160)) tableH = S(160);

    HWND b1 = GetDlgItem(s_pageStu, IDC_LMS_BTN_ROSTER);
    HWND b2 = GetDlgItem(s_pageStu, IDC_LMS_BTN_PASTE);
    HWND b3 = GetDlgItem(s_pageStu, IDC_LMS_BTN_STU_ADD);
    HWND b4 = GetDlgItem(s_pageStu, IDC_LMS_BTN_STU_EDIT);
    HWND b5 = GetDlgItem(s_pageStu, IDC_LMS_BTN_STU_DEL);
    if (b1) MoveWindow(b1, x, m, S(96), rowH, TRUE);
    if (b2) MoveWindow(b2, x + S(104), m, S(96), rowH, TRUE);
    if (b3) MoveWindow(b3, x + S(224), m, S(88), rowH, TRUE);
    if (b4) MoveWindow(b4, x + S(320), m, S(72), rowH, TRUE);
    if (b5) MoveWindow(b5, x + S(400), m, S(72), rowH, TRUE);

    MoveWindow(GetDlgItem(s_pageStu, IDC_LMS_STU_CLS_LBL), x, m + rowH + S(13), S(32), S(20), TRUE);
    MoveWindow(s_stuFilter, x + S(36), m + rowH + S(8), S(180), S(200), TRUE);
    MoveWindow(GetDlgItem(s_pageStu, IDC_LMS_STU_HINT), x + S(232), m + rowH + S(13),
               contentW - S(232), S(20), TRUE);

    MoveWindow(s_stuList, x, tableTop, contentW, tableH, TRUE);
    fit_list_columns(s_stuList, k_stuColW, 5, 100);
    MoveWindow(s_stuStat, x, H - S(26), contentW, S(20), TRUE);
}

static void build_stu(HWND page) {
    mk_button_kind(page, IDC_LMS_BTN_ROSTER, L"导入名单", 16, 16, 96, 30, BTN_PRIMARY);
    mk_button(page, IDC_LMS_BTN_PASTE,    L"粘贴名单", 120, 16, 96, 30);
    mk_button(page, IDC_LMS_BTN_STU_ADD,  L"新增学生", 240, 16, 88, 30);
    mk_button(page, IDC_LMS_BTN_STU_EDIT, L"编辑",     336, 16, 72, 30);
    mk_button_kind(page, IDC_LMS_BTN_STU_DEL, L"删除", 416, 16, 72, 30, BTN_DANGER);

    mk_label(page, IDC_LMS_STU_CLS_LBL, L"班级", 16, 59, 32, 20);
    s_stuFilter = mk_combo(page, IDC_LMS_STU_FILTER, 52, 54, 180, 200);

    mk_label_ex(page, IDC_LMS_STU_HINT,
                L"双击一行可编辑；筛选只影响显示，不影响签到名单。",
                248, 59, 500, 20, 3);

    s_stuList = CreateWindowExW(0, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SINGLESEL,
        16, 100, 700, 300, page, (HMENU)(INT_PTR)IDC_LMS_STU_LIST,
        GetModuleHandleW(NULL), NULL);
    SendMessageW(s_stuList, WM_SETFONT, (WPARAM)s_font, TRUE);
    style_list(s_stuList);

    const WCHAR* cn[5] = { L"班级", L"学号", L"姓名", L"IP", L"机号" };
    for (int i = 0; i < 5; i++) {
        LVCOLUMNW c;
        ZeroMemory(&c, sizeof(c));
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        c.pszText = (LPWSTR)cn[i];
        c.cx = S(k_stuColW[i]);
        c.iSubItem = i;
        ListView_InsertColumn(s_stuList, i, &c);
    }

    s_stuStat = mk_label_ex(page, IDC_LMS_STU_STAT, L"", 16, 0, 400, 20, 3);
}

/* ------------------------------------------------------------------ */
/* 页三：系统设置                                                      */
/* ------------------------------------------------------------------ */

static int  s_sysCard = -1, s_aboutCard = -1;
static HWND s_sysDesc[3];
static HWND s_sysAbout[3];

static void layout_sys(void) {
    if (!s_pageSys) return;
    RECT rc;
    GetClientRect(s_pageSys, &rc);
    int W = rc.right;
    int cardW = S(760);
    if (cardW > W - S(32)) cardW = W - S(32);
    if (cardW < S(400)) cardW = S(400);
    int x = (W - cardW) / 2;

    card_move_px(s_pageSys, s_sysCard, x, S(16), x + cardW, S(206));
    card_move_px(s_pageSys, s_aboutCard, x, S(222), x + cardW, S(332));

    MoveWindow(GetDlgItem(s_pageSys, IDC_LMS_BTN_CFG), x + S(16), S(60), S(128), S(34), TRUE);
    MoveWindow(GetDlgItem(s_pageSys, IDC_LMS_BTN_TIMESRC), x + S(156), S(60), S(128), S(34), TRUE);
    MoveWindow(GetDlgItem(s_pageSys, IDC_LMS_BTN_LOCALCFG), x + S(296), S(60), S(128), S(34), TRUE);

    for (int i = 0; i < 3; i++) {
        if (s_sysDesc[i])
            MoveWindow(s_sysDesc[i], x + S(16), S(112 + i * 24), cardW - S(32), S(20), TRUE);
    }
    for (int i = 0; i < 3; i++) {
        if (s_sysAbout[i])
            MoveWindow(s_sysAbout[i], x + S(16), S(250 + i * 24), cardW - S(32), S(20), TRUE);
    }
}

static void build_sys(HWND page) {
    card_reset(page);
    s_sysCard = mk_group(page, IDC_LMS_SYS_GROUP, L"教师端设置", 16, 16, 760, 190);
    mk_button_kind(page, IDC_LMS_BTN_CFG,      L"远程配置",   32, 60, 128, 34, BTN_PRIMARY);
    mk_button(page, IDC_LMS_BTN_TIMESRC,  L"一键时间源", 172, 60, 128, 34);
    mk_button(page, IDC_LMS_BTN_LOCALCFG, L"本机设置",   312, 60, 128, 34);

    s_sysDesc[0] = mk_label_ex(page, 0, L"远程配置：给选中/全部学生批量下发时间、水印、网络防护、进程守护参数。",
                               32, 112, 720, 20, 3);
    s_sysDesc[1] = mk_label_ex(page, 0, L"一键时间源：把本机设为 NTP 源，并把地址广播给全班。",
                               32, 136, 720, 20, 3);
    s_sysDesc[2] = mk_label_ex(page, 0, L"本机设置：监听端口与共享密钥，改完需重启 teacher.exe。",
                               32, 160, 720, 20, 3);

    s_aboutCard = mk_group(page, 0, L"关于", 16, 222, 760, 110);
    s_sysAbout[0] = mk_label(page, 0, L"机房管理（教师端）· 独立程序 teacher.exe", 32, 250, 500, 20);
    /* 版本号与学生端同源（version.h），两边不会漂 */
    WCHAR wver[64] = L"";
    _snwprintf(wver, 64, L"版本 %u.%u.%u.%u",
               APP_VER_MAJOR, APP_VER_MINOR, APP_VER_PATCH, APP_VER_BUILD);
    wver[63] = L'\0';
    s_sysAbout[1] = mk_label_ex(page, 0, wver, 32, 274, 700, 20, 3);
    s_sysAbout[2] = mk_label_ex(page, 0, L"名单库：%ProgramData%\\LANTimeSync\\roster.db",
                                32, 298, 700, 20, 3);

    layout_sys();
}

/* ------------------------------------------------------------------ */
/* 学生管理的数据与操作                                                */
/* ------------------------------------------------------------------ */

static void stu_fill_filter(void) {
    if (!s_stuFilter) return;

    char cur[32] = "";
    int sel = (int)SendMessageW(s_stuFilter, CB_GETCURSEL, 0, 0);
    if (sel > 0) {
        WCHAR w[64] = L"";
        SendMessageW(s_stuFilter, CB_GETLBTEXT, sel, (LPARAM)w);
        w2u(w, cur, sizeof(cur));
    }

    SendMessageW(s_stuFilter, CB_RESETCONTENT, 0, 0);
    SendMessageW(s_stuFilter, CB_ADDSTRING, 0, (LPARAM)L"全部班级");

    char cls[128][32];
    int n = lms_roster_classes(s_stu, s_stuN, cls, 128);
    int newSel = 0;
    for (int i = 0; i < n; i++) {
        WCHAR w[64];
        u2w(cls[i], w, 64);
        SendMessageW(s_stuFilter, CB_ADDSTRING, 0, (LPARAM)w);
        if (cur[0] && strcmp(cur, cls[i]) == 0) newSel = i + 1;
    }
    SendMessageW(s_stuFilter, CB_SETCURSEL, newSel, 0);
}

static void students_list_refresh(void) {
    if (!s_stuList) return;

    char filter[32] = "";
    int sel = (int)SendMessageW(s_stuFilter, CB_GETCURSEL, 0, 0);
    if (sel > 0) {
        WCHAR w[64] = L"";
        SendMessageW(s_stuFilter, CB_GETLBTEXT, sel, (LPARAM)w);
        w2u(w, filter, sizeof(filter));
    }

    ListView_DeleteAllItems(s_stuList);

    int shown = 0;
    for (int i = 0; i < s_stuN; i++) {
        if (filter[0] && strcmp(s_stu[i].cls, filter) != 0) continue;

        WCHAR w[5][96];
        u2w(s_stu[i].cls, w[0], 96);
        u2w(s_stu[i].sid, w[1], 96);
        u2w(s_stu[i].name, w[2], 96);
        u2w(s_stu[i].ip, w[3], 96);
        u2w(s_stu[i].seat, w[4], 96);

        LVITEMW it;
        ZeroMemory(&it, sizeof(it));
        it.mask = LVIF_TEXT | LVIF_PARAM;
        it.iItem = shown;
        it.lParam = i;
        it.pszText = w[0];
        int row = ListView_InsertItem(s_stuList, &it);
        for (int c = 1; c < 5; c++)
            ListView_SetItemText(s_stuList, row, c, w[c]);
        shown++;
    }

    WCHAR st[160];
    if (filter[0]) {
        WCHAR wf[64] = L"";
        u2w(filter, wf, 64);
        _snwprintf(st, 160, L"共 %d 人 · 当前班级 %ls 有 %d 人", s_stuN, wf, shown);
    } else {
        _snwprintf(st, 160, L"共 %d 人", s_stuN);
    }
    st[159] = L'\0';
    SetWindowTextW(s_stuStat, st);
    fit_list_columns(s_stuList, k_stuColW, 5, 100);
}

static void students_load(void) {
    if (!s_stuList) return;
    s_stuN = lms_teacher_roster_snapshot(s_stu, LMS_MAX_ROSTER);
    if (s_stuN < 0) s_stuN = 0;
    stu_fill_filter();
    students_list_refresh();
}

static int stu_selected_index(void) {
    if (!s_stuList) return -1;
    int row = ListView_GetNextItem(s_stuList, -1, LVNI_SELECTED);
    if (row < 0) return -1;
    LVITEMW it;
    ZeroMemory(&it, sizeof(it));
    it.mask = LVIF_PARAM;
    it.iItem = row;
    if (!ListView_GetItem(s_stuList, &it)) return -1;
    return (int)it.lParam;
}

/* ---- 新增/编辑对话框 ---- */

static void stu_edit_save(HWND hwnd) {
    lms_roster_row_t r;
    memset(&r, 0, sizeof(r));
    get_text_utf8(hwnd, IDC_STU_E_CLS, r.cls, sizeof(r.cls));
    get_text_utf8(hwnd, IDC_STU_E_SID, r.sid, sizeof(r.sid));
    get_text_utf8(hwnd, IDC_STU_E_NAME, r.name, sizeof(r.name));
    get_text_utf8(hwnd, IDC_STU_E_IP, r.ip, sizeof(r.ip));
    get_text_utf8(hwnd, IDC_STU_E_SEAT, r.seat, sizeof(r.seat));

    if (!r.name[0] && !r.sid[0] && !r.ip[0]) {
        MessageBoxW(hwnd, L"姓名、学号、IP 至少填一项。", L"提示", MB_ICONWARNING);
        return;
    }
    if (!r.cls[0]) strcpy(r.cls, "未分班");

    char err[256] = "";
    bool ok = (s_stuEditIdx < 0)
              ? lms_teacher_roster_add(&r, err, sizeof(err))
              : lms_teacher_roster_update(s_stuEditIdx, &r, err, sizeof(err));
    if (!ok) {
        WCHAR we[512];
        u2w(err, we, 512);
        MessageBoxW(hwnd, we[0] ? we : L"保存失败", L"保存失败", MB_ICONWARNING);
        return;
    }

    DestroyWindow(hwnd);

    students_load();
    refresh_classes();
    s_lastVer = 0xFFFFFFFF;
    refresh_list();
    update_stats();
}

static LRESULT CALLBACK StuEditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint_cards(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CREATE: {
        card_reset(hwnd);
        ensure_font();
        int card = mk_group(hwnd, 0, L"学生信息", 16, 12, 428, 246);

        mk_label(hwnd, 0, L"班级", 32, 47, 40, 20);
        mk_edit(hwnd, IDC_STU_E_CLS, 76, 44, 336, 28, 0);
        mk_label(hwnd, 0, L"学号", 32, 83, 40, 20);
        mk_edit(hwnd, IDC_STU_E_SID, 76, 80, 336, 28, 0);
        mk_label(hwnd, 0, L"姓名", 32, 119, 40, 20);
        mk_edit(hwnd, IDC_STU_E_NAME, 76, 116, 336, 28, 0);
        mk_label(hwnd, 0, L"IP", 32, 155, 40, 20);
        mk_edit(hwnd, IDC_STU_E_IP, 76, 152, 336, 28, 0);
        mk_label(hwnd, 0, L"机号", 32, 191, 40, 20);
        mk_edit(hwnd, IDC_STU_E_SEAT, 76, 188, 336, 28, 0);

        mk_label_ex(hwnd, 0, L"IP 用来和在线机器对号入座；不填就只能按机号匹配。",
                    32, 226, 396, 20, 3);
        mk_button_kind(hwnd, IDC_STU_E_SAVE, L"保存", 254, 276, 90, 32, BTN_PRIMARY);
        mk_button(hwnd, IDC_STU_E_CANCEL, L"取消", 354, 276, 90, 32);

        WCHAR w[5][64];
        u2w(s_stuEdit.cls, w[0], 64);
        u2w(s_stuEdit.sid, w[1], 64);
        u2w(s_stuEdit.name, w[2], 64);
        u2w(s_stuEdit.ip, w[3], 64);
        u2w(s_stuEdit.seat, w[4], 64);
        SetDlgItemTextW(hwnd, IDC_STU_E_CLS, w[0]);
        SetDlgItemTextW(hwnd, IDC_STU_E_SID, w[1]);
        SetDlgItemTextW(hwnd, IDC_STU_E_NAME, w[2]);
        SetDlgItemTextW(hwnd, IDC_STU_E_IP, w[3]);
        SetDlgItemTextW(hwnd, IDC_STU_E_SEAT, w[4]);
        return 0;
    }

    case WM_COMMAND:
        if (LOWORD(wp) == IDC_STU_E_SAVE) { stu_edit_save(hwnd); return 0; }
        if (LOWORD(wp) == IDC_STU_E_CANCEL) { DestroyWindow(hwnd); return 0; }
        break;

    case WM_DRAWITEM:
        if (draw_ownerdraw((const DRAWITEMSTRUCT*)lp)) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_CTLCOLORSTATIC:
        return static_color((HDC)wp, (HWND)lp);

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        card_reset(hwnd);
        s_stuDlg = NULL;
        EnableWindow(s_hwnd, TRUE);
        SetForegroundWindow(s_hwnd);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void stu_dialog_open(int idx) {
    if (s_stuDlg) {
        SetForegroundWindow(s_stuDlg);
        return;
    }

    memset(&s_stuEdit, 0, sizeof(s_stuEdit));
    s_stuEditIdx = idx;
    if (idx >= 0 && idx < s_stuN) {
        s_stuEdit = s_stu[idx];
    } else {
        /* 新增时默认填当前筛选的班级，省一次输入 */
        int sel = (int)SendMessageW(s_stuFilter, CB_GETCURSEL, 0, 0);
        if (sel > 0) {
            WCHAR w[64] = L"";
            SendMessageW(s_stuFilter, CB_GETLBTEXT, sel, (LPARAM)w);
            w2u(w, s_stuEdit.cls, sizeof(s_stuEdit.cls));
        }
    }

    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = StuEditProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = s_bg;
        wc.lpszClassName = L"LMSStuEdit";
        RegisterClassW(&wc);
        registered = true;
    }

    RECT pr;
    GetWindowRect(s_hwnd, &pr);
    int w = S(460), h = S(350);
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;

    s_stuDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LMSStuEdit",
        idx < 0 ? L"新增学生" : L"编辑学生",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        x, y, w, h, s_hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (!s_stuDlg) return;

    ShowWindow(s_stuDlg, SW_SHOW);
    EnableWindow(s_hwnd, FALSE);
    SetFocus(GetDlgItem(s_stuDlg, IDC_STU_E_NAME));
}

static void stu_edit_selected(void) {
    int idx = stu_selected_index();
    if (idx < 0) {
        MessageBoxW(s_hwnd, L"请先在列表里选中一个学生。", L"提示", MB_ICONINFORMATION);
        return;
    }
    stu_dialog_open(idx);
}

static void stu_delete_selected(void) {
    int idx = stu_selected_index();
    if (idx < 0) {
        MessageBoxW(s_hwnd, L"请先在列表里选中一个学生。", L"提示", MB_ICONINFORMATION);
        return;
    }

    WCHAR wname[64] = L"", wcls[64] = L"", q[256];
    u2w(s_stu[idx].name, wname, 64);
    u2w(s_stu[idx].cls, wcls, 64);
    _snwprintf(q, 256, L"确定删除「%ls」（%ls）？", wname, wcls);
    q[255] = L'\0';
    if (MessageBoxW(s_hwnd, q, L"删除学生", MB_YESNO | MB_ICONWARNING) != IDYES) return;

    char err[256] = "";
    if (!lms_teacher_roster_remove(idx, err, sizeof(err))) {
        WCHAR we[512];
        u2w(err, we, 512);
        MessageBoxW(s_hwnd, we[0] ? we : L"删除失败", L"删除失败", MB_ICONWARNING);
        return;
    }

    students_load();
    refresh_classes();
    s_lastVer = 0xFFFFFFFF;
    refresh_list();
    update_stats();
}

/* ------------------------------------------------------------------ */
/* 表格自绘：扁平表头 + 选中行浅色底                                   */
/* ------------------------------------------------------------------ */

static LRESULT list_customdraw(LPARAM lp) {
    LPNMLVCUSTOMDRAW cd = (LPNMLVCUSTOMDRAW)lp;
    switch (cd->nmcd.dwDrawStage) {
    case CDDS_PREPAINT:
        return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
    case CDDS_ITEMPREPAINT: {
        HWND lv = (HWND)cd->nmcd.hdr.hwndFrom;
        UINT st = (UINT)SendMessageW(lv, LVM_GETITEMSTATE,
                                     (WPARAM)cd->nmcd.dwItemSpec, LVIS_SELECTED);
        cd->clrText = CLR_TEXT;
        cd->clrTextBk = (st & LVIS_SELECTED) ? CLR_PRIMARY_BG : CLR_SURFACE;
        return CDRF_NEWFONT;
    }
    case CDDS_POSTPAINT: {
        HWND lv = (HWND)cd->nmcd.hdr.hwndFrom;
        if (ListView_GetItemCount(lv) == 0) {
            RECT rc;
            GetClientRect(lv, &rc);
            HWND hdr = ListView_GetHeader(lv);
            if (hdr) {
                RECT hr;
                GetWindowRect(hdr, &hr);
                MapWindowPoints(NULL, lv, (POINT*)&hr, 2);
                if (hr.bottom > rc.top) rc.top = hr.bottom;
            }
            SetBkMode(cd->nmcd.hdc, TRANSPARENT);
            SetTextColor(cd->nmcd.hdc, CLR_TEXT_3);
            HGDIOBJ of = SelectObject(cd->nmcd.hdc, s_font);
            DrawTextW(cd->nmcd.hdc, L"暂无数据", -1, &rc,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(cd->nmcd.hdc, of);
        }
        return CDRF_DODEFAULT;
    }
    default:
        return CDRF_DODEFAULT;
    }
}

static LRESULT header_customdraw(LPARAM lp) {
    LPNMCUSTOMDRAW cd = (LPNMCUSTOMDRAW)lp;
    HWND hdr = (HWND)cd->hdr.hwndFrom;

    if (cd->dwDrawStage == CDDS_PREPAINT)
        return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;

    /* 所有表头内容都在 POSTPAINT 里重画一遍：盖掉系统的高亮/分隔线。 */
    if (cd->dwDrawStage == CDDS_ITEMPREPAINT)
        return CDRF_SKIPDEFAULT;

    if (cd->dwDrawStage == CDDS_POSTPAINT) {
        RECT rc;
        GetClientRect(hdr, &rc);
        fill_solid(cd->hdc, &rc, CLR_HOVER);

        int n = (int)SendMessageW(hdr, HDM_GETITEMCOUNT, 0, 0);
        for (int i = 0; i < n; i++) {
            RECT r;
            if (!SendMessageW(hdr, HDM_GETITEMRECT, (WPARAM)i, (LPARAM)&r)) continue;
            WCHAR text[128] = L"";
            HDITEMW hdi;
            ZeroMemory(&hdi, sizeof(hdi));
            hdi.mask = HDI_TEXT;
            hdi.pszText = text;
            hdi.cchTextMax = 128;
            SendMessageW(hdr, HDM_GETITEMW, (WPARAM)i, (LPARAM)&hdi);

            RECT tr = r;
            tr.left += S(4);
            tr.right -= S(4);
            SetBkMode(cd->hdc, TRANSPARENT);
            SetTextColor(cd->hdc, CLR_TEXT_2);
            HGDIOBJ of = SelectObject(cd->hdc, s_fontBold);
            DrawTextW(cd->hdc, text, -1, &tr,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(cd->hdc, of);
        }

        RECT ln;
        ln.left = 0; ln.right = rc.right;
        ln.top = rc.bottom - 1; ln.bottom = rc.bottom;
        fill_solid(cd->hdc, &ln, CLR_BORDER);
        return CDRF_DODEFAULT;
    }
    return CDRF_DODEFAULT;
}

static bool is_main_list(HWND h) {
    return h && (h == s_list || h == s_stuList);
}

static bool is_main_header(HWND h) {
    if (!h) return false;
    if (s_list && h == ListView_GetHeader(s_list)) return true;
    if (s_stuList && h == ListView_GetHeader(s_stuList)) return true;
    return false;
}

/* ------------------------------------------------------------------ */
/* 页三：批量更新（独立页签，实时列出所有在线机器）                    */
/* ------------------------------------------------------------------ */

static HWND s_updList;
static HWND s_updPkgInfo;
static HWND s_updStat;
static int  s_updColW[6] = { 150, 110, 150, 90, 56, 220 };

static void layout_upd(void) {
    if (!s_pageUpd) return;
    RECT rc;
    GetClientRect(s_pageUpd, &rc);
    int W = rc.right, H = rc.bottom;
    if (W < S(420)) W = S(420);

    int m = S(16);
    int top = S(14);
    int btnW = S(124), btnH = S(30);

    MoveWindow(GetDlgItem(s_pageUpd, IDC_LMS_BTN_UPD_PICK),
               W - m - btnW, top, btnW, btnH, TRUE);
    if (s_updPkgInfo)
        MoveWindow(s_updPkgInfo, m, top + S(5), W - m * 2 - btnW - S(12), S(22), TRUE);

    int listTop = top + btnH + S(12);
    int footH = S(76);
    int listH = H - listTop - footH - m;
    if (listH < S(120)) listH = S(120);

    if (s_updList) MoveWindow(s_updList, m, listTop, W - m * 2, listH, TRUE);

    int by = listTop + listH + S(12);
    MoveWindow(GetDlgItem(s_pageUpd, IDC_LMS_BTN_UPD_START), m, by, S(120), S(32), TRUE);
    MoveWindow(GetDlgItem(s_pageUpd, IDC_LMS_BTN_UPD_APPLY), m + S(128), by, S(96), S(32), TRUE);
    if (s_updStat)
        MoveWindow(s_updStat, m + S(236), by + S(6), W - m * 2 - S(236), S(20), TRUE);
    MoveWindow(GetDlgItem(s_pageUpd, IDC_LMS_UPD_HINT),
               m, by + S(40), W - m * 2, S(20), TRUE);

    /* 列宽按可用宽度重算，窗口拉宽后不留大片空白 */
    if (s_updList) {
        int avail = W - m * 2 - S(4);
        int sum = 0;
        for (int i = 0; i < 6; i++) sum += s_updColW[i];
        int used = 0;
        for (int i = 0; i < 5; i++) {
            int cw = MulDiv(s_updColW[i], avail, sum);
            ListView_SetColumnWidth(s_updList, i, cw);
            used += cw;
        }
        int last = avail - used;
        ListView_SetColumnWidth(s_updList, 5, last > S(120) ? last : S(120));
    }
}

static void build_upd(HWND page) {
    s_updPkgInfo = mk_label_ex(page, IDC_LMS_UPD_PKG_INFO, L"未选择安装包",
                               16, 20, 600, 22, 2);
    mk_button(page, IDC_LMS_BTN_UPD_PICK, L"选择安装包…", 0, 0, 124, 30);

    s_updList = CreateWindowExW(0, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SHOWSELALWAYS,
        16, 100, 700, 300, page, (HMENU)(INT_PTR)IDC_LMS_UPD_LIST,
        GetModuleHandleW(NULL), NULL);
    SendMessageW(s_updList, WM_SETFONT, (WPARAM)s_font, TRUE);
    style_list(s_updList);

    const WCHAR* cn[6] = { L"机器名", L"IP", L"班级 / 姓名", L"版本", L"架构", L"更新状态" };
    for (int i = 0; i < 6; i++) {
        LVCOLUMNW c;
        ZeroMemory(&c, sizeof(c));
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        c.pszText = (LPWSTR)cn[i];
        c.cx = S(s_updColW[i]);
        c.iSubItem = i;
        ListView_InsertColumn(s_updList, i, &c);
    }

    mk_button_kind(page, IDC_LMS_BTN_UPD_START, L"下发到选中", 0, 0, 120, 32, BTN_PRIMARY);
    mk_button(page, IDC_LMS_BTN_UPD_APPLY, L"生效", 0, 0, 96, 32);
    s_updStat = mk_label_ex(page, IDC_LMS_UPD_STAT, L"", 0, 0, 420, 20, 2);
    mk_label_ex(page, IDC_LMS_UPD_HINT,
        L"下载完成后不会自动安装：选中机器点「生效」才会重启并替换程序。", 0, 0, 700, 20, 3);
}

static void upd_state_text(const lms_peer_info_t* p, WCHAR* out, int cch) {
    out[0] = L'\0';
    if (p->upd_info[0]) { u2w(p->upd_info, out, cch); return; }

    switch (p->upd_state) {
    case LMS_UPD_QUEUED:   wcscpy(out, L"已排上"); break;
    case LMS_UPD_SENDING:  _snwprintf(out, cch, L"传输 %d%%", p->upd_pct); break;
    case LMS_UPD_READY:    wcscpy(out, L"待生效"); break;
    case LMS_UPD_APPLYING: wcscpy(out, L"正在生效"); break;
    case LMS_UPD_DONE:     wcscpy(out, L"已生效"); break;
    case LMS_UPD_FAILED:   wcscpy(out, L"失败"); break;
    case LMS_UPD_SKIPPED:  wcscpy(out, L"跳过"); break;
    default:               wcscpy(out, L"—"); break;
    }
    out[cch - 1] = L'\0';
}

static int upd_find_row(const char* ip) {
    WCHAR wip[64] = L"";
    u2w(ip, wip, 64);
    int n = ListView_GetItemCount(s_updList);
    for (int i = 0; i < n; i++) {
        WCHAR cur[64] = L"";
        ListView_GetItemText(s_updList, i, 1, cur, 64);
        if (wcscmp(cur, wip) == 0) return i;
    }
    return -1;
}

/* 每秒刷一次。做增量更新而不是清空重建——重建会丢掉选中项，
   老师就没法点「下发到选中」了。 */
static void upd_fill(void) {
    if (!s_updList) return;

    lms_peer_info_t rows[LMS_MAX_PEERS];
    int n = lms_teacher_snapshot(rows, LMS_MAX_PEERS);
    if (n < 0) n = 0;

    for (int i = 0; i < n; i++) {
        lms_peer_info_t* r = &rows[i];
        int idx = upd_find_row(r->ip);
        if (idx < 0) {
            WCHAR w[128] = L"";
            LVITEMW it;
            ZeroMemory(&it, sizeof(it));
            it.mask = LVIF_TEXT;
            it.iItem = ListView_GetItemCount(s_updList);
            u2w(r->host[0] ? r->host : "-", w, 128);
            it.pszText = w;
            idx = ListView_InsertItem(s_updList, &it);
            u2w(r->ip, w, 128);
            ListView_SetItemText(s_updList, idx, 1, w);
        }

        WCHAR wcls[32] = L"", wname[32] = L"", who[80] = L"";
        u2w(r->cls, wcls, 32);
        u2w(r->name, wname, 32);
        if (wcls[0] || wname[0])
            _snwprintf(who, 80, L"%ls / %ls", wcls[0] ? wcls : L"-",
                       wname[0] ? wname : L"-");
        else
            wcscpy(who, L"-");
        who[79] = L'\0';
        ListView_SetItemText(s_updList, idx, 2, who);

        WCHAR w[128] = L"";
        u2w(r->build[0] ? r->build : "-", w, 128);
        ListView_SetItemText(s_updList, idx, 3, w);
        u2w(r->arch[0] ? r->arch : "-", w, 128);
        ListView_SetItemText(s_updList, idx, 4, w);

        upd_state_text(r, w, 128);
        ListView_SetItemText(s_updList, idx, 5, w);
    }

    /* 掉线的行删掉：只保留快照里还在的机器 */
    for (int i = ListView_GetItemCount(s_updList) - 1; i >= 0; i--) {
        WCHAR cur[64] = L"";
        ListView_GetItemText(s_updList, i, 1, cur, 64);
        char aip[64] = "";
        w2u(cur, aip, sizeof(aip));
        bool found = false;
        for (int k = 0; k < n; k++)
            if (strcmp(rows[k].ip, aip) == 0) { found = true; break; }
        if (!found) ListView_DeleteItem(s_updList, i);
    }

    if (s_updStat) {
        int q = 0, rdy = 0, done = 0, fail = 0, skip = 0;
        lms_teacher_update_stats(&q, &rdy, &done, &fail, &skip);
        WCHAR st[256];
        _snwprintf(st, 256,
                   L"传输中 %d · 待生效 %d · 已生效 %d · 失败 %d · 跳过 %d",
                   q, rdy, done, fail, skip);
        st[255] = L'\0';
        SetWindowTextW(s_updStat, st);
    }

    if (s_updPkgInfo) {
        WCHAR pk[256] = L"";
        int np = lms_update_pkg_count();
        for (int i = 0; i < np; i++) {
            const lms_pkg_t* p = lms_update_pkg_at(i);
            if (!p) continue;
            WCHAR a[16] = L"", b[32] = L"", one[96] = L"";
            u2w(p->arch, a, 16);
            u2w(p->build, b, 32);
            _snwprintf(one, 96, L"%ls%ls %ls", i ? L" · " : L"", a, b);
            one[95] = L'\0';
            wcscat(pk, one);
        }
        if (!pk[0]) wcscpy(pk, L"未选择安装包");
        SetWindowTextW(s_updPkgInfo, pk);
    }
}

static void upd_pick_pkg(void) {
    WCHAR file[MAX_PATH] = L"";
    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = s_hwnd;
    ofn.lpstrFilter = L"学生端程序 (timesync.exe)\0timesync.exe\0可执行文件 (*.exe)\0*.exe\0所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = L"选择学生端安装包（可分别选 x64 和 x86）";
    ofn.lpstrDefExt = L"exe";
    if (!GetOpenFileNameW(&ofn)) return;

    char path[MAX_PATH * 2] = "";
    w2u(file, path, sizeof(path));

    char err[256] = "";
    int rc = lms_update_set_pkg(path, err, sizeof(err));
    if (rc == 1) {
        const lms_pkg_t* p = lms_update_pkg_for("x64");
        (void)p;
        upd_fill();
        return;
    }

    WCHAR we[512];
    u2w(err[0] ? err : "无法使用这个文件", we, 512);
    MessageBoxW(s_hwnd, we, L"安装包不可用", MB_ICONWARNING);
}

/* 下发/生效的目标：列表里选中的机器；一台没选就按全部在线处理。
   与消息推送的"发给选中/全体广播"语义保持一致。 */
static int upd_collect(char ips[][46], int cap) {
    int n = 0;
    int rows = ListView_GetItemCount(s_updList);
    for (int i = 0; i < rows && n < cap; i++) {
        if (ListView_GetItemState(s_updList, i, LVIS_SELECTED) != LVIS_SELECTED) continue;
        WCHAR w[64] = L"";
        ListView_GetItemText(s_updList, i, 1, w, 64);
        char ip[46] = "";
        w2u(w, ip, sizeof(ip));
        if (ip[0]) { strncpy(ips[n], ip, 45); ips[n][45] = '\0'; n++; }
    }
    return n;
}

/* 统计目标里"已经是这个版本"的台数：同版本默认跳过，但允许强制覆盖。 */
static int upd_count_same(const char** ipp, int n, bool all) {
    lms_peer_info_t rows[LMS_MAX_PEERS];
    int cnt = lms_teacher_snapshot(rows, LMS_MAX_PEERS);
    int same = 0;

    for (int i = 0; i < cnt; i++) {
        if (!rows[i].online) continue;
        if (!all) {
            bool hit = false;
            for (int k = 0; k < n; k++)
                if (ipp[k] && strcmp(rows[i].ip, ipp[k]) == 0) { hit = true; break; }
            if (!hit) continue;
        }
        const lms_pkg_t* pkg = lms_update_pkg_for(rows[i].arch);
        if (pkg && rows[i].build[0] &&
            util_vercmp(rows[i].build, pkg->build) == 0) same++;
    }
    return same;
}

static void upd_start(bool all) {
    char ips[LMS_MAX_PEERS][46];
    int n = 0;
    const char* ipp[LMS_MAX_PEERS];

    if (!all) {
        n = upd_collect(ips, LMS_MAX_PEERS);
        if (n <= 0) {
            if (MessageBoxW(s_hwnd, L"没有选中机器。要对所有在线机器下发吗？", L"下发更新",
                            MB_YESNO | MB_ICONQUESTION) != IDYES) return;
            all = true;
        }
    }
    for (int i = 0; i < n; i++) ipp[i] = ips[i];

    bool force = false;
    int same = upd_count_same(ipp, n, all);
    if (same > 0) {
        WCHAR q[256];
        _snwprintf(q, 256,
                   L"有 %d 台已经是这个版本。\n\n"
                   L"选「是」强制覆盖安装，选「否」只升级版本较旧的机器。", same);
        q[255] = L'\0';
        int a = MessageBoxW(s_hwnd, q, L"目标中有同版本机器",
                            MB_YESNOCANCEL | MB_ICONQUESTION);
        if (a == IDCANCEL) return;
        force = (a == IDYES);
    }

    int r = lms_teacher_update_start(ipp, n, all, force);
    if (r < 0) {
        MessageBoxW(s_hwnd,
            r == -1 ? L"还没有选择安装包。" : L"安装包读取失败，请重新选择。",
            L"无法下发", MB_ICONWARNING);
        return;
    }
    if (r == 0) {
        MessageBoxW(s_hwnd, L"没有符合条件的机器（可能架构不符或客户端过旧；"
                            L"同版本的机器需要选「强制覆盖」）。",
                    L"未下发", MB_ICONINFORMATION);
    }
    upd_fill();
}

static void upd_apply(bool all) {
    char ips[LMS_MAX_PEERS][46];
    int n = 0;
    const char* ipp[LMS_MAX_PEERS];

    if (!all) {
        n = upd_collect(ips, LMS_MAX_PEERS);
        if (n <= 0) {
            if (MessageBoxW(s_hwnd,
                    L"没有选中机器。要让所有「待生效」的机器立即生效吗？\n\n"
                    L"学生端会短暂重启。", L"确认生效",
                    MB_YESNO | MB_ICONQUESTION) != IDYES) return;
            all = true;
        }
    }
    for (int i = 0; i < n; i++) ipp[i] = ips[i];

    int r = lms_teacher_update_apply(ipp, n, all);
    if (r <= 0) {
        MessageBoxW(s_hwnd, L"没有处于「待生效」状态的机器。",
                    L"无法生效", MB_ICONINFORMATION);
        return;
    }
    upd_fill();
}

static void build_all(HWND hwnd) {
    ensure_font();

    s_nav = CreateWindowExW(0, L"LMSNav", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        0, 0, 400, S(56), hwnd, (HMENU)(INT_PTR)IDC_LMS_TAB,
        GetModuleHandleW(NULL), NULL);

    s_pageAtt = mk_page(hwnd, IDC_LMS_PAGE_ATT);
    s_pageStu = mk_page(hwnd, IDC_LMS_PAGE_STU);
    s_pageUpd = mk_page(hwnd, IDC_LMS_PAGE_UPD);
    s_pageSys = mk_page(hwnd, IDC_LMS_PAGE_SYS);

    build_att(s_pageAtt);
    build_stu(s_pageStu);
    build_upd(s_pageUpd);
    build_sys(s_pageSys);

    layout_pages(hwnd);
    layout_att();
    layout_stu();
    layout_upd();
    layout_sys();
    show_page(0);
}

static LRESULT CALLBACK TeachProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        s_hwnd = hwnd;
        /* 教师端重启后接着上次的班级，不用再手动切一次 */
        lms_teacher_cur_class(s_view_cls, sizeof(s_view_cls));
        build_all(hwnd);
        refresh_classes();
        refresh_list();
        update_stats();
        SetTimer(hwnd, 1, 1000, NULL);
        s_lastVer = 0;
        return 0;

    case WM_SIZE:
        layout_pages(hwnd);
        layout_att();
        layout_stu();
        layout_sys();
        return 0;

    case WM_NOTIFY: {
        LPNMHDR nh = (LPNMHDR)lp;
        if (nh->code == NM_CUSTOMDRAW) {
            if (is_main_list(nh->hwndFrom)) return list_customdraw(lp);
            if (is_main_header(nh->hwndFrom)) return header_customdraw(lp);
        }
        if (nh->idFrom == IDC_LMS_STU_LIST && nh->code == NM_DBLCLK) {
            stu_edit_selected();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    case WM_DRAWITEM:
        if (draw_ownerdraw((const DRAWITEMSTRUCT*)lp)) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        mm->ptMinTrackSize.x = S(960);
        mm->ptMinTrackSize.y = S(660);
        return 0;
    }

    case WM_TIMER:
        if (wp == 1) {
            DWORD v = lms_teacher_version();
            if (v != s_lastVer) {
                s_lastVer = v;
                refresh_list();
            }
            update_stats();
            upd_fill();          /* 更新页与在线状态同步刷新 */
        }
        return 0;

    case WM_COMMAND:
        if (LOWORD(wp) == IDC_LMS_STU_FILTER && HIWORD(wp) == CBN_SELCHANGE) {
            students_list_refresh();
            return 0;
        }
        if (LOWORD(wp) == IDC_LMS_CLS && HIWORD(wp) == CBN_SELCHANGE) {
            update_view_button();
            return 0;
        }
        switch (LOWORD(wp)) {
        case IDC_LMS_BTN_ROSTER:   roster_import(); return 0;
        case IDC_LMS_BTN_PASTE:    roster_paste(); return 0;
        case IDC_LMS_BTN_CLASS_SWITCH: class_switch_view(); return 0;
        case IDC_LMS_BTN_ATT_MISS:     attend_detail_open(); return 0;
        case IDC_LMS_BTN_STU_ADD:  stu_dialog_open(-1); return 0;
        case IDC_LMS_BTN_STU_EDIT: stu_edit_selected(); return 0;
        case IDC_LMS_BTN_STU_DEL:  stu_delete_selected(); return 0;
        case IDC_LMS_BTN_CFG:      cfg_dialog_open(); return 0;
        case IDC_LMS_BTN_TIMESRC: {
            if (MessageBoxW(hwnd,
                L"将把本机设为时间源并下发给全部在线学生。\n首次可能需要管理员权限，是否继续？",
                L"一键时间源", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
            CloseHandle(CreateThread(NULL, 0, timesrc_thread, NULL, 0, NULL));
            return 0;
        }
        case IDC_LMS_BTN_LOCALCFG: local_dialog_open(); return 0;
        case IDC_LMS_BTN_REFRESH:
            s_lastVer = 0xFFFFFFFF;
            refresh_classes();
            refresh_list();
            update_stats();
            return 0;
        case IDC_LMS_BTN_SEND_SEL: send_message(false); return 0;
        case IDC_LMS_BTN_SEND_ALL: send_message(true); return 0;
        case IDC_LMS_BTN_RECALL:   recall_message(); return 0;
        case IDC_LMS_BTN_ATT_START: attend_start(); return 0;
        case IDC_LMS_BTN_ATT_STOP:
            if (MessageBoxW(hwnd, L"确定结束本次签到？未签到的人会记为缺勤。", L"确认",
                            MB_YESNO | MB_ICONQUESTION) == IDYES) {
                lms_teacher_attend_stop();
                s_lastVer = 0xFFFFFFFF;
                refresh_list();
                update_stats();
            }
            return 0;
        case IDC_LMS_BTN_EXPORT: attend_export(); return 0;
        case IDC_LMS_BTN_UPD_PICK:  upd_pick_pkg(); return 0;
        case IDC_LMS_BTN_UPD_START: upd_start(false); return 0;
        case IDC_LMS_BTN_UPD_APPLY: upd_apply(false); return 0;
        default: break;
        }
        return 0;

    case WM_LMS_TIMESRC_DONE: {
        int sent = (int)lp;
        bool ok = wp != 0;
        WCHAR w[512];
        _snwprintf(w, 512,
            L"本机时钟服务：%s\n已向 %d 台学生下发时间源配置。",
            ok ? L"已开启" : L"开启失败（可能缺少管理员权限）", sent);
        w[511] = 0;
        MessageBoxW(hwnd, w, L"一键时间源", MB_ICONINFORMATION);
        return 0;
    }

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        s_hwnd = NULL;
        s_list = NULL;
        s_stuList = NULL;
        s_nav = NULL;
        s_pageAtt = s_pageStu = s_pageSys = NULL;
        if (s_standalone) PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void lms_teachui_set_standalone(bool on) { s_standalone = on; }

bool lms_teachui_open(config_t* cfg, const char* cfgPath, task_state_t* state) {
    s_cfg = cfg;
    s_state = state;
    if (cfgPath) {
        strncpy(s_cfgPath, cfgPath, sizeof(s_cfgPath) - 1);
        s_cfgPath[sizeof(s_cfgPath) - 1] = '\0';
    }

    if (s_hwnd) {
        ShowWindow(s_hwnd, SW_SHOW);
        SetForegroundWindow(s_hwnd);
        return true;
    }

    InitCommonControls();
    ensure_font();

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = TeachProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = s_bg;
    wc.lpszClassName = L"LMSTeacherWnd";
    wc.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP));
    RegisterClassW(&wc);

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = PageProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;      /* 自己画，避免页签切换时闪 */
    wc.lpszClassName = L"LMSPage";
    RegisterClassW(&wc);

    RECT wa;
    ZeroMemory(&wa, sizeof(wa));
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int w = S(1180), h = S(720);
    int availW = wa.right - wa.left;
    int availH = wa.bottom - wa.top;
    if (availW > 0 && w > availW - S(24)) w = availW - S(24);
    if (availH > 0 && h > availH - S(24)) h = availH - S(24);
    if (w < S(900)) w = S(900);
    if (h < S(620)) h = S(620);

    int x = wa.left + (availW - w) / 2;
    int y = wa.top + (availH - h) / 2;
    if (y < 0) y = 0;
    if (x < 0) x = 0;

    HWND hw = CreateWindowExW(0, L"LMSTeacherWnd",
                              s_standalone ? L"机房管理（教师端）" : L"机房管理",
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              x, y, w, h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!hw) {
        LOG_ERROR("lms-ui: teacher window create failed err=%lu", GetLastError());
        return false;
    }
    ShowWindow(hw, SW_SHOW);
    UpdateWindow(hw);
    return true;
}
