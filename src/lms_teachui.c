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

static HWND s_hwnd;
static HWND s_list;
static HWND s_stat;
static HWND s_msgGroup;
static HWND s_msgStat;
static HWND s_attGroup;
static HWND s_attStat;
static HWND s_event;
static HWND s_cls;
static HWND s_deadline;

/* 三页签 */
static HWND s_tab;
static HWND s_pageAtt, s_pageStu, s_pageSys;
static HWND s_stuList, s_stuStat, s_stuFilter;
static lms_roster_row_t s_stu[LMS_MAX_ROSTER];
static int  s_stuN;
static char s_view_cls[32];      /* 在线列表当前只看哪个班；空 = 全部 */
static HWND s_stuDlg;
static int  s_stuEditIdx = -1;
static lms_roster_row_t s_stuEdit;

static void students_load(void);
static void update_view_button(void);

static HFONT s_font;
static HFONT s_fontBold;
static HBRUSH s_bg;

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
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}

static void w2a_ansi(const WCHAR* w, char* out, int cap) {
    out[0] = '\0';
    if (!w || cap <= 0) return;
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}

static void ensure_font(void) {
    if (s_font) return;
    int dpi = GetDeviceCaps(GetDC(NULL), LOGPIXELSY);
    s_font = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    s_fontBold = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    s_bg = CreateSolidBrush(RGB(245, 246, 248));
}

static HWND mk_label(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, L"STATIC", t, WS_CHILD | WS_VISIBLE | SS_LEFT,
                             x, y, w, h, p, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    return c;
}

