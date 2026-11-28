#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#include "lms_teacher.h"
#include "lms_net.h"
#include "lms_proto.h"
#include "lms_roster.h"
#include "lms_db.h"
#include "util.h"

typedef struct {
    SOCKET s;
    bool   used;
    bool   online;
    bool   identified;

    char   ip[46];
    char   ips[256];
    char   host[64];
    char   user[64];
    char   cls[32];
    char   name[32];
    char   sid[32];
    bool   in_roster;
    bool   checkin_sent;

    DWORD  last_rx;
    DWORD  conn_at;
    DWORD  last_ping;

    lms_buf_t in;
    lms_buf_t out;

    unsigned msg_id;
    int      msg_state;
    int      checkin;
    time_t   checkin_wall;

    int  cfg_state;
    int  guard_state;
    char cfg_info[96];
    char guard_info[96];

    long long offset_ms;
} lms_peer_t;

static struct {
    HWND notify;
    config_t* cfg;
    task_state_t* st;
    char cfgPath[MAX_PATH];

    SOCKET ls;
    int    port;
    lms_peer_t peers[LMS_MAX_PEERS];

    CRITICAL_SECTION cs;
    bool csInit;
    HANDLE th;
    volatile LONG stop;

    DWORD ver;
    char  lastEvent[256];

    bool     msg_active;
    unsigned msg_id;
    char     msg_title[LMS_MAX_TITLE];
    char     msg_body[LMS_MAX_BODY];
    bool     msg_need_ack;
    unsigned msg_seq;

    bool     cfg_all;
    DWORD    cfg_at;
    char     cfg_payload[LMS_MAX_UI_DATA];
    int      cfg_len;
    int      cfg_total, cfg_ok, cfg_fail;

    bool     guard_all;
    DWORD    guard_at;
    char     guard_payload[LMS_MAX_UI_DATA];
    int      guard_len;
    int      guard_total, guard_ok, guard_fail;

    /* 当前上课班级。机房机器是共用的：同一个 IP 在每个班名单里都有一行，
       身份必须按"现在哪个班在上课"来认，不能固化成某个班。 */
    char     cur_cls[32];

    bool     attend_active;
    bool     attend_finished;
    char     attend_cls[32];
    DWORD    attend_start;
    int      attend_deadline;
    char     attend_path[MAX_PATH];

    lms_roster_row_t roster[LMS_MAX_ROSTER];
    int      roster_n;
} t;

static const lms_roster_row_t* peer_match_locked(const lms_peer_t* p);
static void peers_rematch_locked(void);

static lms_peer_info_t s_snap[LMS_MAX_PEERS];

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

static void set_event(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = '\0';

    EnterCriticalSection(&t.cs);
    strncpy(t.lastEvent, buf, sizeof(t.lastEvent) - 1);
    t.lastEvent[sizeof(t.lastEvent) - 1] = '\0';
    t.ver++;
    LeaveCriticalSection(&t.cs);
    LOG_INFO("lms-teacher: %s", buf);
}

static int peer_count_online(void) {
    int n = 0;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        if (t.peers[i].used && t.peers[i].online) n++;
    }
    return n;
}

static lms_peer_t* peer_by_ip(const char* ip) {
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        if (t.peers[i].used && t.peers[i].online && strcmp(t.peers[i].ip, ip) == 0)
            return &t.peers[i];
    }
    return NULL;
}

static bool target_match(lms_peer_t* p, const char** ips, int n) {
    if (!ips || n <= 0) return false;
    for (int i = 0; i < n; i++) {
        if (ips[i] && strcmp(p->ip, ips[i]) == 0) return true;
    }
    return false;
}

static void peer_enqueue(lms_peer_t* p, const char* payload, int len) {
    if (!p) return;
    EnterCriticalSection(&t.cs);
    if (p->online && p->s != INVALID_SOCKET) {
        if (!lms_frame_push(&p->out, payload, len)) {
            LOG_WARN("lms-teacher: tx buffer full for %s, closing", p->ip);
            closesocket(p->s);
            p->s = INVALID_SOCKET;
            p->online = false;
        } else if (p->out.len > 256 * 1024) {
            lms_buf_clear(&p->out);
        }
    }
    LeaveCriticalSection(&t.cs);
}

static void peer_close(lms_peer_t* p, const char* why) {
    if (!p) return;
    EnterCriticalSection(&t.cs);
    if (p->s != INVALID_SOCKET) closesocket(p->s);
    p->s = INVALID_SOCKET;
    if (p->online)
        LOG_INFO("lms-teacher: %s offline (%s)", p->ip, why ? why : "");
    p->online = false;
    p->identified = false;
    lms_buf_clear(&p->in);
    lms_buf_clear(&p->out);
    t.ver++;
    LeaveCriticalSection(&t.cs);
}

/* ------------------------------------------------------------------ */
/* 名单 / 签到                                                         */
/* ------------------------------------------------------------------ */

static void attendance_dir(char* out, int cap) {
    char prog[MAX_PATH] = "";
    GetEnvironmentVariableA("ProgramData", prog, sizeof(prog));
    _snprintf(out, cap, "%s\\LANTimeSync\\attendance", prog);
    out[cap - 1] = '\0';
    CreateDirectoryA(out, NULL);
}

