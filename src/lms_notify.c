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
#define MSG_CARD_H      200     /* 兜底高度/初始值，真实高度按正文测算 */
#define CK_CARD_W       440
#define CK_CARD_H       300

/* 卡片纵向分三段：顶部留白 + 正文 + 页脚。去掉标题后正文吃满这两段之间的
   全部空间；宽度 400 时正文可用 360。 */
#define CARD_PAD_X      20
#define CARD_PAD_TOP    14
#define CARD_FOOT_H     44

static HWND s_main;
static HINSTANCE s_hInst;
static config_t* s_cfg;

static HFONT s_fTitle;
static HFONT s_fBody;
static HFONT s_fBig;
static HFONT s_fView;      /* 预览窗底栏 */
static HBRUSH s_brWhite;
static HBRUSH s_brAccent;
static HBRUSH s_brDim;
static HPEN   s_penBorder;
static HPEN   s_penAccent;

static HWND s_layer;
static HWND s_card;
static HWND s_imgView;     /* 大图预览窗：卡片关闭/退出时一并收掉 */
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
/* 常驻卡片持有的富文本载荷。卡片在屏幕上时图片区还要读它，
   所以所有权归卡片，close_pin() 里才释放。 */
static void* s_pinRich;

/* 卡片里的子控件：正文测完才知道多高，布局要能重新排一遍。 */
static HWND s_cardBody;
static HWND s_cardImgBar;
static HWND s_cardFoot;
static HWND s_cardBtn;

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
    s_fView = CreateFontW(-MulDiv(11, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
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
            /* 预览窗必须压在卡片之上，否则这一定时器每 500ms 把卡片抬起来，
               学生刚点开的大图就被盖住了 */
            if (s_imgView && IsWindow(s_imgView))
                SetWindowPos(s_imgView, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

            /* 无符号减法：裸 > 在 GetTickCount 回绕后永不成立，签到锁屏
               到点不会自动解锁。与 agent 的 nextRetry 同一修法。 */
            if (s_ckActive && !s_ckDone && (int)(GetTickCount() - s_ckDeadline) > 0) {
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
    /* ES_READONLY：消息正文是给学生看的，不能让他改。
       可编辑还会带来选区/光标闪烁，正文一出现就带着高亮，看着像格式错了。
       不要 WS_EX_CLIENTEDGE：卡片本身是白底，正文也是白底，加了 3D 边框
       就会在卡片中间框出一个灰盒子，看着像输入框而不是消息内容。 */
    HWND r = CreateWindowExW(0, RICH_CLASS, L"",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE |
                             ES_READONLY,
                             x, y, w, h, parent, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    if (!r) return NULL;
    SendMessageW(r, EM_SETBKGNDCOLOR, 0, (LPARAM)RGB(255, 255, 255));
    /* 不加左右内边距：正文的左边缘要和下面的「来自教师机 · 时间」对齐，
       原来那 4px 是给边框留的，边框没了就多余了。 */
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
    /* 插入点收回开头：否则正文会带着选区/光标出现在卡片上 */
    SendMessageW(h, EM_SETSEL, 0, 0);

    s_rtfSrc = NULL;
    s_rtfSrcLen = 0;
    s_rtfSrcOff = 0;
    return es.dwError == 0;
}

/* 图片区：每行 3 张。缩略图尺寸按卡片正文宽 360 反算，3 张加间距正好铺满
   （3×112 + 4×6 = 360），不留右侧空档；高度按 88×64 的比例约 82。 */
#define IMG_COLS   3
#define IMG_TH_W   112
#define IMG_TH_H   82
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

/* 图片预览窗：点缩略图打开，关闭按钮 / Esc / 回车退出 */
static void img_view_open(lms_rich_payload_t* pay, int idx);
static void img_view_close(void);
static void img_view_close_user(void);

/* 缩略图命中测试：局部坐标 → 图片下标，没命中返回 -1。
   绘制和点击必须共用这一份几何，否则迟早有一边算错。 */
static int imgbar_hit_test(const lms_rich_payload_t* pay, int mx, int my) {
    if (!pay || pay->img_n <= 0) return -1;
    for (int i = 0; i < pay->img_n; i++) {
        int r = i / IMG_COLS, col = i % IMG_COLS;
        int bx = IMG_GAP + col * (IMG_TH_W + IMG_GAP);
        int by = IMG_GAP + r * (IMG_TH_H + IMG_GAP);
        if (mx >= bx && mx < bx + IMG_TH_W &&
            my >= by && my < by + IMG_TH_H)
            return i;
    }
    return -1;
}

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
    /* 关键：默认 STATIC 在 WM_NCHITTEST 里回 HTTRANSPARENT（除非带 SS_NOTIFY），
       鼠标消息会直接穿透给卡片窗口，本子类永远收不到 WM_LBUTTONDOWN ——
       表现就是"点缩略图没反应"。这里自己回 HTCLIENT，把点击留在图片区。 */
    if (msg == WM_NCHITTEST) return HTCLIENT;
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        /* 缩略图可点：给个手型，别让学生以为只是图片 */
        SetCursor(LoadCursorW(NULL, IDC_HAND));
        return TRUE;
    }
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
        imgbar_ctx_t* c = (imgbar_ctx_t*)ref;
        if (c && c->pay) {
            int mx = (int)(short)LOWORD(lp), my = (int)(short)HIWORD(lp);
            int i = imgbar_hit_test(c->pay, mx, my);
            if (i >= 0) {
                SetFocus(hwnd);
                img_view_open(c->pay, i);
                return 0;
            }
        }
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        /* 子类上下文是 malloc 出来的，窗口销毁时必须还回去。
           先让默认过程跑完再摘子类并 free：顺序反了的话，重入的
           WM_NCDESTROY 会拿着已经释放的 ref 再解一次。 */
        LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
        RemoveWindowSubclass(hwnd, ImgBarProc, id);
        free((imgbar_ctx_t*)ref);
        return r;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

static HWND rich_img_create(HWND parent, int id, int x, int y, int w, int h,
                             lms_rich_payload_t* pay) {
    /* SS_NOTIFY：让 STATIC 自己回 HTCLIENT 而不是 HTTRANSPARENT，
       点击才不会穿到卡片上去（WM_NCHITTEST 里还有一道保险）。 */
    HWND s = CreateWindowExW(0, L"STATIC", L"",
                             WS_CHILD | WS_VISIBLE | SS_NOTIFY,
                             x, y, w, h, parent, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(NULL), NULL);
    if (!s) return NULL;
    imgbar_ctx_t* c = (imgbar_ctx_t*)malloc(sizeof(imgbar_ctx_t));
    if (!c) return s;
    c->pay = pay;
    SetWindowSubclass(s, ImgBarProc, 1, (DWORD_PTR)c);
    return s;
}

/* ------------------------------------------------------------------ */
/* 大图预览                                                            */
/* ------------------------------------------------------------------ */

#define IDC_IMGVIEW_CLOSE  3101
#define IMGVIEW_BAR_H      48

/* 预览窗自己持有一份 PNG 副本：卡片随时可能被确认/撤回销毁，
   预览窗还在屏幕上的话，直接引用卡片载荷就是又一个 use-after-free。 */
typedef struct {
    lms_img_t img;
} imgview_ctx_t;

static LRESULT CALLBACK ImgViewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    imgview_ctx_t* c = (imgview_ctx_t*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);

        HBRUSH bg = CreateSolidBrush(RGB(17, 24, 39));
        FillRect(dc, &rc, bg);
        DeleteObject(bg);

        RECT bar = { 0, rc.bottom - IMGVIEW_BAR_H, rc.right, rc.bottom };
        HBRUSH bb = CreateSolidBrush(RGB(31, 41, 55));
        FillRect(dc, &bar, bb);
        DeleteObject(bb);

        if (c && c->img.png) {
            RECT box = { 12, 10, rc.right - 12, rc.bottom - IMGVIEW_BAR_H - 4 };
            lms_img_draw_thumb(dc, &c->img, box);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_IMGVIEW_CLOSE || LOWORD(wp) == IDCANCEL) {
            img_view_close_user();
            return 0;
        }
        return 0;
    case WM_KEYDOWN:
        /* Esc / 回车 / 空格 都能退，学生不用去找鼠标 */
        if (wp == VK_ESCAPE || wp == VK_RETURN || wp == VK_SPACE) {
            img_view_close_user();
            return 0;
        }
        return 0;
    case WM_CLOSE:
        img_view_close_user();
        return 0;
    case WM_NCDESTROY:
        if (c) {
            lms_img_free(&c->img);
            free(c);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        if (s_imgView == hwnd) s_imgView = NULL;
        return DefWindowProcW(hwnd, msg, wp, lp);
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void img_view_close(void) {
    if (s_imgView) {
        HWND h = s_imgView;
        s_imgView = NULL;          /* 先清句柄，DestroyWindow 会重入到 NCDESTROY */
        DestroyWindow(h);
    }
    /* 焦点还回卡片：否则学生接着按 Esc/回车 会没反应 */
    if (s_card && IsWindow(s_card)) {
        HWND b = GetDlgItem(s_card, IDC_CARD_BTN);
        SetFocus(b && IsWindowVisible(b) ? b : s_card);
    }
}

/* 学生自己关掉预览（按钮 / Esc / 回车）：卡片若是不用确认的普通通知，
   自动关闭的计时还在停着，这里重新给 10 秒。 */
static void img_view_close_user(void) {
    img_view_close();
    if (s_card && !s_msgNeedAck) SetTimer(s_card, 1, 10000, NULL);
}

/* 按图片比例挑一个合适的窗口尺寸：大图缩到屏幕内，小图放大到看得清。 */
static void img_view_open(lms_rich_payload_t* pay, int idx) {
    if (!pay || idx < 0 || idx >= pay->img_n) return;
    const lms_img_t* src = &pay->img[idx];
    if (!src->png || src->len <= 0) return;

    img_view_close();

    imgview_ctx_t* c = (imgview_ctx_t*)calloc(1, sizeof(imgview_ctx_t));
    if (!c) return;
    c->img.png = (unsigned char*)malloc((size_t)src->len);
    if (!c->img.png) { free(c); return; }
    memcpy(c->img.png, src->png, (size_t)src->len);
    c->img.len = src->len;

    int iw = src->w, ih = src->h;
    if (iw <= 0 || ih <= 0) lms_img_size(&c->img, &iw, &ih);
    if (iw <= 0 || ih <= 0) { iw = 640; ih = 480; }   /* 兜底，别开个 0 尺寸窗 */

    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int ww = work.right - work.left;
    int wh = work.bottom - work.top;
    int availW = ww * 82 / 100 - 24;
    int availH = wh * 78 / 100 - IMGVIEW_BAR_H - 20;
    if (availW < 200) availW = 200;
    if (availH < 150) availH = 150;

    double s = (double)availW / (double)iw;
    double sy = (double)availH / (double)ih;
    if (sy < s) s = sy;
    if (s > 3.0) s = 3.0;        /* 小图放大到 3 倍就够了，再大全是马赛克 */
    if (s <= 0) s = 1.0;

    int dw = (int)(iw * s), dh = (int)(ih * s);
    if (dw < 64) dw = 64;
    if (dh < 64) dh = 64;

    int winW = dw + 24;
    int winH = dh + IMGVIEW_BAR_H + 12;
    if (winW < 380) winW = 380;
    if (winH < 260) winH = 260;
    if (winW > ww) winW = ww;
    if (winH > wh) winH = wh;

    int x = work.left + (ww - winW) / 2;
    int y = work.top + (wh - winH) / 2;

    s_imgView = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                                L"LMSImgView", L"", WS_POPUP | WS_CLIPCHILDREN,
                                x, y, winW, winH, NULL, NULL, s_hInst, NULL);
    if (!s_imgView) { lms_img_free(&c->img); free(c); return; }
    SetWindowLongPtrW(s_imgView, GWLP_USERDATA, (LONG_PTR)c);

    HWND btn = CreateWindowExW(0, L"BUTTON", L"关  闭",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        winW - 116, winH - 38, 100, 28,
        s_imgView, (HMENU)(INT_PTR)IDC_IMGVIEW_CLOSE, s_hInst, NULL);
    SendMessageW(btn, WM_SETFONT, (WPARAM)(s_fView ? s_fView : s_fBody), TRUE);

    ShowWindow(s_imgView, SW_SHOW);
    SetForegroundWindow(s_imgView);
    SetFocus(s_imgView);
    SetWindowPos(s_imgView, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    /* 普通通知的卡片本来 6 秒就自动关，学生刚点开大图就整个消失。
       预览期间先停表，关掉预览后再给 10 秒。 */
    if (s_card && !s_msgNeedAck) KillTimer(s_card, 1);
}

static void close_msg_card(void);

/* 兜底：万一点击还是落到了卡片本身（老系统上 STATIC 行为差异、
   或者点到缩略图边缘），把坐标换算到图片区再做一次命中测试。
   图片区自己能收 WM_LBUTTONDOWN 时根本走不到这里。 */
static bool card_img_click(HWND card, LPARAM lp) {
    HWND bar = GetDlgItem(card, IDC_CARD_IMG);
    if (!bar || !IsWindowVisible(bar)) return false;
    DWORD_PTR rd = 0;
    if (!GetWindowSubclass(bar, ImgBarProc, 1, &rd) || !rd) return false;
    imgbar_ctx_t* c = (imgbar_ctx_t*)rd;
    if (!c->pay) return false;

    POINT pt;
    pt.x = (LONG)(short)LOWORD(lp);
    pt.y = (LONG)(short)HIWORD(lp);
    RECT rc;
    GetWindowRect(bar, &rc);
    POINT tl = { rc.left, rc.top };
    ScreenToClient(card, &tl);
    pt.x -= tl.x;
    pt.y -= tl.y;

    int i = imgbar_hit_test(c->pay, (int)pt.x, (int)pt.y);
    if (i < 0) return false;
    img_view_open(c->pay, i);
    return true;
}

static void confirm_current(void) {
    if (s_hasCurrent && s_msgId) lms_agent_ack(s_msgId, s_msgSession);
    close_msg_card();
}

static LRESULT CALLBACK MsgCardProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT:
        paint_card(hwnd);
        return 0;
    case WM_LBUTTONDOWN:
        /* 兜底路径：图片区的点击没被图片区自己吃掉时在这里补一次 */
        if (card_img_click(hwnd, lp)) { SetFocus(hwnd); return 0; }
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
    img_view_close();
    if (s_card) { DestroyWindow(s_card); s_card = NULL; }
    if (s_layer) { DestroyWindow(s_layer); s_layer = NULL; }
    s_cardBody = s_cardImgBar = s_cardFoot = s_cardBtn = NULL;
    /* 同上：卡片活着的时候图片区还在读 payload，窗口销毁后才释放。
       漏了这一步就是"收到带图消息就崩"——绘制时读的已经是释放过的内存。 */
    if (s_current.rich) {
        lms_rich_free((lms_rich_payload_t*)s_current.rich);
        s_current.rich = NULL;
    }
    s_hasCurrent = false;
    s_msgId = 0;
    s_msgSession = 0;
    s_msgNeedAck = false;
    show_next_msg();
}

/* ------------------------------------------------------------------ */
/* 卡片几何：高度按内容测算，位置始终贴住右下角                        */
/* ------------------------------------------------------------------ */

/* 卡片右下角定位：底边贴住工作区，上方让开常驻卡片。 */
static void card_pos(int h, int* px, int* py) {
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.right - MSG_CARD_W - 16;
    int y = work.bottom - h - 16;
    if (s_pinActive) y -= s_pinH + 8;
    if (y < work.top) y = work.top;
    if (x < work.left) x = work.left;
    *px = x;
    *py = y;
}

/* 卡片最大高度：工作区的 62%。再高整块屏幕就被挡死了，投影下也读不完。 */
static int card_max_h(void) {
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int h = (work.bottom - work.top) * 62 / 100;
    if (h < MSG_CARD_H) h = MSG_CARD_H;
    return h;
}

/* 正文区最多能占多高：扣掉顶部留白、页脚和图片区。 */
static int body_max_h(int imgH) {
    int avail = card_max_h() - CARD_PAD_TOP - CARD_FOOT_H
                - (imgH > 0 ? imgH + 8 : 0);
    if (avail < 72) avail = 72;
    return avail;
}

static int card_height(int bodyH, int imgH) {
    return CARD_PAD_TOP + bodyH + (imgH > 0 ? imgH + 8 : 0) + CARD_FOOT_H;
}

static void card_layout(HWND body, HWND imgbar, HWND foot, HWND btn,
                        int bodyH, int imgH, int cardH) {
    int bw = MSG_CARD_W - CARD_PAD_X * 2;
    if (body) MoveWindow(body, CARD_PAD_X, CARD_PAD_TOP, bw, bodyH, TRUE);
    if (imgbar)
        MoveWindow(imgbar, CARD_PAD_X, CARD_PAD_TOP + bodyH + 8, bw, imgH, TRUE);
    /* 页脚文字给按钮让位：卡片 400 宽时 260 会和「确认」贴在一起 */
    if (foot) MoveWindow(foot, CARD_PAD_X, cardH - 36, bw - 108, 20, TRUE);
    if (btn) MoveWindow(btn, MSG_CARD_W - 116, cardH - 42, 96, 30, TRUE);
}

/* 纯文本正文需要多高：按卡片正文宽度折行量一遍，别像以前那样固定 104px
   把长消息截掉一半。 */
static int static_text_height(const WCHAR* wb, int width) {
    if (!wb || !wb[0]) return 24;
    HDC dc = GetDC(NULL);
    HGDIOBJ of = SelectObject(dc, s_fBody);
    RECT rc = { 0, 0, width, 0 };
    DrawTextW(dc, wb, -1, &rc, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, of);
    ReleaseDC(NULL, dc);
    int h = rc.bottom - rc.top + 8;
    return h;
}

/* 富文本正文需要多高：用 EM_FORMATRANGE 按目标宽度排一遍版，返回值是
   结束行的 y 坐标（twips）。字号、行距、项目符号都由 RichEdit 自己算，
   比自己按行数乘行高准。 */
static int rich_content_height(HWND h, int width) {
    if (!h || width <= 0) return 0;
    HDC dc = GetDC(h);
    if (!dc) return 0;
    int dpiX = GetDeviceCaps(dc, LOGPIXELSX);
    int dpiY = GetDeviceCaps(dc, LOGPIXELSY);
    if (dpiX <= 0) dpiX = 96;
    if (dpiY <= 0) dpiY = 96;

    FORMATRANGE fr;
    ZeroMemory(&fr, sizeof(fr));
    fr.hdc = fr.hdcTarget = dc;
    fr.rc.left = 0;
    fr.rc.top = 0;
    fr.rc.right = MulDiv(width, 1440, dpiX);
    fr.rc.bottom = 1440 * 100;          /* 100 英寸，够放下任何一条消息 */
    fr.rcPage = fr.rc;
    fr.chrg.cpMin = 0;
    fr.chrg.cpMax = -1;
    LONG ty = (LONG)SendMessageW(h, EM_FORMATRANGE, FALSE, (LPARAM)&fr);
    SendMessageW(h, EM_FORMATRANGE, FALSE, 0);   /* 释放排版缓存 */
    ReleaseDC(h, dc);

    /* 按行数再估一遍，两个取大的：FORMATRANGE 的单位换算一旦有个偏差，
       靠行数兜住，宁可多留一行白也不能把最后几行藏进滚动条。 */
    int lines = (int)SendMessageW(h, EM_GETLINECOUNT, 0, 0);
    int est = (lines > 0) ? lines * MulDiv(13, dpiY, 96) + 8 : 0;
    int px = (ty > 0) ? MulDiv((int)ty, dpiY, 1440) + 8 : 0;
    if (px < est) px = est;
    return px;                                   /* 上下各留一点内边距 */
}

/* 一次消息卡片的纵向位置：有常驻卡片时往上让一格，别叠在一起。 */
static int msg_card_top(void) {
    int x = 0, y = 0;
    card_pos(s_cardH, &x, &y);
    (void)x;
    return y;
}

static void close_pin(void) {
    /* 卡片要没了，挂在它上面的预览窗一起收 */
    img_view_close();
    if (s_pin) { DestroyWindow(s_pin); s_pin = NULL; }
    /* 卡片销毁之后才能释放图片载荷：图片区控件在 WM_PAINT 里还要读它 */
    if (s_pinRich) { lms_rich_free((lms_rich_payload_t*)s_pinRich); s_pinRich = NULL; }
    s_pinActive = false;
    s_pinId = 0;
    s_pinSession = 0;
}

/* 常驻消息：右下角置顶，不铺遮罩、不抢焦点、不自动关闭。
   新的一条直接替换旧的——教室里同时只该有一条常驻通知。
   没有标题，正文从卡片顶端开始，卡片高度按内容长到屏幕允许的上限。 */
static void show_pin(lms_ui_msg_t* m) {
    ensure_objects();
    close_pin();

    WCHAR wb[LMS_MAX_BODY + 8];
    u2w(m->body, wb, (int)(sizeof(wb) / sizeof(wb[0])));

    lms_rich_payload_t* pay = (lms_rich_payload_t*)m->rich;
    int imgH = rich_img_height(pay);
    int bodyW = MSG_CARD_W - CARD_PAD_X * 2;
    int bmax = body_max_h(imgH);

    /* 常驻消息要一直挂着，正文尽量一次显示完：先量出需要多高，
       超过屏幕上限才让它内部滚动。 */
    int bodyH = pay ? 140 : static_text_height(wb, bodyW);
    if (bodyH < 72) bodyH = 72;
    if (bodyH > bmax) bodyH = bmax;

    int cardH = card_height(bodyH, imgH);
    s_pinH = cardH;

    s_pinActive = true;
    s_pinId = m->id;
    s_pinSession = m->session;

    /* 常驻卡片自己不做"让位"偏移，直接把底边贴住工作区 */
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
    if (!s_pin) {
        s_pinActive = false;
        s_pinH = MSG_CARD_H;
        lms_rich_free((lms_rich_payload_t*)m->rich);   /* 没接管就自己收拾 */
        return;
    }
    s_pinRich = m->rich;    /* 所有权交给常驻卡片，close_pin() 负责释放 */

    HWND hBody;
    if (pay) {
        hBody = rich_body_create(s_pin, IDC_CARD_BODY, CARD_PAD_X, CARD_PAD_TOP,
                                 bodyW, bodyH);
        if (hBody) {
            SendMessageW(hBody, WM_SETFONT, (WPARAM)s_fBody, TRUE);
            rich_load_rtf(hBody, pay->rtf, pay->rtf_len);
        }
    } else {
        hBody = CreateWindowExW(0, L"STATIC", wb,
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            CARD_PAD_X, CARD_PAD_TOP, bodyW, bodyH, s_pin,
            (HMENU)(INT_PTR)IDC_CARD_BODY, s_hInst, NULL);
    }
    HWND hImg = NULL;
    if (pay && imgH > 0)
        hImg = rich_img_create(s_pin, IDC_CARD_IMG, CARD_PAD_X,
                               CARD_PAD_TOP + bodyH + 8, bodyW, imgH, pay);
    HWND hFoot = CreateWindowExW(0, L"STATIC", L"来自教师机 · 常驻消息",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        CARD_PAD_X, cardH - 36, 300, 20, s_pin,
        (HMENU)(INT_PTR)IDC_CARD_FOOT, s_hInst, NULL);

    /* 富文本正文的字体/格式来自 RTF 本身。STREAMIN 之后再发 WM_SETFONT，
       RichEdit 会把字符格式（加粗/字号/颜色）全洗回控件默认值，正文就成
       "纯文本"了。所以只在走 STATIC 的纯文本分支才设字体。 */
    if (!pay) SendMessageW(hBody, WM_SETFONT, (WPARAM)s_fBody, TRUE);
    SendMessageW(hFoot, WM_SETFONT, (WPARAM)s_fBody, TRUE);

    /* 富文本要加载完才知道真实高度：量出来再定卡片高度，然后统一排一遍 */
    if (pay && hBody) {
        int need = rich_content_height(hBody, bodyW - 6);
        if (need > 0) {
            if (need < 72) need = 72;
            bodyH = (need < bmax) ? need : bmax;
        }
        int nh = card_height(bodyH, imgH);
        if (nh != cardH) {
            cardH = nh;
            s_pinH = cardH;
            int ny = work.bottom - cardH - 16;
            if (ny < work.top) ny = work.top;
            SetWindowPos(s_pin, NULL, x, ny, MSG_CARD_W, cardH,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    card_layout(hBody, hImg, hFoot, NULL, bodyH, imgH, cardH);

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
    int bodyW = MSG_CARD_W - CARD_PAD_X * 2;
    int bmax = body_max_h(imgH);

    WCHAR wb[LMS_MAX_BODY + 8], wf[128];
    u2w(s_current.body, wb, (int)(sizeof(wb) / sizeof(wb[0])));

    /* 没有标题，正文从顶端开始。高度按正文实际需要算，最多占到屏幕的
       62%；再长的部分在 RichEdit 里滚动，不把卡片撑出屏幕。 */
    int bodyH = pay ? 140 : static_text_height(wb, bodyW);
    if (bodyH < 72) bodyH = 72;
    if (bodyH > bmax) bodyH = bmax;

    int cardH = card_height(bodyH, imgH);
    s_cardH = cardH;

    /* 只有"需要确认"的消息才铺全屏遮罩；普通通知不该挡住学生操作 */
    if (s_msgNeedAck) s_layer = create_layer(false);

    int x, y;
    card_pos(cardH, &x, &y);

    s_card = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                             L"LMSNotifyCard", L"", WS_POPUP,
                             x, y, MSG_CARD_W, cardH,
                             NULL, NULL, s_hInst, NULL);
    if (!s_card) { close_msg_card(); return; }

    SYSTEMTIME st;
    GetLocalTime(&st);
    _snwprintf(wf, 128, L"来自教师机 · %02d:%02d", st.wHour, st.wMinute);
    wf[127] = L'\0';

    HWND hBody;
    if (pay) {
        hBody = rich_body_create(s_card, IDC_CARD_BODY, CARD_PAD_X, CARD_PAD_TOP,
                                 bodyW, bodyH);
        if (hBody) {
            SendMessageW(hBody, WM_SETFONT, (WPARAM)s_fBody, TRUE);
            rich_load_rtf(hBody, pay->rtf, pay->rtf_len);
        }
    } else {
        hBody = CreateWindowExW(0, L"STATIC", wb,
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            CARD_PAD_X, CARD_PAD_TOP, bodyW, bodyH, s_card,
            (HMENU)(INT_PTR)IDC_CARD_BODY, s_hInst, NULL);
    }
    HWND hImg = NULL;
    if (pay && imgH > 0)
        hImg = rich_img_create(s_card, IDC_CARD_IMG, CARD_PAD_X,
                               CARD_PAD_TOP + bodyH + 8, bodyW, imgH, pay);
    HWND hFoot = CreateWindowExW(0, L"STATIC", wf,
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        CARD_PAD_X, cardH - 36, 240, 20, s_card,
        (HMENU)(INT_PTR)IDC_CARD_FOOT, s_hInst, NULL);

    /* 富文本正文的字体/格式来自 RTF 本身。STREAMIN 之后再发 WM_SETFONT，
       RichEdit 会把字符格式（加粗/字号/颜色）全洗回控件默认值，正文就成
       "纯文本"了。所以只在走 STATIC 的纯文本分支才设字体。 */
    if (!pay) SendMessageW(hBody, WM_SETFONT, (WPARAM)s_fBody, TRUE);
    SendMessageW(hFoot, WM_SETFONT, (WPARAM)s_fBody, TRUE);

    s_cardBody = hBody;
    s_cardImgBar = hImg;
    s_cardFoot = hFoot;

    HWND hFocus = s_card;
    s_cardBtn = NULL;
    if (s_msgNeedAck) {
        s_cardBtn = CreateWindowExW(0, L"BUTTON", L"确  认",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            MSG_CARD_W - 116, cardH - 42, 96, 30,
            s_card, (HMENU)(INT_PTR)IDC_CARD_BTN, s_hInst, NULL);
        SendMessageW(s_cardBtn, WM_SETFONT, (WPARAM)s_fBody, TRUE);
        hFocus = s_cardBtn;
    }

    /* 富文本加载完才知道真实高度：量出来再定卡片高度并重排 */
    if (pay && hBody) {
        int need = rich_content_height(hBody, bodyW - 6);
        if (need > 0) {
            if (need < 72) need = 72;
            bodyH = (need < bmax) ? need : bmax;
        }
        int nh = card_height(bodyH, imgH);
        if (nh != cardH) {
            cardH = nh;
            s_cardH = cardH;
            int nx, ny;
            card_pos(cardH, &nx, &ny);
            SetWindowPos(s_card, NULL, nx, ny, MSG_CARD_W, cardH,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    card_layout(s_cardBody, s_cardImgBar, s_cardFoot, s_cardBtn,
                bodyH, imgH, cardH);

    /* 普通通知不阻断，到点自己消失。阅读时间按正文高度给：
       固定 6 秒的话，一段百来字的通知学生根本看不完。 */
    if (!s_msgNeedAck) {
        int ms = 6000 + (bodyH / 20) * 1000;
        if (ms > 20000) ms = 20000;
        SetTimer(s_card, 1, (UINT)ms, NULL);
    }

    ShowWindow(s_card, SW_SHOW);
    SetForegroundWindow(s_card);
    /* 焦点给按钮或卡片本身，别落到正文 RichEdit 上：
       正文拿到焦点会出现光标和选区高亮，看着像格式坏了。
       必须放在 SetForegroundWindow 之后，否则会被抢走。 */
    if (hFocus) SetFocus(hFocus);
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

    /* 大图预览窗：独立 POPUP，不碰卡片的布局逻辑 */
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = ImgViewProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"LMSImgView";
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

    /* 富文本载荷的所有权：显示/排队时交给卡片，卡片关闭时才释放。
       这里默认"处理完就释放"，只有真正接管的分支把 keep 置 true，
       否则队列里的图会被提前 free 掉，卡片一绘制就踩空。 */
    bool keep_rich = false;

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
            if (s_qn < 8) { s_queue[s_qn++] = *m; keep_rich = true; }
            else LOG_WARN("lms-ui: message queue full, dropping");
        } else {
            show_message(m);
            keep_rich = true;     /* 卡片已接管（失败时 close_msg_card 会释放） */
        }
        break;

    case LMS_UI_MSG_PIN:
        /* 常驻消息不排队、不参与一次消息的队列：它要立刻显示 */
        show_pin(m);
        keep_rich = true;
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
                    /* 队列里这条不会显示了，它攥着的图片载荷要还回去 */
                    if (s_queue[r].rich) {
                        lms_rich_free((lms_rich_payload_t*)s_queue[r].rich);
                        s_queue[r].rich = NULL;
                    }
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

    if (!keep_rich && m->rich) {
        lms_rich_free((lms_rich_payload_t*)m->rich);
        m->rich = NULL;
    }
    free(m);
}

void lms_ui_shutdown(void) {
    img_view_close();
    close_pin();
    if (s_card) DestroyWindow(s_card);
    if (s_layer) DestroyWindow(s_layer);
    if (s_ckCard) DestroyWindow(s_ckCard);
    if (s_ckLayer) DestroyWindow(s_ckLayer);
    s_card = s_layer = s_ckCard = s_ckLayer = NULL;
    s_cardBody = s_cardImgBar = s_cardFoot = s_cardBtn = NULL;
    /* 退出前把还在排队的消息连同图片一起放掉，别留到最后 */
    for (int i = 0; i < s_qn; i++) {
        if (s_queue[i].rich) {
            lms_rich_free((lms_rich_payload_t*)s_queue[i].rich);
            s_queue[i].rich = NULL;
        }
    }
    s_qn = 0;
    if (s_current.rich) {
        lms_rich_free((lms_rich_payload_t*)s_current.rich);
        s_current.rich = NULL;
    }
    s_hasCurrent = false;
    s_ckActive = false;

    if (s_fTitle) DeleteObject(s_fTitle);
    if (s_fBody) DeleteObject(s_fBody);
    if (s_fBig) DeleteObject(s_fBig);
    if (s_fView) DeleteObject(s_fView);
    if (s_brWhite) DeleteObject(s_brWhite);
    if (s_brAccent) DeleteObject(s_brAccent);
    if (s_brDim) DeleteObject(s_brDim);
    if (s_penBorder) DeleteObject(s_penBorder);
    if (s_penAccent) DeleteObject(s_penAccent);
    s_fTitle = s_fBody = s_fBig = s_fView = NULL;
    s_brWhite = s_brAccent = s_brDim = NULL;
    s_penBorder = s_penAccent = NULL;
}