static HWND mk_edit(HWND p, int id, int x, int y, int w, int h, DWORD style) {
    DWORD extra = (style & ES_MULTILINE) ? 0 : ES_AUTOHSCROLL;
    HWND c = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | extra | style,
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

static HWND mk_check(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, L"BUTTON", t,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                             x, y, w, h, p, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    return c;
}

static HWND mk_group(HWND p, int id, const WCHAR* t, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, L"BUTTON", t, WS_CHILD | WS_VISIBLE | BS_GROUPBOX,
                             x, y, w, h, p, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    return c;
}

/* 控件现在挂在三个页签子窗口上，GetDlgItem(主窗口, id) 找不到。
   统一走这里：先按给定父窗口找，找不到再到三个页面里找。 */
static HWND ctl_of(HWND p, int id) {
    if (!p) return NULL;
    HWND h = GetDlgItem(p, id);
    if (h) return h;
    if (p != s_hwnd) return NULL;
    HWND pages[3] = { s_pageAtt, s_pageStu, s_pageSys };
    for (int i = 0; i < 3; i++) {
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
}

/* ------------------------------------------------------------------ */
/* 班级下拉 / 统计                                                     */
/* ------------------------------------------------------------------ */

static void refresh_classes(void) {
    if (!s_cls) return;
    WCHAR cur[64] = L"";
    GetWindowTextW(s_cls, cur, 64);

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

static void update_stats(void) {
    const char* view = s_view_cls;
    int online = view[0] ? lms_teacher_online_class_count(view)
                         : lms_teacher_online_count();
    int roster = view[0] ? lms_teacher_roster_class_count(view)
                         : lms_teacher_roster_count();

    int total = 0, signed_n = 0, on = 0, absent = 0;
    lms_teacher_attend_stats(&total, &signed_n, &on, &absent);

    /* 签到数字只在"看的就是正在签到的班"时才有意义 */
    char acls[32] = "";
    lms_teacher_attend_class(acls, sizeof(acls));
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
            _snwprintf(w, 256, L"%ls · 在线 %d 台 · 名单 %d 人 · 已签到 %d / %d%s",
                       wv, online, roster, signed_n, total,
                       unbound > 0 ? L" · 另有机器不在本班名单" : L"");
        else
            _snwprintf(w, 256, L"%ls · 在线 %d 台 · 名单 %d 人%s",
                       wv, online, roster,
                       unbound > 0 ? L" · 另有机器不在本班名单" : L"");
    } else if (attend_visible) {
        _snwprintf(w, 256, L"在线 %d 台 · 名单 %d 人 · 已签到 %d / %d",
                   online, roster, signed_n, total);
    } else {
        _snwprintf(w, 256, L"在线 %d 台 · 名单 %d 人", online, roster);
    }
    w[255] = 0;
    SetWindowTextW(s_stat, w);

    int cfg_total = 0, cfg_ok = 0, cfg_fail = 0, g_total = 0, g_ok = 0, g_fail = 0;
    lms_teacher_result(&cfg_total, &cfg_ok, &cfg_fail, &g_total, &g_ok, &g_fail);
    if (cfg_total > 0 || g_total > 0) {
        WCHAR wm[256];
        _snwprintf(wm, 256, L"配置：%d/%d 已确认，失败 %d　守护：%d/%d 已确认，失败 %d",
                   cfg_ok, cfg_total, cfg_fail, g_ok, g_total, g_fail);
        wm[255] = 0;
        SetWindowTextW(s_msgStat, wm);
    }

    if (total > 0) {
        WCHAR wa[256];
        _snwprintf(wa, 256, L"本班：%d 人 · 已签到 %d · 缺勤 %d · 在线 %d", total, signed_n, absent, on);
        wa[255] = 0;
        SetWindowTextW(s_attStat, wa);
    } else {
        SetWindowTextW(s_attStat, L"尚未开始签到");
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
    case WM_CREATE: {
        HINSTANCE hi = GetModuleHandleW(NULL);
        mk_group(hwnd, 0, L"下发内容（勾选要下发的组）", 12, 10, 580, 34);

        mk_check(hwnd, IDC_CFG_TIME, L"时间参数", 24, 22, 120, 20);
        mk_check(hwnd, IDC_CFG_WM, L"桌面水印", 160, 22, 120, 20);
        mk_check(hwnd, IDC_CFG_NL, L"网络防护", 296, 22, 120, 20);
        mk_check(hwnd, IDC_CFG_GUARD, L"进程守护", 432, 22, 120, 20);

        int y = 56;
        mk_label(hwnd, 0, L"服务器地址", 20, y + 3, 76, 20);
        mk_edit(hwnd, IDC_CFG_SERVER, 100, y, 200, 24, 0);
        mk_label(hwnd, 0, L"端口", 312, y + 3, 36, 20);
        mk_edit(hwnd, IDC_CFG_PORT, 352, y, 60, 24, ES_NUMBER);
        y += 32;
        mk_label(hwnd, 0, L"同步周期", 20, y + 3, 60, 20);
        mk_edit(hwnd, IDC_CFG_INTERVAL, 84, y, 56, 24, ES_NUMBER);
        mk_label(hwnd, 0, L"分钟", 146, y + 3, 34, 20);
        mk_label(hwnd, 0, L"重试", 190, y + 3, 34, 20);
        mk_edit(hwnd, IDC_CFG_RETRY, 228, y, 50, 24, ES_NUMBER);
        mk_label(hwnd, 0, L"秒", 284, y + 3, 20, 20);
        mk_label(hwnd, 0, L"超时", 316, y + 3, 34, 20);
        mk_edit(hwnd, IDC_CFG_TIMEOUT, 352, y, 60, 24, ES_NUMBER);
        mk_label(hwnd, 0, L"ms", 418, y + 3, 24, 20);
        y += 30;
        mk_label(hwnd, 0, L"阈值 max", 20, y + 3, 60, 20);
        mk_edit(hwnd, IDC_CFG_MAXOFF, 84, y, 60, 24, ES_NUMBER);
        mk_label(hwnd, 0, L"ms", 150, y + 3, 24, 20);
        mk_label(hwnd, 0, L"min", 186, y + 3, 30, 20);
        mk_edit(hwnd, IDC_CFG_MINOFF, 220, y, 60, 24, ES_NUMBER);
        mk_label(hwnd, 0, L"ms", 286, y + 3, 24, 20);
        y += 28;
        mk_check(hwnd, IDC_CFG_FORCE, L"激进模式", 20, y, 90, 20);
        mk_check(hwnd, IDC_CFG_SYNCSTART, L"启动即同步", 120, y, 110, 20);
        mk_check(hwnd, IDC_CFG_LARGE, L"允许跨年校时", 240, y, 130, 20);

        y += 34;
        mk_group(hwnd, 0, L"桌面水印", 12, y, 580, 76);
        mk_check(hwnd, IDC_CFG_WMEN, L"启用", 24, y + 20, 70, 20);
        mk_label(hwnd, 0, L"文字", 104, y + 23, 34, 20);
        mk_edit(hwnd, IDC_CFG_WMTEXT, 142, y + 20, 220, 24, 0);
        mk_label(hwnd, 0, L"字高", 24, y + 50, 34, 20);
        mk_edit(hwnd, IDC_CFG_WMSIZE, 62, y + 47, 56, 24, ES_NUMBER);
        mk_label(hwnd, 0, L"不透明度", 132, y + 50, 66, 20);
        mk_edit(hwnd, IDC_CFG_WMOP, 202, y + 47, 56, 24, ES_NUMBER);

        y += 86;
        mk_group(hwnd, 0, L"网络防护", 12, y, 580, 62);
        mk_check(hwnd, IDC_CFG_NLEN, L"启用", 24, y + 22, 70, 20);
        mk_check(hwnd, IDC_CFG_NLUI, L"锁住网卡面板", 110, y + 22, 140, 20);
        mk_check(hwnd, IDC_CFG_NLRE, L"网卡被禁自动恢复", 260, y + 22, 170, 20);

        y += 72;
        mk_group(hwnd, 0, L"进程守护", 12, y, 580, 168);
        mk_check(hwnd, IDC_CFG_GEN, L"启用守护", 24, y + 22, 100, 20);
        mk_label(hwnd, 0, L"扫描周期", 140, y + 25, 60, 20);
        mk_edit(hwnd, IDC_CFG_GINT, 204, y + 22, 60, 24, ES_NUMBER);
        mk_label(hwnd, 0, L"ms", 270, y + 25, 24, 20);
        mk_label(hwnd, 0, L"保活（每行一个全路径）", 24, y + 52, 220, 20);
        mk_edit(hwnd, IDC_CFG_KEEP, 24, y + 72, 270, 82, ES_MULTILINE | ES_WANTRETURN | WS_VSCROLL);
        mk_label(hwnd, 0, L"禁止（每行一个 exe 名）", 306, y + 52, 220, 20);
        mk_edit(hwnd, IDC_CFG_BLOCK, 306, y + 72, 270, 82, ES_MULTILINE | ES_WANTRETURN | WS_VSCROLL);

        y += 178;
        mk_button(hwnd, IDC_CFG_SEND_SEL, L"下发给选中", 20, y, 120, 30);
        mk_button(hwnd, IDC_CFG_SEND_ALL, L"下发给全部", 150, y, 120, 30);
        mk_button(hwnd, IDC_CFG_CLOSE, L"关闭", 500, y, 90, 30);
        mk_label(hwnd, IDC_CFG_STATUS, L"未下发", 20, y + 38, 570, 40);

        (void)hi;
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
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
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
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassW(&wc);

    RECT pr;
    GetWindowRect(s_hwnd, &pr);
    int w = 610, h = 660;
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;

    EnableWindow(s_hwnd, FALSE);
    s_cfgDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LMSRemoteCfg", L"远程配置下发",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU,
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
    case WM_CREATE: {
        if (!s_standalone) {
            mk_group(hwnd, 0, L"本机角色", 12, 10, 456, 68);
            HWND s1 = CreateWindowExW(0, L"BUTTON", L"学生端（连接教师机）",
                WS_CHILD | WS_VISIBLE | WS_GROUP | BS_AUTORADIOBUTTON,
                24, 32, 190, 22, hwnd, (HMENU)(INT_PTR)IDC_LOC_STUDENT, GetModuleHandleW(NULL), NULL);
            HWND s2 = CreateWindowExW(0, L"BUTTON", L"教师端（监听学生）",
                WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON,
                230, 32, 180, 22, hwnd, (HMENU)(INT_PTR)IDC_LOC_TEACHER, GetModuleHandleW(NULL), NULL);
            SendMessageW(s1, WM_SETFONT, (WPARAM)s_font, TRUE);
            SendMessageW(s2, WM_SETFONT, (WPARAM)s_font, TRUE);

            mk_label(hwnd, 0, L"教师机地址", 20, 96, 76, 20);
            mk_edit(hwnd, IDC_LOC_HOST, 104, 93, 200, 24, 0);
        } else {
            mk_label(hwnd, 0, L"教师端独立程序：只监听学生，不连接别人。", 20, 18, 430, 20);
        }

        int y = s_standalone ? 52 : 96;
        mk_label(hwnd, 0, L"监听端口", 20, y + 3, 76, 20);
        mk_edit(hwnd, IDC_LOC_PORT, 104, y, 64, 24, ES_NUMBER);
        mk_label(hwnd, 0, L"共享密钥", 20, y + 36, 76, 20);
        mk_edit(hwnd, IDC_LOC_TOKEN, 104, y + 33, 200, 24, ES_PASSWORD);
        mk_label(hwnd, 0, L"心跳(秒)", 320, y + 36, 60, 20);
        mk_edit(hwnd, IDC_LOC_HB, 386, y + 33, 44, 24, ES_NUMBER);

        if (!s_standalone) {
            mk_label(hwnd, 0, L"教师端只监听端口，学生端只连出；密钥留空表示不校验。", 20, 168, 430, 20);
            mk_label(hwnd, 0, L"改完需要重启程序（角色/端口在建连时读取）。", 20, 190, 430, 20);
        } else {
            mk_label(hwnd, 0, L"密钥要和学生端一致；端口被占用时改这里再重启。", 20, 150, 430, 20);
            mk_label(hwnd, 0, L"改完需要重启 teacher.exe 才会重新监听。", 20, 172, 430, 20);
        }

        mk_button(hwnd, IDC_LOC_SAVE, L"保存", 288, 226, 90, 30);
        mk_button(hwnd, IDC_LOC_CANCEL, L"取消", 386, 226, 90, 30);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_LOC_SAVE: local_save(hwnd); return 0;
        case IDC_LOC_CANCEL: DestroyWindow(hwnd); return 0;
        default: break;
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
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
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassW(&wc);

    RECT pr;
    GetWindowRect(s_hwnd, &pr);
    int w = 500, h = 300;
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;

    EnableWindow(s_hwnd, FALSE);
    s_localDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LMSLocalCfg", L"本机设置",
                                 WS_POPUP | WS_CAPTION | WS_SYSMENU,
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

/* 导入成功/失败的统一收尾：刷新下拉框、列表和统计。 */
static void roster_applied(bool ok, const char* err) {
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
    _snwprintf(msg, 256, L"名单已导入：%d 人。", lms_teacher_roster_count());
    msg[255] = 0;
    MessageBoxW(s_hwnd, msg, L"导入成功", MB_ICONINFORMATION);
}

static void roster_import(void) {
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
    char err[256] = "";
    roster_applied(lms_teacher_roster_load(apath, err, sizeof(err)), err);
}

/* 从 Excel/WPS 粘贴：选中区域 Ctrl+C，点这里。走的就是 TSV 解析，
   和 CSV 导入等价，导入后同样落一份 roster.csv。 */
static void roster_paste(void) {
    int old = lms_teacher_roster_count();
    if (old > 0 &&
        MessageBoxW(s_hwnd,
            L"粘贴的名单会替换当前名单，是否继续？",
            L"粘贴名单", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;

    char err[256] = "";
    roster_applied(lms_teacher_roster_paste(err, sizeof(err)), err);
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
    WCHAR st[128];
    _snwprintf(st, 128, L"已发送给 %d 台%s", n, ack ? L"，等待确认…" : L"（通知，不阻断）");
    st[127] = 0;
    SetWindowTextW(s_msgStat, st);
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
    case WM_ERASEBKGND: {
        HDC dc = (HDC)wp;
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, s_bg);
        return 1;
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
    int tabW = rc.right - 16, tabH = rc.bottom - 16;
    if (tabW < 200) tabW = 200;
    if (tabH < 120) tabH = 120;
    MoveWindow(s_tab, 8, 8, tabW, tabH, TRUE);

    RECT pr;
    GetClientRect(s_tab, &pr);
    TabCtrl_AdjustRect(s_tab, FALSE, &pr);

    POINT pt;
    pt.x = pr.left;
    pt.y = pr.top;
    ClientToScreen(s_tab, &pt);
    ScreenToClient(hwnd, &pt);

    int w = pr.right - pr.left, h = pr.bottom - pr.top;
    if (w < 200) w = 200;
    if (h < 120) h = 120;

    HWND pages[3] = { s_pageAtt, s_pageStu, s_pageSys };
    for (int i = 0; i < 3; i++) {
        if (pages[i]) MoveWindow(pages[i], pt.x, pt.y, w, h, TRUE);
    }
}

static void show_page(int idx) {
    HWND pages[3] = { s_pageAtt, s_pageStu, s_pageSys };
    for (int i = 0; i < 3; i++) {
        if (!pages[i]) continue;
        ShowWindow(pages[i], i == idx ? SW_SHOW : SW_HIDE);
    }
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
    int listH = H - 232;
    if (listH < 150) listH = 150;

    MoveWindow(s_stat, 74, 8, W - 82, 22, TRUE);
    MoveWindow(s_list, 0, 38, W - 320, listH, TRUE);
    MoveWindow(s_msgGroup, W - 304, 38, 304, listH, TRUE);

    int gx = W - 290, gy = 38;
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_TITLE_LBL), gx, gy + 26, 40, 20, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_TITLE), gx + 44, gy + 22, 232, 24, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_BODY_LBL), gx, gy + 58, 40, 20, TRUE);

    int bodyH = listH - 170;
    if (bodyH < 70) bodyH = 70;
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_BODY), gx, gy + 76, 276, bodyH, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MSG_ACK), gx, gy + listH - 82, 230, 22, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_SEND_SEL), gx, gy + listH - 52, 132, 30, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_SEND_ALL), gx + 142, gy + listH - 52, 134, 30, TRUE);
    MoveWindow(s_msgStat, gx, gy + listH - 18, 276, 14, TRUE);

    int ay = H - 190;
    MoveWindow(s_attGroup, 0, ay, W, 186, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_CLS_LBL), 14, ay + 28, 36, 20, TRUE);
    MoveWindow(s_cls, 54, ay + 24, 126, 200, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_CLASS_SWITCH), 186, ay + 23, 78, 26, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_DEADLINE_LBL), 274, ay + 28, 32, 20, TRUE);
    MoveWindow(s_deadline, 306, ay + 26, 52, 24, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_MIN_LBL), 364, ay + 28, 40, 20, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_ATT_START), 8, ay + 64, 118, 30, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_ATT_STOP), 134, ay + 64, 118, 30, TRUE);
    MoveWindow(GetDlgItem(s_pageAtt, IDC_LMS_BTN_EXPORT), 260, ay + 64, 118, 30, TRUE);
    MoveWindow(s_attStat, 8, ay + 108, W - 20, 20, TRUE);
    MoveWindow(s_event, 8, ay + 132, W - 20, 20, TRUE);
}