static void build_export_rows(const char* cls, lms_export_row_t** out, int* out_n) {
    *out = NULL;
    *out_n = 0;
    if (t.roster_n <= 0 || !cls || !cls[0]) return;

    int cap = t.roster_n;
    lms_export_row_t* rows = (lms_export_row_t*)calloc((size_t)cap, sizeof(*rows));
    if (!rows) return;

    int n = 0;
    for (int i = 0; i < t.roster_n; i++) {
        if (strcmp(t.roster[i].cls, cls) != 0) continue;

        lms_export_row_t* r = &rows[n++];
        strncpy(r->cls, t.roster[i].cls, sizeof(r->cls) - 1);
        strncpy(r->sid, t.roster[i].sid, sizeof(r->sid) - 1);
        strncpy(r->name, t.roster[i].name, sizeof(r->name) - 1);
        strncpy(r->ip, t.roster[i].ip, sizeof(r->ip) - 1);
        strncpy(r->seat, t.roster[i].seat, sizeof(r->seat) - 1);
        r->state = LMS_CK_NONE;
        bool foundPeer = false;

        for (int k = 0; k < LMS_MAX_PEERS; k++) {
            lms_peer_t* p = &t.peers[k];
            if (!p->used) continue;
            bool same = false;
            if (r->sid[0] && p->sid[0] && strcmp(r->sid, p->sid) == 0) same = true;
            else if (r->ip[0] && strcmp(r->ip, p->ip) == 0) same = true;
            if (!same) continue;

            if (p->checkin == LMS_CK_DONE) {
                r->state = LMS_CK_DONE;
                if (p->checkin_wall > 0) {
                    struct tm tmv;
                    localtime_s(&tmv, &p->checkin_wall);
                    _snprintf(r->checked_at, sizeof(r->checked_at), "%02d:%02d:%02d",
                              tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
                }
            } else if (p->checkin == LMS_CK_ABSENT) {
                r->state = LMS_CK_ABSENT;
            }
            foundPeer = true;
            break;
        }

        /* 名单上有、但整场都没连上来的人：签到结束后按缺勤记。
           不区分的话导出表里会一直是"未签到"，看不出到底来没来。 */
        if (!foundPeer && t.attend_finished && strcmp(t.attend_cls, cls) == 0)
            r->state = LMS_CK_ABSENT;
    }
    *out = rows;
    *out_n = n;
}

static void attendance_dump_locked(void) {
    if (!t.attend_path[0] || !t.attend_cls[0]) return;
    lms_export_row_t* rows = NULL;
    int n = 0;
    build_export_rows(t.attend_cls, &rows, &n);
    if (rows) {
        lms_roster_export(t.attend_path, rows, n, t.attend_cls, NULL, 0);
        free(rows);
    }
}

/* ------------------------------------------------------------------ */
/* 收包                                                                */
/* ------------------------------------------------------------------ */

static void send_checkin_start(lms_peer_t* p) {
    if (!p || !p->online) return;
    int remain = t.attend_deadline - (int)((GetTickCount() - t.attend_start) / 1000);
    if (remain < 30) remain = 30;

    lms_msg_t m;
    lms_msg_init(&m, LMS_T_CHECKIN_START);
    lms_msg_add(&m, "sid", p->sid);
    lms_msg_add(&m, "name", p->name);
    lms_msg_add(&m, "cls", p->cls);
    lms_msg_add_int(&m, "deadline", remain);
    peer_enqueue(p, m.b.p, m.b.len);
    lms_msg_free(&m);
    p->checkin_sent = true;
}

static void send_checkin_result(lms_peer_t* p, bool ok, const char* msg) {
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_CHECKIN_RESULT);
    lms_msg_add_int(&m, "ok", ok ? 1 : 0);
    lms_msg_add(&m, "msg", msg ? msg : "");
    peer_enqueue(p, m.b.p, m.b.len);
    lms_msg_free(&m);
}

static void handle_hello(lms_peer_t* p, const char* payload) {
    char token[64] = "";
    lms_msg_get(payload, "token", token, sizeof(token));

    if (t.cfg->link.token[0] && strcmp(token, t.cfg->link.token) != 0) {
        lms_msg_t m;
        lms_msg_init(&m, LMS_T_HELLO_ERR);
        lms_msg_add(&m, "reason", "密钥不匹配");
        if (lms_frame_push(&p->out, m.b.p, m.b.len))
            lms_send_buf(p->s, &p->out);
        lms_msg_free(&m);
        LOG_WARN("lms-teacher: reject %s (bad token)", p->ip);
        peer_close(p, "bad token");
        return;
    }

    lms_msg_get(payload, "host", p->host, sizeof(p->host));
    lms_msg_get(payload, "user", p->user, sizeof(p->user));
    lms_msg_get(payload, "ips", p->ips, sizeof(p->ips));
    p->offset_ms = lms_msg_get_int(payload, "offset", 0);
    p->identified = true;
    p->last_rx = GetTickCount();

    EnterCriticalSection(&t.cs);
    const lms_roster_row_t* row = peer_match_locked(p);
    if (row) {
        strncpy(p->cls, row->cls, sizeof(p->cls) - 1);
        strncpy(p->name, row->name, sizeof(p->name) - 1);
        strncpy(p->sid, row->sid, sizeof(p->sid) - 1);
        p->in_roster = true;
    } else {
        p->cls[0] = p->name[0] = p->sid[0] = '\0';
        p->in_roster = false;
    }
    LeaveCriticalSection(&t.cs);

    lms_msg_t ok;
    lms_msg_init(&ok, LMS_T_HELLO_OK);
    lms_msg_add(&ok, "tver", LMS_VER);
    lms_msg_add_int(&ok, "time", (long long)time(NULL));
    peer_enqueue(p, ok.b.p, ok.b.len);
    lms_msg_free(&ok);

    LOG_INFO("lms-teacher: %s online host=%s user=%s roster=%s",
             p->ip, p->host, p->user, p->in_roster ? p->name : "-");
    t.ver++;

    /* 断线期间没确认的消息补发 */
    if (t.msg_active) {
        lms_msg_t m;
        lms_msg_init(&m, LMS_T_MSG);
        lms_msg_add_int(&m, "id", t.msg_id);
        lms_msg_add_int(&m, "need_ack", t.msg_need_ack ? 1 : 0);
        lms_msg_add(&m, "title", t.msg_title);
        lms_msg_add(&m, "body", t.msg_body);
        peer_enqueue(p, m.b.p, m.b.len);
        lms_msg_free(&m);
        p->msg_id = t.msg_id;
        p->msg_state = LMS_MS_SENT;
    }
    /* 断线期间下发的配置/守护补发 */
    if (t.cfg_all && t.cfg_len > 0 && GetTickCount() - t.cfg_at < 600000) {
        peer_enqueue(p, t.cfg_payload, t.cfg_len);
        p->cfg_state = 1;
        strcpy(p->cfg_info, "等待确认");
    }
    if (t.guard_all && t.guard_len > 0 && GetTickCount() - t.guard_at < 600000) {
        peer_enqueue(p, t.guard_payload, t.guard_len);
        p->guard_state = 1;
        strcpy(p->guard_info, "等待确认");
    }
    /* 签到进行中重连：直接重新锁屏 */
    if (t.attend_active && p->in_roster && strcmp(p->cls, t.attend_cls) == 0 &&
        p->checkin == LMS_CK_NONE) {
        send_checkin_start(p);
    }
}

static void handle_msg_ack(lms_peer_t* p, const char* payload) {
    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    char state[32] = "";
    lms_msg_get(payload, "state", state, sizeof(state));
    if (id == 0 || id != p->msg_id) return;
    if (strcmp(state, "confirmed") == 0) {
        p->msg_state = LMS_MS_CONFIRMED;
        t.ver++;
    }
}

static void handle_cfg_ack(lms_peer_t* p, const char* payload, bool guard) {
    int ok = lms_msg_get_int(payload, "ok", 0);
    char err[96] = "";
    lms_msg_get(payload, "err", err, sizeof(err));

    if (guard) {
        p->guard_state = ok ? 2 : 3;
        _snprintf(p->guard_info, sizeof(p->guard_info), "%s", ok ? "已生效" : err);
        p->guard_info[sizeof(p->guard_info) - 1] = '\0';
        if (ok) t.guard_ok++; else t.guard_fail++;
    } else {
        p->cfg_state = ok ? 2 : 3;
        _snprintf(p->cfg_info, sizeof(p->cfg_info), "%s", ok ? "已生效" : err);
        p->cfg_info[sizeof(p->cfg_info) - 1] = '\0';
        if (ok) t.cfg_ok++; else t.cfg_fail++;
    }
    t.ver++;
}