static void build_att(HWND page) {
    mk_button(page, IDC_LMS_BTN_REFRESH, L"刷新", 0, 4, 64, 28);
    s_stat = mk_label(page, IDC_LMS_STAT, L"正在加载…", 74, 8, 400, 22);

    s_list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SHOWSELALWAYS,
        0, 38, 700, 380, page, (HMENU)(INT_PTR)IDC_LMS_LIST, GetModuleHandleW(NULL), NULL);
    SendMessageW(s_list, WM_SETFONT, (WPARAM)s_font, TRUE);
    ListView_SetExtendedListViewStyle(s_list,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);

    struct { const WCHAR* t; int w; } cols[] = {
        { L"状态", 54 }, { L"机器名", 104 }, { L"IP", 112 }, { L"班级", 64 },
        { L"姓名", 68 }, { L"学号", 84 }, { L"签到", 54 }, { L"消息", 46 },
        { L"偏差", 72 }, { L"心跳", 60 }
    };
    for (int i = 0; i < (int)(sizeof(cols) / sizeof(cols[0])); i++) {
        LVCOLUMNW c;
        ZeroMemory(&c, sizeof(c));
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        c.pszText = (LPWSTR)cols[i].t;
        c.cx = cols[i].w;
        c.iSubItem = i;
        ListView_InsertColumn(s_list, i, &c);
    }

    s_msgGroup = mk_group(page, 0, L"消息推送", 800, 38, 304, 380);
    mk_label(page, IDC_LMS_MSG_TITLE_LBL, L"标题", 814, 64, 40, 20);
    mk_edit(page, IDC_LMS_MSG_TITLE, 858, 60, 232, 24, 0);
    mk_label(page, IDC_LMS_MSG_BODY_LBL, L"正文", 814, 96, 40, 20);
    mk_edit(page, IDC_LMS_MSG_BODY, 814, 116, 276, 200,
            ES_MULTILINE | ES_WANTRETURN | WS_VSCROLL);
    HWND ack = mk_check(page, IDC_LMS_MSG_ACK, L"需要学生点「确认」才放行", 814, 340, 250, 22);
    SendMessageW(ack, BM_SETCHECK, BST_CHECKED, 0);
    mk_button(page, IDC_LMS_BTN_SEND_SEL, L"发给选中", 814, 368, 132, 30);
    mk_button(page, IDC_LMS_BTN_SEND_ALL, L"全体广播", 956, 368, 134, 30);
    s_msgStat = mk_label(page, IDC_LMS_MSG_STAT, L"未发送消息", 814, 404, 276, 20);

    s_attGroup = mk_group(page, 0, L"课堂签到", 0, 440, 1040, 186);
    mk_label(page, IDC_LMS_CLS_LBL, L"班级", 14, 468, 36, 20);
    s_cls = CreateWindowExW(WS_EX_CLIENTEDGE, L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        54, 464, 150, 200, page, (HMENU)(INT_PTR)IDC_LMS_CLS, GetModuleHandleW(NULL), NULL);
    SendMessageW(s_cls, WM_SETFONT, (WPARAM)s_font, TRUE);
    mk_label(page, IDC_LMS_DEADLINE_LBL, L"截止", 220, 468, 32, 20);
    s_deadline = mk_edit(page, IDC_LMS_DEADLINE, 252, 464, 52, 24, ES_NUMBER);
    SetDlgItemInt(page, IDC_LMS_DEADLINE, 20, FALSE);
    mk_button(page, IDC_LMS_BTN_CLASS_SWITCH, L"切换班级", 186, 464, 78, 26);
    mk_label(page, IDC_LMS_MIN_LBL, L"分钟", 364, 468, 40, 20);

    mk_button(page, IDC_LMS_BTN_ATT_START, L"开始签到", 8, 504, 118, 30);
    mk_button(page, IDC_LMS_BTN_ATT_STOP, L"结束签到", 134, 504, 118, 30);
    mk_button(page, IDC_LMS_BTN_EXPORT, L"导出结果", 260, 504, 118, 30);
    s_attStat = mk_label(page, IDC_LMS_ATT_STAT, L"尚未开始签到", 8, 544, 900, 20);
    s_event = mk_label(page, IDC_LMS_EVENT, L"", 8, 568, 1000, 20);
}