static void handle_checkin_req(lms_peer_t* p, const char* payload) {
    (void)payload;
    if (!t.attend_active) {
        send_checkin_result(p, false, "签到未开始");
        return;
    }
    if (!p->in_roster || strcmp(p->cls, t.attend_cls) != 0) {
        send_checkin_result(p, false, "本机不在当前班级名单");
        return;
    }
    if (p->checkin == LMS_CK_DONE) {
        send_checkin_result(p, true, "已签到");
        return;
    }

    p->checkin = LMS_CK_DONE;
    p->checkin_wall = time(NULL);
    t.ver++;
    attendance_dump_locked();
    send_checkin_result(p, true, "签到成功");

    LOG_INFO("lms-teacher: checkin %s %s (%s)", p->cls, p->name, p->ip);
    set_event("签到：%s %s", p->name, p->ip);
}

static void dispatch(lms_peer_t* p, const char* payload) {
    const char* type = lms_msg_type(payload);

    if (strcmp(type, LMS_T_HELLO) == 0) { handle_hello(p, payload); return; }
    if (!p->identified) return;

    p->last_rx = GetTickCount();

    if (strcmp(type, LMS_T_PONG) == 0) {
        p->offset_ms = lms_msg_get_int(payload, "offset", (int)p->offset_ms);
        return;
    }
    if (strcmp(type, LMS_T_MSG_ACK) == 0) { handle_msg_ack(p, payload); return; }
    if (strcmp(type, LMS_T_CFG_ACK) == 0) { handle_cfg_ack(p, payload, false); return; }
    if (strcmp(type, LMS_T_GUARD_ACK) == 0) { handle_cfg_ack(p, payload, true); return; }
    if (strcmp(type, LMS_T_CHECKIN_REQ) == 0) { handle_checkin_req(p, payload); return; }
    if (strcmp(type, LMS_T_EVT) == 0) {
        char kind[32] = "", text[256] = "";
        lms_msg_get(payload, "kind", kind, sizeof(kind));
        lms_msg_get(payload, "text", text, sizeof(text));
        LOG_INFO("lms-teacher: evt from %s [%s] %s", p->ip, kind, text);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* 连接                                                                */
/* ------------------------------------------------------------------ */

static lms_peer_t* peer_alloc(const char* ip, SOCKET s) {
    lms_peer_t* p = NULL;

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        if (t.peers[i].used && strcmp(t.peers[i].ip, ip) == 0) {
            peer_close(&t.peers[i], "reconnect");
            p = &t.peers[i];
            break;
        }
    }
    if (!p) {
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            if (!t.peers[i].used) { p = &t.peers[i]; break; }
        }
    }
    if (!p) {
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            if (!t.peers[i].online) { p = &t.peers[i]; break; }
        }
    }
    if (!p) return NULL;

    /* 复用槽位时保留这台机器的签到与下发状态：
       断线重连不该把"已签到"变回"未签到"，也不该让老师看不到刚才的确认结果。
       只有同一个 IP 才算同一台机器；换了一台机器就必须清零。 */
    bool sameIp = p->used && strcmp(p->ip, ip) == 0;
    SOCKET old = p->s;
    lms_buf_t in = p->in;
    lms_buf_t out = p->out;
    int oldCheckin = p->checkin;
    time_t oldWall = p->checkin_wall;
    int oldMsgState = p->msg_state;
    unsigned oldMsgId = p->msg_id;
    int oldCfg = p->cfg_state, oldGuard = p->guard_state;
    char oldCfgInfo[96], oldGuardInfo[96];
    strncpy(oldCfgInfo, p->cfg_info, sizeof(oldCfgInfo) - 1);
    strncpy(oldGuardInfo, p->guard_info, sizeof(oldGuardInfo) - 1);
    oldCfgInfo[sizeof(oldCfgInfo) - 1] = '\0';
    oldGuardInfo[sizeof(oldGuardInfo) - 1] = '\0';

    memset(p, 0, sizeof(*p));
    p->in = in;
    p->out = out;
    p->s = INVALID_SOCKET;
    if (old != INVALID_SOCKET) closesocket(old);
    if (!p->in.p) lms_buf_init(&p->in); else lms_buf_clear(&p->in);
    if (!p->out.p) lms_buf_init(&p->out); else lms_buf_clear(&p->out);

    p->used = true;
    p->online = true;
    p->s = s;
    strncpy(p->ip, ip, sizeof(p->ip) - 1);
    p->ip[sizeof(p->ip) - 1] = '\0';
    p->last_rx = GetTickCount();
    p->last_ping = GetTickCount();
    p->conn_at = GetTickCount();
    p->msg_state = sameIp ? oldMsgState : LMS_MS_NONE;
    p->msg_id = sameIp ? oldMsgId : 0;
    p->checkin = sameIp ? oldCheckin : LMS_CK_NONE;
    p->checkin_wall = sameIp ? oldWall : 0;
    p->cfg_state = sameIp ? oldCfg : 0;
    p->guard_state = sameIp ? oldGuard : 0;
    strncpy(p->cfg_info, sameIp ? oldCfgInfo : "", sizeof(p->cfg_info) - 1);
    strncpy(p->guard_info, sameIp ? oldGuardInfo : "", sizeof(p->guard_info) - 1);
    p->offset_ms = 0;
    t.ver++;
    return p;
}

static void accept_new(void) {
    for (;;) {
        SOCKADDR_IN addr;
        int alen = (int)sizeof(addr);
        SOCKET c = accept(t.ls, (SOCKADDR*)&addr, &alen);
        if (c == INVALID_SOCKET) break;

        lms_set_nonblock(c);
        char ip[46];
        _snprintf(ip, sizeof(ip), "%s", inet_ntoa(addr.sin_addr));
        ip[sizeof(ip) - 1] = '\0';

        EnterCriticalSection(&t.cs);
        lms_peer_t* p = peer_alloc(ip, c);
        LeaveCriticalSection(&t.cs);

        if (!p) {
            LOG_WARN("lms-teacher: peer table full, reject %s", ip);
            closesocket(c);
        }
    }
}

static void pump_peer(lms_peer_t* p) {
    int r = lms_recv_buf(p->s, &p->in);
    if (r < 0) { peer_close(p, "closed"); return; }
    if (r == 0) return;

    p->last_rx = GetTickCount();
    char payload[LMS_MAX_FRAME + 1];
    for (;;) {
        int fr = lms_frame_pop(&p->in, payload, sizeof(payload));
        if (fr == 0) break;
        if (fr < 0) { peer_close(p, "bad frame"); return; }
        dispatch(p, payload);
    }
}

/* ------------------------------------------------------------------ */
/* 线程                                                                */
/* ------------------------------------------------------------------ */