/* ------------------------------------------------------------------ */
/* 页二：学生管理                                                      */
/* ------------------------------------------------------------------ */

static void layout_stu(void) {
    if (!s_pageStu) return;
    RECT rc;
    GetClientRect(s_pageStu, &rc);
    int W = rc.right, H = rc.bottom;

    MoveWindow(s_stuList, 0, 78, W, H - 78 - 26, TRUE);
    MoveWindow(s_stuStat, 0, H - 22, W, 20, TRUE);
    MoveWindow(GetDlgItem(s_pageStu, IDC_LMS_STU_CLS_LBL), 0, 48, 36, 20, TRUE);
    MoveWindow(s_stuFilter, 40, 44, 180, 220, TRUE);
    MoveWindow(GetDlgItem(s_pageStu, IDC_LMS_STU_HINT), 234, 48, W - 240, 20, TRUE);
}

static void build_stu(HWND page) {
    mk_button(page, IDC_LMS_BTN_ROSTER,   L"导入名单", 0, 4, 88, 28);
    mk_button(page, IDC_LMS_BTN_PASTE,    L"粘贴名单", 96, 4, 88, 28);
    mk_button(page, IDC_LMS_BTN_STU_ADD,  L"新增学生", 202, 4, 86, 28);
    mk_button(page, IDC_LMS_BTN_STU_EDIT, L"编辑",     296, 4, 64, 28);
    mk_button(page, IDC_LMS_BTN_STU_DEL,  L"删除",     368, 4, 64, 28);

    mk_label(page, IDC_LMS_STU_CLS_LBL, L"班级", 0, 48, 36, 20);
    s_stuFilter = CreateWindowExW(WS_EX_CLIENTEDGE, L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        40, 44, 180, 220, page, (HMENU)(INT_PTR)IDC_LMS_STU_FILTER,
        GetModuleHandleW(NULL), NULL);
    SendMessageW(s_stuFilter, WM_SETFONT, (WPARAM)s_font, TRUE);

    mk_label(page, IDC_LMS_STU_HINT, L"双击一行可编辑；筛选只影响显示，不影响签到名单。",
             234, 48, 500, 20);

    s_stuList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SINGLESEL,
        0, 78, 700, 300, page, (HMENU)(INT_PTR)IDC_LMS_STU_LIST,
        GetModuleHandleW(NULL), NULL);
    SendMessageW(s_stuList, WM_SETFONT, (WPARAM)s_font, TRUE);
    ListView_SetExtendedListViewStyle(s_stuList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);

    struct { const WCHAR* t; int w; } cols[] = {
        { L"班级", 130 }, { L"学号", 110 }, { L"姓名", 110 },
        { L"IP", 130 }, { L"机号", 100 }
    };
    for (int i = 0; i < (int)(sizeof(cols) / sizeof(cols[0])); i++) {
        LVCOLUMNW c;
        ZeroMemory(&c, sizeof(c));
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        c.pszText = (LPWSTR)cols[i].t;
        c.cx = cols[i].w;
        c.iSubItem = i;
        ListView_InsertColumn(s_stuList, i, &c);
    }

    s_stuStat = mk_label(page, IDC_LMS_STU_STAT, L"", 0, 0, 400, 20);
}