static void ensure_firewall(int port) {
    if (!util_is_elevated()) {
        LOG_INFO("lms-teacher: not elevated, skip firewall rule (Windows may prompt)");
        return;
    }
    WCHAR netsh[MAX_PATH] = L"";
    util_build_sys_bin_path(L"netsh.exe", netsh, MAX_PATH);
    WCHAR args[512];
    _snwprintf(args, 512,
        L"\"%s\" advfirewall firewall add rule name=\"LANClassroom\" "
        L"dir=in action=allow protocol=TCP localport=%d profile=any enable=yes",
        netsh, port);
    args[511] = L'\0';

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, args, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi)) {
        LOG_WARN("lms-teacher: firewall add failed err=%lu", GetLastError());
        return;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, 5000);
    if (w == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    LOG_INFO("lms-teacher: firewall rule ensured for tcp/%d", port);
}

static DWORD WINAPI teacher_thread(LPVOID param) {
    (void)param;
    LOG_INFO("lms-teacher: thread started");

    t.ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (t.ls == INVALID_SOCKET) {
        LOG_ERROR("lms-teacher: socket failed err=%d", WSAGetLastError());
        set_event("监听失败：socket 创建失败");
        return 0;
    }

    int reuse = 1;
    setsockopt(t.ls, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));

    SOCKADDR_IN addr;
    ZeroMemory(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((u_short)t.port);

    if (bind(t.ls, (SOCKADDR*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        LOG_ERROR("lms-teacher: bind %d failed err=%d", t.port, WSAGetLastError());
        set_event("端口 %d 被占用，无法监听", t.port);
        closesocket(t.ls);
        t.ls = INVALID_SOCKET;
        return 0;
    }
    if (listen(t.ls, 32) == SOCKET_ERROR) {
        LOG_ERROR("lms-teacher: listen failed err=%d", WSAGetLastError());
        closesocket(t.ls);
        t.ls = INVALID_SOCKET;
        return 0;
    }
    lms_set_nonblock(t.ls);
    ensure_firewall(t.port);

    LOG_INFO("lms-teacher: listening on 0.0.0.0:%d", t.port);
    set_event("已监听 %d 端口，等待学生上线", t.port);

    while (InterlockedCompareExchange(&t.stop, 0, 0) == 0) {
        EnterCriticalSection(&t.cs);
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(t.ls, &rf);
        SOCKET maxfd = t.ls;
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            if (t.peers[i].used && t.peers[i].online && t.peers[i].s != INVALID_SOCKET) {
                FD_SET(t.peers[i].s, &rf);
                if (t.peers[i].s > maxfd) maxfd = t.peers[i].s;
            }
        }
        LeaveCriticalSection(&t.cs);

        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 200 * 1000;
        int sr = select(0, &rf, NULL, NULL, &tv);

        if (sr > 0) {
            if (FD_ISSET(t.ls, &rf)) accept_new();

            /* 收包放在锁外：dispatch 内部会按需加锁，避免长时间占锁 */
            for (int i = 0; i < LMS_MAX_PEERS; i++) {
                lms_peer_t* p = &t.peers[i];
                if (p->used && p->online && p->s != INVALID_SOCKET && FD_ISSET(p->s, &rf)) {
                    pump_peer(p);
                }
            }
        }

        DWORD now = GetTickCount();
        EnterCriticalSection(&t.cs);
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            lms_peer_t* p = &t.peers[i];
            if (!p->used) continue;

            if (p->online) {
                if (now - p->last_rx > LMS_OFFLINE_MS) {
                    peer_close(p, "timeout");
                    continue;
                }
                if (p->identified && now - p->last_ping > (DWORD)(t.cfg->link.hb_sec * 1000)) {
                    lms_msg_t m;
                    lms_msg_init(&m, LMS_T_PING);
                    peer_enqueue(p, m.b.p, m.b.len);
                    lms_msg_free(&m);
                    p->last_ping = now;
                }
                if (p->out.len > 0 && p->s != INVALID_SOCKET) {
                    if (lms_send_buf(p->s, &p->out) < 0)
                        peer_close(p, "send failed");
                }
            }
        }

        /* 签到超时自动结束，避免教师端崩了学生被永久锁住 */
        if (t.attend_active &&
            (int)((now - t.attend_start) / 1000) > t.attend_deadline) {
            t.attend_active = false;
            t.attend_finished = true;
            for (int i = 0; i < LMS_MAX_PEERS; i++) {
                lms_peer_t* p = &t.peers[i];
                if (!p->used || !p->checkin_sent) continue;
                if (p->checkin == LMS_CK_NONE) p->checkin = LMS_CK_ABSENT;
                if (p->online) {
                    lms_msg_t m;
                    lms_msg_init(&m, LMS_T_CHECKIN_STOP);
                    lms_msg_add(&m, "reason", "签到超时");
                    peer_enqueue(p, m.b.p, m.b.len);
                    lms_msg_free(&m);
                }
                p->checkin_sent = false;
            }
            attendance_dump_locked();
            strncpy(t.lastEvent, "签到超时，已自动结束", sizeof(t.lastEvent) - 1);
            t.ver++;
        }
        LeaveCriticalSection(&t.cs);
    }

    EnterCriticalSection(&t.cs);
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        if (t.peers[i].used) peer_close(&t.peers[i], "server stop");
    }
    if (t.ls != INVALID_SOCKET) closesocket(t.ls);
    t.ls = INVALID_SOCKET;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("lms-teacher: thread stopped");
    return 0;
}

/* ------------------------------------------------------------------ */
/* 对外                                                                */
/* ------------------------------------------------------------------ */

/* 启动时从库读名单。老版本把名单存 roster.csv：库是空的就先迁一次，
   迁完把 CSV 改名 .migrated，避免两份数据各说各话。 */
static void roster_persist_load(void) {
    char err[256] = "";
    if (!lms_db_open(err, sizeof(err))) {
        LOG_WARN("lms-teacher: roster db unavailable: %s", err);
        return;
    }
    if (lms_db_roster_count() <= 0)
        lms_db_migrate_csv(err, sizeof(err));

    static lms_roster_row_t tmp[LMS_MAX_ROSTER];
    int n = lms_db_roster_load(tmp, LMS_MAX_ROSTER, err, sizeof(err));
    if (n <= 0) {
        if (n < 0) LOG_WARN("lms-teacher: load roster from db failed: %s", err);
        return;
    }
    memcpy(t.roster, tmp, (size_t)n * sizeof(*tmp));
    t.roster_n = n;
    t.ver++;
    LOG_INFO("lms-teacher: roster loaded %d rows from db", n);
}

bool lms_teacher_start(HWND notify, config_t* cfg, task_state_t* state,
                       const char* cfgPath) {
    if (t.th) return true;
    if (!t.csInit) {
        InitializeCriticalSection(&t.cs);
        t.csInit = true;
    }
    t.notify = notify;
    t.cfg = cfg;
    t.st = state;
    t.port = cfg->link.port > 0 ? cfg->link.port : LMS_DEFAULT_PORT;
    t.ls = INVALID_SOCKET;
    t.ver = 0;
    t.msg_seq = 0;
    t.attend_active = false;
    t.roster_n = 0;
    t.cfg_len = t.guard_len = 0;
    t.cfg_all = t.guard_all = false;
    t.cfgPath[0] = '\0';
    if (cfgPath) {
        strncpy(t.cfgPath, cfgPath, sizeof(t.cfgPath) - 1);
        t.cfgPath[sizeof(t.cfgPath) - 1] = '\0';
    }
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        memset(&t.peers[i], 0, sizeof(t.peers[i]));
        t.peers[i].s = INVALID_SOCKET;
        lms_buf_init(&t.peers[i].in);
        lms_buf_init(&t.peers[i].out);
    }

    roster_persist_load();

    InterlockedExchange(&t.stop, 0);
    t.th = CreateThread(NULL, 0, teacher_thread, NULL, 0, NULL);
    if (!t.th) {
        LOG_ERROR("lms-teacher: CreateThread failed err=%lu", GetLastError());
        return false;
    }
    return true;
}

void lms_teacher_stop(void) {
    if (!t.th) return;
    InterlockedExchange(&t.stop, 1);
    DWORD w = WaitForSingleObject(t.th, 5000);
    CloseHandle(t.th);
    t.th = NULL;

    /* 线程没在期限内退出时不能释放缓冲：它可能还在 select/recv 里。
       进程随后就退出，这点内存交给系统回收，不该为了"干净"制造悬空指针。 */
    if (w == WAIT_OBJECT_0) {
        EnterCriticalSection(&t.cs);
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            lms_buf_free(&t.peers[i].in);
            lms_buf_free(&t.peers[i].out);
        }
        LeaveCriticalSection(&t.cs);
    }
}

bool lms_teacher_running(void) { return t.th != NULL; }

DWORD lms_teacher_version(void) { return t.ver; }

int lms_teacher_online_count(void) {
    EnterCriticalSection(&t.cs);
    int n = peer_count_online();
    LeaveCriticalSection(&t.cs);
    return n;
}

int lms_teacher_snapshot(lms_peer_info_t* out, int cap) {
    if (!out || cap <= 0) return 0;
    int n = 0;
    EnterCriticalSection(&t.cs);
    for (int i = 0; i < LMS_MAX_PEERS && n < cap; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used) continue;
        lms_peer_info_t* o = &out[n++];
        memset(o, 0, sizeof(*o));
        strncpy(o->ip, p->ip, sizeof(o->ip) - 1);
        strncpy(o->host, p->host, sizeof(o->host) - 1);
        strncpy(o->user, p->user, sizeof(o->user) - 1);
        strncpy(o->cls, p->cls, sizeof(o->cls) - 1);
        strncpy(o->name, p->name, sizeof(o->name) - 1);
        strncpy(o->sid, p->sid, sizeof(o->sid) - 1);
        o->online = p->online;
        o->in_roster = p->in_roster;
        o->checkin_sent = p->checkin_sent;
        o->msg_state = p->msg_state;
        o->checkin = p->checkin;
        o->cfg_state = p->cfg_state;
        o->guard_state = p->guard_state;
        o->offset_ms = p->offset_ms;
        o->last_rx = p->last_rx;
        strncpy(o->cfg_info, p->cfg_info, sizeof(o->cfg_info) - 1);
        strncpy(o->guard_info, p->guard_info, sizeof(o->guard_info) - 1);
    }
    LeaveCriticalSection(&t.cs);
    return n;
}

int lms_teacher_send_msg(const char** ips, int n, bool all,
                         const char* title, const char* body, bool need_ack) {
    if (!t.th) return 0;
    int cnt = 0;

    EnterCriticalSection(&t.cs);
    unsigned id = ++t.msg_seq;

    if (all && t.msg_active) {
        /* 新的全班消息把旧卡片撤掉，避免学生屏上叠一堆待确认 */
        lms_msg_t old;
        lms_msg_init(&old, LMS_T_MSG_CLEAR);
        lms_msg_add_int(&old, "id", t.msg_id);
        for (int i = 0; i < LMS_MAX_PEERS; i++)
            if (t.peers[i].used && t.peers[i].online)
                peer_enqueue(&t.peers[i], old.b.p, old.b.len);
        lms_msg_free(&old);
    }

    lms_msg_t m;
    lms_msg_init(&m, LMS_T_MSG);
    lms_msg_add_int(&m, "id", id);
    lms_msg_add_int(&m, "need_ack", need_ack ? 1 : 0);
    lms_msg_add(&m, "title", title ? title : "");
    lms_msg_add(&m, "body", body ? body : "");

    if (all) {
        t.msg_active = true;
        t.msg_id = id;
        t.msg_need_ack = need_ack;
        strncpy(t.msg_title, title ? title : "", sizeof(t.msg_title) - 1);
        t.msg_title[sizeof(t.msg_title) - 1] = '\0';
        strncpy(t.msg_body, body ? body : "", sizeof(t.msg_body) - 1);
        t.msg_body[sizeof(t.msg_body) - 1] = '\0';
    }

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (!all && !target_match(p, ips, n)) continue;
        p->msg_id = id;
        p->msg_state = LMS_MS_SENT;
        peer_enqueue(p, m.b.p, m.b.len);
        cnt++;
    }
    lms_msg_free(&m);
    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("lms-teacher: message %u sent to %d student(s), all=%d, ack=%d",
             id, cnt, all ? 1 : 0, need_ack ? 1 : 0);
    return cnt;
}

static int send_payload_common(const char* type, const char* payload,
                               const char** ips, int n, bool all, bool guard) {
    if (!t.th || !payload) return 0;
    int cnt = 0;

    EnterCriticalSection(&t.cs);
    lms_msg_t m;
    lms_msg_init(&m, type);
    lms_msg_add_int(&m, "ver", LMS_PROTO_VER);
    const char* rest = strchr(payload, '\n');
    if (rest) lms_buf_append(&m.b, rest + 1, (int)strlen(rest + 1));

    if (guard) {
        t.guard_total = t.guard_ok = t.guard_fail = 0;
        t.guard_all = all;
        t.guard_at = GetTickCount();
    } else {
        t.cfg_total = t.cfg_ok = t.cfg_fail = 0;
        t.cfg_all = all;
        t.cfg_at = GetTickCount();
    }

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (!all && !target_match(p, ips, n)) continue;
        peer_enqueue(p, m.b.p, m.b.len);
        if (guard) {
            p->guard_state = 1;
            strcpy(p->guard_info, "等待确认");
            t.guard_total++;
        } else {
            p->cfg_state = 1;
            strcpy(p->cfg_info, "等待确认");
            t.cfg_total++;
        }
        cnt++;
    }

    if (all && m.b.len > 0) {
        char* dst = guard ? t.guard_payload : t.cfg_payload;
        int* dstLen = guard ? &t.guard_len : &t.cfg_len;
        int copy = m.b.len < LMS_MAX_UI_DATA - 1 ? m.b.len : LMS_MAX_UI_DATA - 1;
        memcpy(dst, m.b.p, (size_t)copy);
        dst[copy] = '\0';
        *dstLen = copy;
    }

    lms_msg_free(&m);
    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("lms-teacher: %s sent to %d student(s), all=%d", type, cnt, all ? 1 : 0);
    return cnt;
}