/* ------------------------------------------------------------------ */
/* 页三：系统设置                                                      */
/* ------------------------------------------------------------------ */

static void build_sys(HWND page) {
    mk_group(page, IDC_LMS_SYS_GROUP, L"教师端设置", 0, 0, 620, 150);
    mk_button(page, IDC_LMS_BTN_CFG,      L"远程配置",   24, 44, 140, 34);
    mk_button(page, IDC_LMS_BTN_TIMESRC,  L"一键时间源", 180, 44, 140, 34);
    mk_button(page, IDC_LMS_BTN_LOCALCFG, L"本机设置",   336, 44, 140, 34);

    mk_label(page, 0, L"远程配置：给选中/全部学生批量下发时间、水印、网络防护、进程守护参数。",
             24, 92, 580, 20);
    mk_label(page, 0, L"一键时间源：把本机设为 NTP 源，并把地址广播给全班。",
             24, 116, 580, 20);
    mk_label(page, 0, L"本机设置：监听端口与共享密钥，改完需重启 teacher.exe。",
             24, 140, 580, 20);

    mk_group(page, 0, L"关于", 0, 168, 620, 92);
    mk_label(page, 0, L"机房管理（教师端）· 独立程序 teacher.exe", 24, 200, 500, 20);
    mk_label(page, 0, L"名单库：%ProgramData%\\LANTimeSync\\roster.db", 24, 224, 520, 20);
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
    case WM_CREATE: {
        ensure_font();
        mk_label(hwnd, 0, L"班级", 20, 24, 56, 20);
        mk_edit(hwnd, IDC_STU_E_CLS, 84, 20, 300, 26, 0);
        mk_label(hwnd, 0, L"学号", 20, 60, 56, 20);
        mk_edit(hwnd, IDC_STU_E_SID, 84, 56, 300, 26, 0);
        mk_label(hwnd, 0, L"姓名", 20, 96, 56, 20);
        mk_edit(hwnd, IDC_STU_E_NAME, 84, 92, 300, 26, 0);
        mk_label(hwnd, 0, L"IP", 20, 132, 56, 20);
        mk_edit(hwnd, IDC_STU_E_IP, 84, 128, 300, 26, 0);
        mk_label(hwnd, 0, L"机号", 20, 168, 56, 20);
        mk_edit(hwnd, IDC_STU_E_SEAT, 84, 164, 300, 26, 0);

        mk_label(hwnd, 0, L"IP 用来和在线机器对号入座；不填就只能按机号匹配。",
                 20, 200, 380, 20);
        mk_button(hwnd, IDC_STU_E_SAVE, L"保存", 204, 228, 90, 30);
        mk_button(hwnd, IDC_STU_E_CANCEL, L"取消", 304, 228, 90, 30);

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

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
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
    int w = 420, h = 300;
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;

    s_stuDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LMSStuEdit",
        idx < 0 ? L"新增学生" : L"编辑学生",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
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

static void build_all(HWND hwnd) {
    ensure_font();

    s_tab = CreateWindowExW(0, WC_TABCONTROLW, L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP,
        8, 8, 400, 200, hwnd, (HMENU)(INT_PTR)IDC_LMS_TAB,
        GetModuleHandleW(NULL), NULL);
    SendMessageW(s_tab, WM_SETFONT, (WPARAM)s_font, TRUE);

    const WCHAR* names[3] = { L"上课管理", L"学生管理", L"系统设置" };
    for (int i = 0; i < 3; i++) {
        TCITEMW ti;
        ZeroMemory(&ti, sizeof(ti));
        ti.mask = TCIF_TEXT;
        ti.pszText = (LPWSTR)names[i];
        TabCtrl_InsertItem(s_tab, i, &ti);
    }

    s_pageAtt = mk_page(hwnd, IDC_LMS_PAGE_ATT);
    s_pageStu = mk_page(hwnd, IDC_LMS_PAGE_STU);
    s_pageSys = mk_page(hwnd, IDC_LMS_PAGE_SYS);

    build_att(s_pageAtt);
    build_stu(s_pageStu);
    build_sys(s_pageSys);

    layout_pages(hwnd);
    layout_att();
    layout_stu();
    show_page(0);
}

static LRESULT CALLBACK TeachProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        s_hwnd = hwnd;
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
        return 0;

    case WM_NOTIFY: {
        LPNMHDR nh = (LPNMHDR)lp;
        if (nh->idFrom == IDC_LMS_TAB && nh->code == TCN_SELCHANGE) {
            show_page(TabCtrl_GetCurSel(s_tab));
            return 0;
        }
        if (nh->idFrom == IDC_LMS_STU_LIST && nh->code == NM_DBLCLK) {
            stu_edit_selected();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        mm->ptMinTrackSize.x = 900;
        mm->ptMinTrackSize.y = 620;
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
        s_tab = NULL;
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
    RegisterClassW(&wc);

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = PageProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;      /* 自己画，避免页签切换时闪 */
    wc.lpszClassName = L"LMSPage";
    RegisterClassW(&wc);

    int w = 1120, h = 700;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    if (y < 0) y = 0;

    HWND hw = CreateWindowExW(0, L"LMSTeacherWnd",
                              s_standalone ? L"机房管理（教师端）" : L"机房管理",
                              WS_OVERLAPPEDWINDOW,
                              x, y, w, h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!hw) {
        LOG_ERROR("lms-ui: teacher window create failed err=%lu", GetLastError());
        return false;
    }
    ShowWindow(hw, SW_SHOW);
    UpdateWindow(hw);
    return true;
}