int lms_teacher_send_cfg(const char** ips, int n, bool all, const char* payload) {
    return send_payload_common(LMS_T_CFG_SET, payload, ips, n, all, false);
}

int lms_teacher_send_guard(const char** ips, int n, bool all, const char* payload) {
    return send_payload_common(LMS_T_GUARD_SET, payload, ips, n, all, true);
}

void lms_teacher_result(int* cfg_total, int* cfg_ok, int* cfg_fail,
                        int* guard_total, int* guard_ok, int* guard_fail) {
    EnterCriticalSection(&t.cs);
    if (cfg_total) *cfg_total = t.cfg_total;
    if (cfg_ok) *cfg_ok = t.cfg_ok;
    if (cfg_fail) *cfg_fail = t.cfg_fail;
    if (guard_total) *guard_total = t.guard_total;
    if (guard_ok) *guard_ok = t.guard_ok;
    if (guard_fail) *guard_fail = t.guard_fail;
    LeaveCriticalSection(&t.cs);
}

/* ---- 名单 ---- */

void lms_teacher_roster_default(char* out, int cap) {
    lms_roster_default_path(out, cap);
}

/* 名单落地：内存表 + ProgramData 下的 roster.db 各一份，
   下次启动先读库。导入来源（文件/剪贴板）只影响日志。 */
/* 名单变了要重新对号入座。
   在线学生的 p->cls/p->name 是 HELLO 那一刻按当时名单匹配出来的；换个班级
   名单再开始签到，这些字段还停在旧班，新班级谁都匹配不上——学生端自然
   既不弹卡片，列表里也还显示上一个班的姓名。 */
/* 按当前上课班级认人：指定了班级就只在这个班的名单里找，
   找不到就当作"不在本班"——绝不回落到别的班，否则切班后又串回去。 */
static const lms_roster_row_t* peer_match_locked(const lms_peer_t* p) {
    if (!p) return NULL;
    if (t.cur_cls[0])
        return lms_roster_match_in(t.roster, t.roster_n, t.cur_cls, p->ips, p->host);
    return lms_roster_match(t.roster, t.roster_n, p->ips, p->host);
}

static void peer_rematch_locked(lms_peer_t* p) {
    if (!p || !p->used) return;

    const lms_roster_row_t* row = peer_match_locked(p);
    if (!row) {
        p->in_roster = false;
        p->cls[0] = p->name[0] = p->sid[0] = '\0';
        return;
    }

    bool changed = !p->in_roster ||
                   strcmp(p->cls, row->cls) != 0 ||
                   strcmp(p->name, row->name) != 0 ||
                   strcmp(p->sid, row->sid) != 0;

    strncpy(p->cls, row->cls, sizeof(p->cls) - 1);
    strncpy(p->name, row->name, sizeof(p->name) - 1);
    strncpy(p->sid, row->sid, sizeof(p->sid) - 1);
    p->cls[sizeof(p->cls) - 1] = '\0';
    p->name[sizeof(p->name) - 1] = '\0';
    p->sid[sizeof(p->sid) - 1] = '\0';
    p->in_roster = true;

    /* 换了身份就当没签过：旧班的状态不能带到新班 */
    if (changed) p->checkin = LMS_CK_NONE;
}

static void peers_rematch_locked(void) {
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        if (t.peers[i].used) peer_rematch_locked(&t.peers[i]);
    }
}

void lms_teacher_cur_class(char* out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = '\0';
    EnterCriticalSection(&t.cs);
    if (t.cur_cls[0]) {
        strncpy(out, t.cur_cls, (size_t)cap - 1);
        out[cap - 1] = '\0';
    }
    LeaveCriticalSection(&t.cs);
}

/* 切换上课班级 = 重新建立「机位 → 学生」的对应关系。
   机房里同一台机器会被好几个班轮流用，名单里同一个 IP 每个班各有一行；
   这里把 cur_cls 设成新班，所有在线连接按新班名单重新认人，
   列表、签到、推送随后都跟着这个班走。传入空串表示不限定班级。 */
bool lms_teacher_set_class(const char* cls, bool* stopped) {
    char want[32] = "";
    if (cls && cls[0]) {
        strncpy(want, cls, sizeof(want) - 1);
        want[sizeof(want) - 1] = '\0';
    }
    if (stopped) *stopped = false;

    EnterCriticalSection(&t.cs);
    bool same = strcmp(t.cur_cls, want) == 0;
    bool need_stop = t.attend_active && t.attend_cls[0] &&
                     strcmp(t.attend_cls, want) != 0;
    LeaveCriticalSection(&t.cs);

    if (same) return true;

    /* 签到跨班进行中就先收尾：不然旧班的锁屏还挂着，新班又把同一批机器
       重新认领，学生会卡在一张过期的签到卡片上。 */
    if (need_stop) {
        lms_teacher_attend_stop();
        if (stopped) *stopped = true;
    }

    EnterCriticalSection(&t.cs);
    strncpy(t.cur_cls, want, sizeof(t.cur_cls) - 1);
    t.cur_cls[sizeof(t.cur_cls) - 1] = '\0';
    peers_rematch_locked();
    t.ver++;
    LeaveCriticalSection(&t.cs);

    if (want[0]) {
        set_event("切换到班级：%s", want);
        LOG_INFO("lms-teacher: active class -> %s", want);
    } else {
        set_event("已取消班级筛选，显示全部");
        LOG_INFO("lms-teacher: active class cleared");
    }
    return true;
}

static bool roster_commit(lms_roster_row_t* rows, int n, const char* srcName,
                          char* err, int errcap) {
    /* 先落库再改内存：存不进去就保持原名单，别让老师以为已经生效 */
    char e[256] = "";
    if (!lms_db_roster_replace(rows, n, e, sizeof(e))) {
        if (err) _snprintf(err, errcap, "名单已解析，但写入名单库失败：%s", e);
        free(rows);
        return false;
    }

    EnterCriticalSection(&t.cs);
    memcpy(t.roster, rows, (size_t)n * sizeof(*rows));
    t.roster_n = n;
    peers_rematch_locked();

    /* 正在签到期间换名单：新进本班的人补发签到，被换出去的人解锁，
       不能让人既看不到签到、又卡在上一班的卡片上。 */
    if (t.attend_active) {
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            lms_peer_t* p = &t.peers[i];
            if (!p->used || !p->online) continue;
            bool mine = p->in_roster && strcmp(p->cls, t.attend_cls) == 0;
            if (mine && !p->checkin_sent) {
                p->checkin = LMS_CK_NONE;
                send_checkin_start(p);
            } else if (!mine && p->checkin_sent) {
                lms_msg_t m;
                lms_msg_init(&m, LMS_T_CHECKIN_STOP);
                lms_msg_add(&m, "reason", "名单已更新");
                peer_enqueue(p, m.b.p, m.b.len);
                lms_msg_free(&m);
                p->checkin_sent = false;
            }
        }
    }

    t.ver++;
    LeaveCriticalSection(&t.cs);
    free(rows);

    if (n > 0) set_event("名单已导入：%d 人", n);
    else       set_event("名单已清空");
    LOG_INFO("lms-teacher: roster loaded %d rows from %s", n, srcName ? srcName : "");
    return true;
}

bool lms_teacher_roster_load(const char* path, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!path || !path[0]) {
        if (err) _snprintf(err, errcap, "没有选择文件");
        return false;
    }

    lms_roster_row_t* tmp = (lms_roster_row_t*)calloc(LMS_MAX_ROSTER, sizeof(*tmp));
    if (!tmp) {
        if (err) _snprintf(err, errcap, "内存不足");
        return false;
    }
    char e[256] = "";
    int n = lms_roster_load_any(path, tmp, LMS_MAX_ROSTER, e, sizeof(e));
    if (n <= 0) {
        if (err) _snprintf(err, errcap, "%s", e[0] ? e : "名单为空");
        free(tmp);
        return false;
    }
    return roster_commit(tmp, n, path, err, errcap);
}

/* ---- 学生管理：增 / 改 / 删 ---- */

/* 都走"改副本再整表提交"：最多 1024 行，重写一遍比维护增量 SQL 简单，
   也不会出现内存表和库不同步。 */
static lms_roster_row_t* roster_copy(int* outN) {
    lms_roster_row_t* tmp = (lms_roster_row_t*)calloc(LMS_MAX_ROSTER, sizeof(*tmp));
    if (!tmp) return NULL;
    int n = lms_teacher_roster_snapshot(tmp, LMS_MAX_ROSTER);
    if (n < 0) n = 0;
    if (outN) *outN = n;
    return tmp;
}

bool lms_teacher_roster_add(const lms_roster_row_t* row, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!row) return false;

    int n = 0;
    lms_roster_row_t* tmp = roster_copy(&n);
    if (!tmp) {
        if (err) _snprintf(err, errcap, "内存不足");
        return false;
    }
    if (n >= LMS_MAX_ROSTER) {
        free(tmp);
        if (err) _snprintf(err, errcap, "名单已满（%d 人）", LMS_MAX_ROSTER);
        return false;
    }
    tmp[n] = *row;
    return roster_commit(tmp, n + 1, "(add)", err, errcap);
}

bool lms_teacher_roster_update(int index, const lms_roster_row_t* row,
                               char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!row) return false;

    int n = 0;
    lms_roster_row_t* tmp = roster_copy(&n);
    if (!tmp) {
        if (err) _snprintf(err, errcap, "内存不足");
        return false;
    }
    if (index < 0 || index >= n) {
        free(tmp);
        if (err) _snprintf(err, errcap, "该学生已不在名单里，请刷新后重试");
        return false;
    }
    tmp[index] = *row;
    return roster_commit(tmp, n, "(edit)", err, errcap);
}

bool lms_teacher_roster_remove(int index, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';

    int n = 0;
    lms_roster_row_t* tmp = roster_copy(&n);
    if (!tmp) {
        if (err) _snprintf(err, errcap, "内存不足");
        return false;
    }
    if (index < 0 || index >= n) {
        free(tmp);
        if (err) _snprintf(err, errcap, "该学生已不在名单里，请刷新后重试");
        return false;
    }
    if (index + 1 < n)
        memmove(&tmp[index], &tmp[index + 1], (size_t)(n - index - 1) * sizeof(*tmp));
    return roster_commit(tmp, n - 1, "(delete)", err, errcap);
}

/* 从剪贴板导入。Excel 复制出来的就是 TSV，走同一个解析器，
   导完同样落一份 roster.csv，下次启动照旧自动加载。 */
bool lms_teacher_roster_paste(char* err, int errcap) {
    if (err && errcap) err[0] = '\0';

    lms_roster_row_t* tmp = (lms_roster_row_t*)calloc(LMS_MAX_ROSTER, sizeof(*tmp));
    if (!tmp) {
        if (err) _snprintf(err, errcap, "内存不足");
        return false;
    }
    char e[256] = "";
    int n = lms_roster_load_clipboard(tmp, LMS_MAX_ROSTER, e, sizeof(e));
    if (n <= 0) {
        if (err) _snprintf(err, errcap, "%s", e[0] ? e : "剪贴板里没有可用的名单行");
        free(tmp);
        return false;
    }
    return roster_commit(tmp, n, "(clipboard)", err, errcap);
}

int lms_teacher_roster_class_count(const char* cls) {
    EnterCriticalSection(&t.cs);
    int n = (cls && cls[0]) ? lms_roster_count_class(t.roster, t.roster_n, cls)
                            : t.roster_n;
    LeaveCriticalSection(&t.cs);
    return n;
}

int lms_teacher_online_class_count(const char* cls) {
    int n = 0;
    EnterCriticalSection(&t.cs);
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (cls && cls[0] && strcmp(p->cls, cls) != 0) continue;
        n++;
    }
    LeaveCriticalSection(&t.cs);
    return n;
}

int lms_teacher_roster_count(void) {
    EnterCriticalSection(&t.cs);
    int n = t.roster_n;
    LeaveCriticalSection(&t.cs);
    return n;
}

int lms_teacher_roster_snapshot(lms_roster_row_t* out, int cap) {
    if (!out || cap <= 0) return 0;
    EnterCriticalSection(&t.cs);
    int n = t.roster_n < cap ? t.roster_n : cap;
    memcpy(out, t.roster, (size_t)n * sizeof(*out));
    LeaveCriticalSection(&t.cs);
    return n;
}

void lms_teacher_attend_class(char* out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = '\0';
    EnterCriticalSection(&t.cs);
    strncpy(out, t.attend_cls, cap - 1);
    out[cap - 1] = '\0';
    LeaveCriticalSection(&t.cs);
}

int lms_teacher_classes(char out[][32], int cap) {
    EnterCriticalSection(&t.cs);
    int n = lms_roster_classes(t.roster, t.roster_n, out, cap);
    LeaveCriticalSection(&t.cs);
    return n;
}

/* ---- 签到 ---- */

bool lms_teacher_attend_start(const char* cls, int deadline_sec, int* total,
                              char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!cls || !cls[0]) {
        if (err) _snprintf(err, errcap, "请先选择班级");
        return false;
    }

    EnterCriticalSection(&t.cs);
    if (t.roster_n <= 0) {
        LeaveCriticalSection(&t.cs);
        if (err) _snprintf(err, errcap, "还没有导入名单");
        return false;
    }
    int cnt = lms_roster_count_class(t.roster, t.roster_n, cls);
    if (cnt <= 0) {
        LeaveCriticalSection(&t.cs);
        if (err) _snprintf(err, errcap, "该班级没有名单");
        return false;
    }
    if (t.attend_active) {
        LeaveCriticalSection(&t.cs);
        if (err) _snprintf(err, errcap, "已有签到正在进行");
        return false;
    }

    t.attend_active = true;
    t.attend_finished = false;
    strncpy(t.attend_cls, cls, sizeof(t.attend_cls) - 1);
    t.attend_cls[sizeof(t.attend_cls) - 1] = '\0';
    t.attend_start = GetTickCount();
    t.attend_deadline = deadline_sec > 0 ? deadline_sec : 1200;

    /* 开始签到即认定这个班在上课：先按本班名单重新认人。机房机器是共用的，
       同一个 IP 在每个班名单里各有一行，不切 cur_cls 就还会认在别的班上。 */
    if (strcmp(t.cur_cls, cls) != 0) {
        strncpy(t.cur_cls, cls, sizeof(t.cur_cls) - 1);
        t.cur_cls[sizeof(t.cur_cls) - 1] = '\0';
        peers_rematch_locked();
    }

    char adir[MAX_PATH] = "";
    attendance_dir(adir, sizeof(adir));
    SYSTEMTIME st;
    GetLocalTime(&st);
    /* 文件名只用时间戳：班级名是 UTF-8，拼进路径后 fopen 会按 ANSI 打开，
       中文班级必然失败。导出时由用户在保存对话框里自己命名。 */
    _snprintf(t.attend_path, sizeof(t.attend_path),
              "%s\\%04d%02d%02d-%02d%02d%02d.csv",
              adir, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    t.attend_path[sizeof(t.attend_path) - 1] = '\0';

    int locked = 0, closed = 0;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (p->in_roster && strcmp(p->cls, cls) == 0) {
            p->checkin = LMS_CK_NONE;
            send_checkin_start(p);
            locked++;
        } else if (!p->in_roster) {
            /* 只提醒"本机没有名单绑定"的机器；别的班级正在上课，
               不该被这次签到打扰。 */
            lms_msg_t m;
            lms_msg_init(&m, LMS_T_MSG);
            lms_msg_add_int(&m, "id", 0);
            lms_msg_add_int(&m, "need_ack", 0);
            lms_msg_add(&m, "title", "签到");
            char body[256];
            _snprintf(body, sizeof(body),
                      "本机未绑定 %s 班名单，请联系老师。", cls);
            body[sizeof(body) - 1] = '\0';
            lms_msg_add(&m, "body", body);
            peer_enqueue(p, m.b.p, m.b.len);
            lms_msg_free(&m);
            closed++;
        }
    }

    attendance_dump_locked();
    t.ver++;
    if (total) *total = cnt;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("lms-teacher: checkin start %s total=%d locked=%d notified=%d",
             cls, cnt, locked, closed);
    set_event("已开启 %s 签到：%d 人，锁定 %d 台", cls, cnt, locked);
    return true;
}

void lms_teacher_attend_stop(void) {
    EnterCriticalSection(&t.cs);
    if (!t.attend_active) { LeaveCriticalSection(&t.cs); return; }

    int absent = 0;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->checkin_sent) continue;
        if (p->checkin == LMS_CK_NONE) { p->checkin = LMS_CK_ABSENT; absent++; }
        if (p->online) {
            lms_msg_t m;
            lms_msg_init(&m, LMS_T_CHECKIN_STOP);
            lms_msg_add(&m, "reason", "老师已结束签到");
            peer_enqueue(p, m.b.p, m.b.len);
            lms_msg_free(&m);
        }
        p->checkin_sent = false;
    }
    t.attend_active = false;
    t.attend_finished = true;
    attendance_dump_locked();
    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("lms-teacher: checkin stop, absent=%d", absent);
    set_event("签到已结束，缺勤 %d 人", absent);
}

bool lms_teacher_attend_active(void) { return t.attend_active; }

int lms_teacher_attend_stats(int* total, int* signed_n, int* online_n, int* absent_n) {
    int ttl = 0, sg = 0, on = 0, ab = 0;
    EnterCriticalSection(&t.cs);
    if (t.attend_active || t.attend_cls[0]) {
        ttl = lms_roster_count_class(t.roster, t.roster_n, t.attend_cls);
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            lms_peer_t* p = &t.peers[i];
            if (!p->used) continue;
            if (strcmp(p->cls, t.attend_cls) != 0) continue;
            if (p->checkin == LMS_CK_DONE) sg++;
            if (p->checkin == LMS_CK_ABSENT) ab++;
            if (p->online) on++;
        }
    }
    LeaveCriticalSection(&t.cs);
    if (total) *total = ttl;
    if (signed_n) *signed_n = sg;
    if (online_n) *online_n = on;
    if (absent_n) *absent_n = ab;
    return ttl;
}

bool lms_teacher_export(const char* path, const char* cls, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!path || !path[0]) {
        if (err) _snprintf(err, errcap, "没有选择保存路径");
        return false;
    }

    lms_export_row_t* rows = NULL;
    int n = 0;
    EnterCriticalSection(&t.cs);
    build_export_rows(cls && cls[0] ? cls : t.attend_cls, &rows, &n);
    LeaveCriticalSection(&t.cs);

    if (!rows || n <= 0) {
        free(rows);
        if (err) _snprintf(err, errcap, "没有可导出的名单");
        return false;
    }
    bool ok = lms_roster_export(path, rows, n, cls, err, errcap);
    free(rows);
    return ok;
}

const char* lms_teacher_last_event(void) {
    static char ev[256];
    EnterCriticalSection(&t.cs);
    strncpy(ev, t.lastEvent, sizeof(ev) - 1);
    ev[sizeof(ev) - 1] = '\0';
    LeaveCriticalSection(&t.cs);
    return ev;
}

int lms_teacher_local_ip(char* out, int cap) {
    out[0] = '\0';
    ULONG size = 16 * 1024;
    IP_ADAPTER_ADDRESSES* buf = NULL;
    for (int tries = 0; tries < 3; tries++) {
        buf = (IP_ADAPTER_ADDRESSES*)malloc(size);
        if (!buf) return 0;
        ULONG rc = GetAdaptersAddresses(AF_INET,
            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            NULL, buf, &size);
        if (rc == ERROR_SUCCESS) break;
        free(buf);
        buf = NULL;
        if (rc != ERROR_BUFFER_OVERFLOW) return 0;
        size += 16 * 1024;
    }
    if (!buf) return 0;

    int found = 0;
    for (IP_ADAPTER_ADDRESSES* aa = buf; aa && !found; aa = aa->Next) {
        if (aa->OperStatus != IfOperStatusUp) continue;
        for (IP_ADAPTER_UNICAST_ADDRESS* ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
            if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
            struct sockaddr_in* sin = (struct sockaddr_in*)ua->Address.lpSockaddr;
            unsigned char* b = (unsigned char*)&sin->sin_addr.S_un.S_addr;
            if (b[0] == 127 || b[0] == 0) continue;
            if (b[0] == 169 && b[1] == 254) continue;
            _snprintf(out, cap, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
            out[cap - 1] = '\0';
            found = 1;
            break;
        }
    }
    free(buf);
    return found;
}
